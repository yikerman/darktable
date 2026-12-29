/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ui/panels/tabs.hpp"
#include "ui/gui/module_defaults.hpp"

#include <algorithm>
#include <cmath>
#include <utility>

namespace dt
{
void
tab_fields::add (GtkWidget *widget)
{
  controls.emplace_back (present (gtk::attached<field_address> (widget)).key,
                         widget);
}

namespace
{
struct page
{
  GtkWidget *target, *label;
  tab_fields direct{};
};

struct tabs
{
  edit_session &editor;
  edit_actions &actions;
  instance_id id;
  GtkNotebook *book;
  bool linked;
  std::vector<page> pages{};
  settings initial{};
  tab_adjust adjust = nullptr;

  bool
  press (pointer_sample p, int count)
  {
    auto *widget = GTK_WIDGET (book);
    auto *hit = gtk_widget_pick (widget, p.x, p.y, GTK_PICK_DEFAULT);
    auto it = std::ranges::find_if (
        pages,
        [hit] (const page &entry)
          {
            return hit
                   && (hit == entry.target
                       || gtk_widget_is_ancestor (hit, entry.target));
          });
    if (it == pages.end ())
      return false;
    if (count == 2)
      {
        reset (selected ());
        return true;
      }
    if (p.button != GDK_BUTTON_PRIMARY || gtk_widget_get_focusable (widget))
      return false;
    // GTK redirects focus to the first field if the book cannot take focus
    const int index = int (it - pages.begin ());
    if (index != selected ())
      select (index);
    return true;
  }

  int
  selected () const
  {
    if (book)
      return gtk_notebook_get_current_page (book);
    const auto current = std::ranges::find_if (
        pages,
        [] (const page &p)
          {
            return gtk_toggle_button_get_active (GTK_TOGGLE_BUTTON (p.target));
          });
    return int (current - pages.begin ());
  }

  void
  select (int index) const
  {
    if (book)
      gtk_notebook_set_current_page (book, index);
    else
      gtk_toggle_button_set_active (GTK_TOGGLE_BUTTON (pages[index].target),
                                    true);
  }

  void
  step (bool forward) const
  {
    if (book)
      {
        if (forward)
          gtk_notebook_next_page (book);
        else
          gtk_notebook_prev_page (book);
      }
    else
      select (std::clamp (selected () + (forward ? 1 : -1), 0,
                          int (pages.size ()) - 1));
  }

  void
  refresh (const instance &item) const
  {
    for (const auto &[target, label, direct] : pages)
      {
        const bool changed = std::ranges::any_of (
            direct.controls,
            [&] (const auto &field)
              {
                const auto &[key, w, marker] = field;
                if (!marker || !gtk_widget_get_visible (w))
                  return false;
                if (GTK_IS_CHECK_BUTTON (w))
                  return item.params.fields.at (key)
                         != initial.fields.at (key);
                return bauhaus::changed (w);
              });
        if (changed)
          gtk_widget_add_css_class (label, "changed");
        else
          gtk_widget_remove_css_class (label, "changed");
      }
  }

  void
  reset (int index) const
  {
    const auto &direct = pages[index].direct;
    const auto *item = editor.control (id);
    if (!item || direct.controls.empty ())
      return;
    auto next = item->params;
    // a filmic threshold change can enable reconstruction. toggles follow
    // the other controls so that the final switch is the one the user chose
    for (bool toggles : { false, true })
      for (const auto &field : direct.controls)
        {
          if (!toggles && bauhaus::is_slider (field.widget))
            bauhaus::reset_zoom (field.widget);
          const auto &key = field.key;
          const auto &value = initial.fields.at (key);
          if (std::holds_alternative<bool> (value) != toggles
              || next.fields.at (key) == value)
            continue;
          if (adjust)
            {
              const auto previous = next;
              next.fields.at (key) = value;
              adjust (next, previous, key);
            }
          else
            next.fields.at (key) = value;
        }
    const bool changed = next != item->params;
    if (direct.extra)
      direct.extra ();
    if (changed)
      actions.send (editor.id (), replace_settings{ id, std::move (next) });
  }

