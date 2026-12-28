/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ui/libs/utility.hpp"
#include "ui/dtgtk/paint.hpp"
#include "ui/gtk_ffi.hpp"
#include "ui/gui/desktop/input.h"
#include "ui/gui/presets.hpp"
#include "ui/gui/view_router.hpp"

#include <algorithm>
#include <glib/gi18n.h>
#include <sstream>

namespace dt
{
namespace
{
const setting<bool> hide_defaults{
  "plugins/lighttable", "hide_default_presets",
  N_ ("hide built-in presets for utility modules")
};
const setting<bool> single{ "lighttable/ui", "single_module",
                            N_ ("expand a single utility module at a time") };
const setting<bool> scroll_top{
  "lighttable/ui", "scroll_to_module",
  N_ ("scroll utility modules to the top when expanded")
};
const setting<bool> scroll_default{
  .group = "darkroom/ui",
  .key = "sidebar_scroll_default",
  .label = N_ ("mouse wheel scrolls modules side panel by default"),
  .first_run = welcome_page::scrolling
};
const setting<bool> always{ "ui", "panel_scrollbars_always_visible",
                            N_ ("always show panels' scrollbars"), true };
const setting<int> duration{ "darkroom/ui",
                             "transition_duration",
                             N_ ("duration of the UI transitions in ms"),
                             250,
                             0,
                             1000 };
}

settings_spec
workspace_preferences ()
{
  return { "panels",
           N_ ("panels"),
           { &single, &scroll_top, &scroll_default, &always, &duration,
             &hide_defaults },
           [] (desk &d) { d.panels ().configure (); } };
}

struct panel_host::mounted
{
  handle spec;
  bool shown, expanded;
  panel_side side;
  gtk::owned<GtkWidget> frame{};
  GtkRevealer *body = nullptr;
  GtkWidget *arrow = nullptr, *reset = nullptr;
  gtk::connections links{};
  std::optional<panel_instance> content{};

  ~mounted ()
  {
    if (arrow)
      unbind_input (gtk_widget_get_parent (arrow));
    links.clear ();
    if (auto *parent = gtk_widget_get_parent (frame.get ()))
      gtk_box_remove (GTK_BOX (parent), frame.get ());
    if (body)
      gtk_revealer_set_child (body, nullptr);
    else if (content)
      gtk_box_remove (GTK_BOX (frame.get ()), content->widget);
  }
};

panel_host::panel_host (desk &owner, settings_store &store, workspace shell)
    : owner (owner), settings (store), shell (shell)
{
}

panel_host::~panel_host () { close (); }

void
panel_host::configure ()
{
  for (auto side : { panel_side::left, panel_side::right })
    {
      auto *box = GTK_WIDGET (shell.slot (side));
      auto *scroll = GTK_SCROLLED_WINDOW (
          gtk_widget_get_ancestor (box, GTK_TYPE_SCROLLED_WINDOW));
      gtk_scrolled_window_set_policy (
          scroll, GTK_POLICY_AUTOMATIC,
          settings.get (always) ? GTK_POLICY_ALWAYS : GTK_POLICY_AUTOMATIC);
      bind_sidebar_scroll (scroll, settings.get (scroll_default));
    }
  for (auto &p : panels)
    if (p->body)
      gtk_revealer_set_transition_duration (p->body, settings.get (duration));
}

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
      if (!spec)
        continue;
      const bool optional = std::ranges::contains (spec->optional_views, view);
      if (!optional && !spec->views.empty ()
          && !std::ranges::contains (spec->views, view))
        continue;
      bool shown = spec->shown && !optional, expanded = spec->expanded;
      for (const auto &item : stored)
        if (item.size () > 2 && item.substr (2) == spec->name)
          {
            shown = item[0] == '+';
            expanded = item[1] == 'v';
          }
      auto side = spec->side;
      if (spec->heading
          && (side == panel_side::left || side == panel_side::right))
        {
          const auto swapped = settings.text (
              "layout/" + view, std::string (spec->name) + "_swapped");
          // the darkroom reserves its right column for processing modules
          if (swapped.empty () && view == "darkroom"
              && spec->slot == panel_slot::middle)
            side = panel_side::left;
          else if (swapped == "1")
            side = side == panel_side::left ? panel_side::right
                                            : panel_side::left;
        }
      panels.push_back (
          std::make_unique<mounted> (std::move (spec), shown, expanded, side));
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
      gtk_widget_add_css_class (p->frame.get (), "utility");
      auto *header = GTK_BOX (gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 3));
      gtk_widget_add_css_class (GTK_WIDGET (header), "module-header");
      const std::string name = p->spec->name;
      auto *handle = GTK_BOX (gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 0));
      gtk_box_append (header, GTK_WIDGET (handle));
      auto *title = gtk_button_new_with_label (_ (p->spec->label));
      gtk_box_append (handle, title);
      p->links.push_back (gtk::connect (title, "clicked",
                                        [this, name] { toggle (name, {}); }));
      auto *label = GTK_LABEL (gtk_button_get_child (GTK_BUTTON (title)));
      gtk_label_set_xalign (label, 0);
      gtk_label_set_ellipsize (label, PANGO_ELLIPSIZE_END);
      gtk_widget_add_css_class (title, "flat");
      gtk_widget_add_css_class (title, "panel-toggle");
      gtk_widget_set_hexpand (title, true);
      gtk_widget_set_focus_on_click (title, false);
      gtk_widget_set_tooltip_text (title, _ (p->spec->label));
      p->arrow = title;
      drag (*p, GTK_WIDGET (handle));
      p->reset = icon_button (_ ("reset parameters"), paint_reset);
      gtk_widget_set_sensitive (p->reset, p->spec->resettable);
      gtk_box_append (header, p->reset);
      p->links.push_back (gtk::connect (p->reset, "clicked",
                                        [this, panel = p.get ()]
                                          {
                                            if (!panel->content)
                                              build (*panel);
                                            if (auto reset
                                                = panel->content->reset)
                                              reset ();
                                          }));
      auto *more = icon_button (_ ("panel actions"), paint_presets);
      gtk_box_append (header, more);
      p->links.push_back (gtk::connect (more, "clicked", [this, name, more]
                                          { menu (name, more); }));
      gtk_box_append (GTK_BOX (p->frame.get ()), GTK_WIDGET (header));
      p->body = GTK_REVEALER (gtk_revealer_new ());
      gtk_revealer_set_transition_duration (p->body, settings.get (duration));
      gtk_box_append (GTK_BOX (p->frame.get ()), GTK_WIDGET (p->body));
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
  if (panel.reset)
    gtk_widget_set_sensitive (panel.reset, bool (panel.content->reset));
  if (panel.body)
    gtk_revealer_set_child (panel.body, panel.content->widget);
  else
    gtk_box_append (GTK_BOX (panel.frame.get ()), panel.content->widget);
  if (panel.content->update)
    panel.content->update ();
}

