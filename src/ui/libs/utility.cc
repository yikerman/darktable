/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ui/libs/utility.hpp"
#include "ui/gtk_ffi.hpp"
#include "ui/gui/preferences_dialogs.hpp"
#include "ui/gui/view_router.hpp"

#include <algorithm>
#include <glib/gi18n.h>
#include <sstream>

namespace dt
{
struct panel_host::mounted
{
  handle spec;
  bool shown, expanded;
  gtk::owned<GtkWidget> frame;
  GtkWidget *arrow = nullptr;
  std::optional<panel_instance> content{};

  ~mounted ()
  {
    if (auto *parent = gtk_widget_get_parent (frame.get ()))
      gtk_box_remove (GTK_BOX (parent), frame.get ());
    if (content)
      gtk_box_remove (GTK_BOX (frame.get ()), content->widget);
  }
};

panel_host::panel_host (desk &owner, settings_store &store,
                        std::array<GtkBox *, 3> sides)
    : owner (owner), settings (store), sides (sides)
{
}

panel_host::~panel_host () { close (); }

panel_host::handle
panel_host::add (panel_spec spec)
{
  auto entry = std::make_shared<const panel_spec> (std::move (spec));
  std::erase_if (specs, [] (const auto &s) { return s.expired (); });
  if (std::ranges::any_of (
          specs, [&] (const auto &s)
            { return s.lock ()->name == std::string_view (entry->name); }))
    throw std::invalid_argument (std::string ("duplicate panel - ")
                                 + entry->name);
  specs.push_back (entry);
  if (!view.empty ())
    open (view);
  return entry;
}

static std::vector<std::string>
_split (const std::string &text)
{
  std::vector<std::string> names;
  std::istringstream input (text);
  for (std::string name; std::getline (input, name, ';');)
    if (!name.empty ())
      names.push_back (name);
  return names;
}

// the remembered text lists every known panel in order, with a sign for each
// state. one that is not listed yet takes its initial place
void
panel_host::open (const std::string &next)
{
  close ();
  view = next;
  const auto stored = _split (settings.text ("layout/" + view, "panels"));
  for (const auto &weak : specs)
    {
      auto spec = weak.lock ();
      if (!spec
          || (!spec->views.empty ()
              && std::ranges::find (spec->views, view) == spec->views.end ()))
        continue;
      bool shown = spec->shown, expanded = spec->expanded;
      for (const auto &item : stored)
        if (item.size () > 2 && item.substr (2) == spec->name)
          {
            shown = item[0] == '+';
            expanded = item[1] == 'v';
          }
      panels.push_back (
          std::make_unique<mounted> (std::move (spec), shown, expanded));
    }
  std::ranges::stable_sort (panels, {},
                            [] (const auto &p) { return p->spec->position; });
  const auto rank = [&] (const auto &p)
    {
      return std::ranges::find_if (
                 stored,
                 [&] (const auto &item)
                   {
                     return item.substr (
                                std::min<std::size_t> (2, item.size ()))
                            == p->spec->name;
                   })
             - stored.begin ();
    };
  // insert each unlisted panel after its initial predecessor
  std::vector<std::unique_ptr<mounted>> known;
  std::vector<std::pair<std::string, std::unique_ptr<mounted>>> fresh;
  std::string previous;
  for (auto &p : panels)
    {
      const std::string name = p->spec->name;
      if (rank (p) < std::ssize (stored))
        known.push_back (std::move (p));
      else
        fresh.emplace_back (previous, std::move (p));
      previous = name;
    }
  std::ranges::stable_sort (known, {}, rank);
  for (auto &[after, p] : fresh)
    {
      const auto at = std::ranges::find_if (
          known, [&] (const auto &k) { return after == k->spec->name; });
      known.insert (at == known.end () ? known.begin () : at + 1,
                    std::move (p));
    }
  panels = std::move (known);

  for (auto &p : panels)
    {
      p->frame = gtk::hold (gtk_box_new (GTK_ORIENTATION_VERTICAL, 0));
      if (!p->spec->heading)
        {
          p->expanded = true;
          continue;
        }
      gtk_widget_add_css_class (p->frame.get (), "module");
      auto *header = GTK_BOX (gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 3));
      gtk_widget_add_css_class (GTK_WIDGET (header), "module-header");
      const std::string name = p->spec->name;
      auto *title = files::button (header, _ (p->spec->label),
                                   [this, name]
                                     {
                                       if (const auto *entry = find (name))
                                         expand (name, !entry->expanded);
                                     });
      gtk_widget_set_halign (gtk_button_get_child (GTK_BUTTON (title)),
                             GTK_ALIGN_START);
      gtk_widget_add_css_class (title, "flat");
      gtk_widget_set_hexpand (title, true);
      p->arrow = title;
      auto *more = gtk_button_new_from_icon_name ("view-more-symbolic");
      gtk_box_append (header, more);
      gtk_widget_set_tooltip_text (more, _ ("panel actions"));
      files::clicked (more, [this, name, more] { menu (name, more); });
      gtk_box_append (GTK_BOX (p->frame.get ()), GTK_WIDGET (header));
    }
  arrange ();
}