  std::string
  activate (int index, shortcut_effect effect, double amount) const
  {
    if (!editor.control (id))
      return {};
    if (effect != shortcut_effect::reset)
      {
        if (effect == shortcut_effect::activate)
          select (index);
        else
          step ((effect == shortcut_effect::up) == (amount > 0));
        index = selected ();
      }
    const auto &p = pages[index];
    std::string label = book ? gtk_label_get_text (GTK_LABEL (p.label))
                             : gtk_button_get_label (GTK_BUTTON (p.target));
    if (effect == shortcut_effect::reset)
      reset (index);
    return label;
  }
};

void
_bind (panel_content &panel, const std::shared_ptr<tabs> &state,
       std::span<const panel_element> elements)
{
  const auto weak = std::weak_ptr (state);
  pre (elements.empty () || elements.size () == state->pages.size ());
  for (int i = 0; i < int (state->pages.size ()); ++i)
    {
      auto *target = state->pages[i].target;
      if (!elements.empty ())
        {
          gtk::attach<field_address> (target, state->id, elements[i].key);
          gtk::attach<tab_address> (
              target,
              [weak, i] (shortcut_effect effect, double amount)
                {
                  auto s = weak.lock ();
                  return s ? s->activate (i, effect, amount) : std::string{};
                },
              state->linked);
        }
      bind_input (target, { .scroll =
                                [weak] (pointer_sample, double dx, double dy)
                              {
                                if (auto s = weak.lock ();
                                    s && s->editor.control (s->id))
                                  {
                                    const auto delta
                                        = std::abs (dx) > std::abs (dy) ? dx
                                                                        : dy;
                                    if (delta)
                                      s->step (delta > 0);
                                  }
                                return true;
                              },
                            .capture = true,
                            .discrete = true });
    }
  if (state->book)
    {
      // window shutdown unroots the book before disposing its pages. GTK
      // cannot transfer child focus to the next page after that point
      gtk::on (GTK_WIDGET (state->book), "unmap",
               [] (GtkWidget *book)
                 {
                   if (gtk_widget_get_focus_child (book))
                     gtk_root_set_focus (gtk_widget_get_root (book), nullptr);
                 });
      bind_input (GTK_WIDGET (state->book),
                  { .capture = true,
                    .any_press = [state] (pointer_sample p, int count)
                      { return state->press (p, count); } });
      state->refresh (present (state->editor.control (state->id)));
      panel.refresh
          = [state, refresh = std::move (panel.refresh)] (const instance &item)
        {
          if (refresh)
            refresh (item);
          state->refresh (item);
        };
    }
  panel.unbind = [state, unbind = std::move (panel.unbind)]
    {
      if (state->book)
        unbind_input (GTK_WIDGET (state->book));
      for (const auto &p : state->pages)
        {
          unbind_input (p.target);
          gtk::detach<field_address> (p.target);
          gtk::detach<tab_address> (p.target);
        }
      if (unbind)
        unbind ();
    };
}
}

void
bind_tabs (panel_content &panel, const panel_context &context, instance_id id,
           GtkNotebook *book, tab_layout layout,
           std::vector<tab_fields> fields, tab_adjust adjust)
{
  auto state = std::make_shared<tabs> (context.editor, context.actions, id,
                                       book, layout.linked);
  gtk_widget_set_focusable (GTK_WIDGET (book), layout.focusable);
  const int count = gtk_notebook_get_n_pages (book);
  if (!fields.empty ())
    {
      pre (int (fields.size ()) == count);
      state->initial = module_defaults (
          context, present (context.find (id)).params.name, id);
      state->adjust = adjust;
    }
  for (int i = 0; i < count; ++i)
    {
      auto *child = gtk_notebook_get_nth_page (book, i);
      auto *label = gtk_notebook_get_tab_label (book, child);
      state->pages.push_back (
          { gtk_widget_get_parent (label), label,
            fields.empty () ? tab_fields{} : std::move (fields[i]) });
    }
  _bind (panel, state, layout.elements);
}

void
bind_channels (panel_content &panel, const panel_context &context,
               instance_id id, std::span<GtkToggleButton *const> buttons,
               std::span<const panel_element> elements)
{
  auto state = std::make_shared<tabs> (context.editor, context.actions, id,
                                       nullptr, true);
  for (auto *button : buttons)
    state->pages.push_back ({ GTK_WIDGET (button), GTK_WIDGET (button) });
  _bind (panel, state, elements);
}
}