void
panel_host::arrange ()
{
  for (auto &p : panels)
    {
      auto *side = shell.slot (p->side, p->spec->slot);
      auto *parent = gtk_widget_get_parent (p->frame.get ());
      if (!parent)
        gtk_box_append (side, p->frame.get ());
      else if (parent != GTK_WIDGET (side))
        move_panel (p->frame.get (), side);
      gtk_box_reorder_child_after (
          side, p->frame.get (),
          gtk_widget_get_last_child (GTK_WIDGET (side)));
      gtk_widget_set_visible (p->frame.get (), p->shown);
      const bool open = p->shown && p->expanded;
      if (open && !p->content)
        build (*p);
      if (p->body)
        gtk_revealer_set_reveal_child (p->body, p->expanded);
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
                                { return p->shown && p->side == side; });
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
  owner.show_side (p->side, true);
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
panel_host::toggle (const std::string &name, GdkModifierType mods)
{
  auto *p = find (name);
  if (!p || mods == (GDK_SHIFT_MASK | GDK_CONTROL_MASK))
    return;
  bool open = !p->expanded;
  if (settings.get (single) != (mods == GDK_SHIFT_MASK))
    {
      for (auto &other : panels)
        if (other.get () != p && other->side == p->side
            && other->spec->slot == p->spec->slot && other->spec->heading
            && other->shown && other->expanded)
          {
            other->expanded = false;
            open = true;
          }
    }
  p->expanded = open;
  arrange ();
  store ();
  if (open)
    {
      auto *frame = p->frame.get ();
      gtk::each_frame (
          frame,
          [frame, body = p->body, top = settings.get (scroll_top),
           settled = false] () mutable
            {
              auto *scroll
                  = gtk_widget_get_ancestor (frame, GTK_TYPE_SCROLLED_WINDOW);
              graphene_rect_t bounds;
              if (!scroll || !gtk_revealer_get_reveal_child (body)
                  || !gtk_widget_compute_bounds (
                      frame, gtk_widget_get_parent (frame), &bounds))
                return false;
              auto *position = gtk_scrolled_window_get_vadjustment (
                  GTK_SCROLLED_WINDOW (scroll));
              const double y = bounds.origin.y;
              const double spare
                  = std::max (0., gtk_adjustment_get_page_size (position)
                                      - bounds.size.height);
              gtk_adjustment_set_value (
                  position,
                  top ? y
                      : std::clamp (gtk_adjustment_get_value (position),
                                    y - spare, y));
              return !std::exchange (
                  settled, bool (gtk_revealer_get_child_revealed (body)));
            });
    }
}

void
panel_host::place (mounted &panel, panel_side side, mounted *before)
{
  if (&panel == before)
    return;
  panel.side = side;
  settings.set_text ("layout/" + view,
                     std::string (panel.spec->name) + "_swapped",
                     panel.spec->side != side ? "1" : "0");
  auto from
      = std::ranges::find (panels, &panel, &std::unique_ptr<mounted>::get);
  auto to = std::ranges::find (panels, before, &std::unique_ptr<mounted>::get);
  if (from < to)
    std::rotate (from, from + 1, to);
  else
    std::rotate (to, from, from + 1);
  arrange ();
  store ();
}

void
panel_host::drag (mounted &panel, GtkWidget *header)
{
  const std::string name = panel.spec->name;
  bind_input (
      header,
      { .drag =
            [this, name, header, start = pointer_sample{},
             marked = gtk::weak<GtkWidget>{}] (drag_phase phase,
                                               pointer_sample point) mutable
          {
            if (marked)
              {
                gtk_widget_remove_css_class (marked.get (), "drop-before");
                marked = {};
              }
            if (phase == drag_phase::cancel)
              return;
            if (phase == drag_phase::begin)
              {
                start = point;
                toggle (name, point.modifiers);
                return;
              }
            auto *source = find (name);
            if (!source)
              return;
            if (!gtk_drag_check_threshold (header, start.x, start.y, point.x,
                                           point.y))
              return;
            if (source->spec->slot != panel_slot::middle
                || (source->side != panel_side::left
                    && source->side != panel_side::right))
              return;
            const graphene_point_t pos{ float (point.x), float (point.y) };
            for (auto side : { panel_side::left, panel_side::right })
              {
                auto *target = GTK_WIDGET (shell.slot (side));
                graphene_point_t local;
                if (!gtk_widget_get_mapped (target)
                    || !gtk_widget_compute_point (header, target, &pos, &local)
                    || !gtk_widget_contains (target, local.x, local.y))
                  continue;
                mounted *before = nullptr;
                for (auto &p : panels)
                  {
                    if (!p->shown || p->side != side
                        || p->spec->slot != panel_slot::middle)
                      continue;
                    graphene_rect_t bounds;
                    if (gtk_widget_compute_bounds (p->frame.get (), target,
                                                   &bounds)
                        && local.y < bounds.origin.y + bounds.size.height * .5)
                      {
                        before = p.get ();
                        break;
                      }
                  }
                if (phase == drag_phase::end)
                  place (*source, side, before);
                else if (before && source != before)
                  {
                    marked = gtk::weak<GtkWidget> (before->frame.get ());
                    gtk_widget_add_css_class (marked.get (), "drop-before");
                  }
                return;
              }
          },
        .secondary
        = [this, name, header] (pointer_sample) { menu (name, header); },
        .capture = true });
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
  while (to >= 0 && to < count
         && (!panels[to]->shown || panels[to]->side != (*at)->side
             || panels[to]->spec->slot != (*at)->spec->slot))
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
  for (const auto &p : panels)
    settings.set_text ("layout/" + view,
                       std::string (p->spec->name) + "_swapped", "");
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

void
panel_host::display ()
{
  for (auto &p : panels)
    if (p->content && p->content->display)
      p->content->display ();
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

namespace
{
void
_edit (GtkWidget *button, desk &d, const panel_presets &presets,
       std::string &last, const std::string &original,
       const std::string &value)
{
  auto *box = GTK_BOX (gtk_box_new (GTK_ORIENTATION_VERTICAL, 8));
  const auto suggested
      = presets.fallbacks.contains (last) ? last : _ ("new preset");
  auto *entry = recipe_entry (box, _ ("preset name"),
                              original.empty () ? suggested : original);
  auto *dialog = recipe_dialog (
      button, _ ("edit preset"), box, _ ("save"),
      [=, &d, &last]
        {
          const std::string name = gtk_editable_get_text (entry);
          if (name.empty () || name == _ ("new preset"))
            throw std::invalid_argument (_ ("please give preset a name"));
          if (presets.builtins.contains (name))
            throw std::invalid_argument (_ ("built-in preset"));
          const auto save = [=, &d, &last]
            {
              catalog_write tx (d.store ());
              save_setting (tx, presets.kind, name, value);
              if (!original.empty () && original != name)
                save_setting (tx, presets.kind, original, {});
              tx.commit ();
              last = name;
              d.changed ();
            };
          if (original != name
              && saved_settings (d.store (), presets.kind).contains (name))
            confirm (button, _ ("overwrite preset?"), name.c_str (), save);
          else
            save ();
        });
  gtk_window_set_default_size (GTK_WINDOW (dialog), 400, 140);
  gtk_widget_grab_focus (GTK_WIDGET (entry));
  gtk_editable_select_region (entry, 0, -1);
}

void
_presets (GtkWidget *button, desk &d, const panel_presets &presets,
          std::string &last, std::vector<menu_action> &entries)
{
  const bool can_store = !presets.can_store || presets.can_store ();
  const auto current = can_store ? presets.capture () : std::string{};
  const auto personal = saved_settings (d.store (), presets.kind);
  auto available = personal;
  available.insert (presets.fallbacks.begin (), presets.fallbacks.end ());
  std::string active;
  auto append = [&] (bool builtin)
    {
      const auto &values = builtin ? presets.builtins : available;
      if (values.empty () || (builtin && d.settings ().get (hide_defaults)))
        return;
      const auto start = entries.size ();
      for (const auto &[name, value] : values)
        {
          const bool selected = can_store && value == current;
          if (selected)
            {
              if (builtin)
                active.clear ();
              else if (personal.contains (name))
                active = name;
            }
          entries.push_back (
              { name,
                [apply = presets.apply, name, value, builtin, &last]
                  {
                    apply (value);
                    if (!builtin)
                      last = name;
                  },
                selected });
        }
      prepare_presets (std::span (entries).subspan (start), builtin);
      entries[start].section = true;
    };
  const bool first = d.settings ().get (builtins_first);
  append (first);
  append (!first);

  const auto change = [&] (std::string name, std::optional<std::string> value)
    {
      const bool update = value.has_value ();
      entries.push_back (
          { update ? update_preset_label (name) : _ ("delete this preset"),
            [=, &d, &last]
              {
                auto save = [=, &d, &last]
                  {
                    save_setting (d.store (), presets.kind, name, value);
                    if (!update && last == name)
                      last.clear ();
                    d.changed ();
                  };
                if (d.settings ().get (ask_delete_preset))
                  confirm (button,
                           update ? _ ("update preset?")
                                  : _ ("delete preset?"),
                           name.c_str (), save);
                else
                  save ();
              } });
    };
  if (presets.manage)
    entries.push_back ({ _ ("manage presets..."), presets.manage, {}, true });
  else if (can_store)
    {
      entries.push_back (
          { active.empty () ? _ ("store new preset...")
                            : _ ("edit this preset..."),
            [=, &d, &last]
              { _edit (button, d, presets, last, active, current); },
            {},
            true });
      if (!active.empty ())
        change (active, {});
      else if (personal.contains (last))
        change (last, current);
    }
}
}

void
panel_host::menu (const std::string &name, GtkWidget *button,
                  panel_presets presets)
{
  auto *p = find (name);
  if (!p)
    return;
  if (!p->content)
    build (*p);
  auto &panel = *p->content;
  if (presets.capture)
    panel.presets = std::move (presets);
  std::vector<menu_action> entries;
  if (panel.presets.capture)
    _presets (button, owner, panel.presets, last_preset[panel.presets.kind],
              entries);
  if (p->spec->preferences)
    entries.push_back ({ _ ("preferences..."),
                         [this, show = p->spec->preferences] { show (owner); },
                         {},
                         !entries.empty () });
  if (panel.reset)
    entries.push_back (
        { _ ("reset"), panel.reset, {}, bool (panel.presets.capture) });
  if (p->spec->heading)
    {
      entries.push_back ({ _ ("move up"), [this, name] { move (name, -1); } });
      entries.push_back (
          { _ ("move down"), [this, name] { move (name, 1); } });
      entries.push_back ({ _ ("hide"), [this, name] { show (name, false); } });
    }
  if (p->spec->help)
    entries.push_back (
        { _ ("help"), [this, page = p->spec->help] { owner.help (page); } });
  popup_menu (button, std::move (entries));
}
}