void
panel_host::close ()
{
  panels.clear ();
}

void
panel_host::build (mounted &panel)
{
  try
    {
      panel.content = panel.spec->build (owner);
    }
  catch (const std::exception &error)
    {
      auto *label = gtk_label_new (error.what ());
      gtk_label_set_wrap (GTK_LABEL (label), true);
      panel.content = panel_instance{ label };
    }
  gtk_box_append (GTK_BOX (panel.frame.get ()), panel.content->widget);
  if (panel.content->update)
    panel.content->update ();
}

void
panel_host::arrange ()
{
  for (auto &p : panels)
    {
      auto *side = sides[unsigned (p->spec->side)];
      auto *parent = gtk_widget_get_parent (p->frame.get ());
      if (!parent)
        gtk_box_append (side, p->frame.get ());
      gtk_box_reorder_child_after (
          side, p->frame.get (),
          gtk_widget_get_last_child (GTK_WIDGET (side)));
      gtk_widget_set_visible (p->frame.get (), p->shown);
      const bool open = p->shown && p->expanded;
      if (open && !p->content)
        build (*p);
      if (p->content)
        gtk_widget_set_visible (p->content->widget, p->expanded);
      if (p->arrow)
        gtk_accessible_update_state (GTK_ACCESSIBLE (p->arrow),
                                     GTK_ACCESSIBLE_STATE_EXPANDED,
                                     p->expanded, -1);
      (p->expanded ? gtk_widget_add_css_class : gtk_widget_remove_css_class) (
          p->frame.get (), "expanded");
    }
  owner.arrange_sides ();
}

bool
panel_host::populated (panel_side side) const
{
  return std::ranges::any_of (panels, [&] (const auto &p)
                                { return p->shown && p->spec->side == side; });
}

void
panel_host::store () const
{
  std::string text;
  for (const auto &p : panels)
    text += std::string (p->shown ? "+" : "-") + (p->expanded ? "v" : ">")
            + p->spec->name + ";";
  settings.set_text ("layout/" + view, "panels", text);
}

panel_host::mounted *
panel_host::find (std::string_view name) const
{
  const auto it = std::ranges::find_if (panels, [&] (const auto &p)
                                          { return name == p->spec->name; });
  return it == panels.end () ? nullptr : it->get ();
}

bool
panel_host::reveal (std::string_view name)
{
  auto *p = find (name);
  if (!p)
    return false;
  show (name, true);
  expand (name, true);
  owner.show_side (p->spec->side, true);
  return true;
}

void
panel_host::show (std::string_view name, bool visible)
{
  auto *p = find (name);
  if (!p || p->shown == visible)
    return;
  p->shown = visible;
  arrange ();
  store ();
}

void
panel_host::expand (std::string_view name, bool expanded)
{
  auto *p = find (name);
  if (!p || !p->spec->heading || p->expanded == expanded)
    return;
  p->expanded = expanded;
  arrange ();
  store ();
}

void
panel_host::move (std::string_view name, int delta)
{
  const auto at = std::ranges::find_if (panels, [&] (const auto &p)
                                          { return name == p->spec->name; });
  if (at == panels.end ())
    return;
  const auto count = std::ssize (panels);
  const auto from = at - panels.begin ();
  auto to = from + delta;
  while (
      to >= 0 && to < count
      && (!panels[to]->shown || panels[to]->spec->side != (*at)->spec->side))
    to += delta;
  if (to < 0 || to >= count)
    return;
  if (to < from)
    std::rotate (panels.begin () + to, at, at + 1);
  else
    std::rotate (at, at + 1, panels.begin () + to + 1);
  arrange ();
  store ();
}

void
panel_host::reset ()
{
  settings.set_text ("layout/" + view, "panels", "");
  open (std::string (view));
}

void
panel_host::update ()
{
  for (auto &p : panels)
    if (p->content && p->content->update)
      p->content->update ();
}

GtkWidget *
panel_host::widget (std::string_view name) const
{
  const auto *p = find (name);
  return p && p->content ? p->content->widget : nullptr;
}

std::vector<panel_host::entry>
panel_host::entries () const
{
  std::vector<entry> result;
  for (const auto &p : panels)
    result.push_back ({ p->spec, p->shown, p->expanded });
  return result;
}

void
panel_host::menu (const std::string &name, GtkWidget *button)
{
  const auto *p = find (name);
  if (!p)
    return;
  std::vector<menu_action> entries;
  if (p->content && p->content->reset)
    entries.push_back ({ _ ("reset"), [this, name]
                           {
                             if (const auto *p = find (name))
                               p->content->reset ();
                           } });
  entries.push_back ({ _ ("move up"), [this, name] { move (name, -1); } });
  entries.push_back ({ _ ("move down"), [this, name] { move (name, 1); } });
  entries.push_back ({ _ ("hide"), [this, name] { show (name, false); } });
  if (p->spec->help)
    entries.push_back (
        { _ ("help"), [this, page = p->spec->help] { owner.help (page); } });
  popup_menu (button, std::move (entries));
}
}
