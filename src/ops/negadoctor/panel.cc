/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ops/negadoctor/pick.h"
#include "ui/gtk_ffi.hpp"
#include "ui/panels/operation_gui.hpp"
#include "ui/panels/tabs.hpp"

#include <glib/gi18n.h>
#include <utility>

namespace dt::ops
{
std::span<const panel_element>
negadoctor_actions ()
{
  static constexpr std::array tabs{
    tab_element ("page/film properties", N_ ("film properties")),
    tab_element ("page/corrections", N_ ("corrections")),
    tab_element ("page/print properties", N_ ("print properties"))
  };
  return tabs;
}

namespace
{
using s = negadoctor_settings;

GtkBox *
_page (GtkNotebook *tabs, const char *title)
{
  auto *page = gtk_box_new (GTK_ORIENTATION_VERTICAL, 4);
  auto *tab = gtk_label_new (title);
  gtk_label_set_ellipsize (GTK_LABEL (tab), PANGO_ELLIPSIZE_END);
  gtk_widget_set_tooltip_text (tab, title);
  gtk_notebook_append_page (tabs, page, tab);
  g_object_set (gtk_notebook_get_page (tabs, page), "tab-expand", true,
                nullptr);
  return GTK_BOX (page);
}

void
_section (GtkBox *page, const char *title)
{
  gtk_box_append (page, gtk_label_new (title));
  gtk_box_append (page, gtk_separator_new (GTK_ORIENTATION_HORIZONTAL));
}

struct controls
{
  panel_context context;
  instance_id id;
  panel_content fields = field_panel (context, id);
  GtkNotebook *tabs = GTK_NOTEBOOK (gtk_notebook_new ());
  std::vector<tab_fields> pages{};
  GtkWidget *mono = nullptr, *color = nullptr;
  GtkColorDialogButton *base = nullptr, *low = nullptr, *high = nullptr;
  gtk::connections links{};
  std::shared_ptr<const edit_session::snapshot> pending{};
  std::optional<gesture> active{};
  bool refreshing = false;

  GtkWidget *
  move (GtkBox *box, const char *key)
  {
    auto *widget = field_control (fields, key);
    pages.back ().add (widget);
    auto keep = gtk::hold (widget);
    gtk_box_remove (GTK_BOX (fields.widget), widget);
    gtk_box_append (box, widget);
    return widget;
  }

  void
  apply (const s &p)
  {
    pending.reset ();
    context.actions.send (context.editor.id (),
                          replace_settings{ id, p, active });
  }

  void
  connect (GtkWidget *button, film_pick pick)
  {
    gtk_widget_set_sensitive (button, bool (context.pick_area));
    links.push_back (gtk::connect (
        button, "clicked",
        [this, pick, button]
          {
            if (!context.find (id))
              return;
            context.arm ({ button, id, measurement_space::working }, pending,
                         [this, pick] (const picked_colors &reading)
                           {
                             const auto &v = reading.input;
                             if (const auto p = context.find<s> (id))
                               apply (sample_film (*p, pick, v));
                           });
          }));
  }

  GtkColorDialogButton *
  swatch (GtkBox *page, film_pick pick, const char *title, const char *tip)
  {
    auto *row = gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 4);
    gtk_box_append (page, row);
    auto *dialog = gtk_color_dialog_new ();
    gtk_color_dialog_set_title (dialog, title);
    gtk_color_dialog_set_with_alpha (dialog, false);
    auto *button = gtk_color_dialog_button_new (dialog);
    gtk_widget_set_hexpand (button, true);
    gtk_accessible_update_property (GTK_ACCESSIBLE (button),
                                    GTK_ACCESSIBLE_PROPERTY_LABEL, title, -1);
    gtk_box_append (GTK_BOX (row), button);
    auto *picker = bauhaus::picker_button (tip);
    gtk_box_append (GTK_BOX (row), picker);
    connect (picker, pick);
    links.push_back (gtk::connect (
        button, "notify::rgba",
        [this, pick] (GtkColorDialogButton *w)
          {
            if (refreshing)
              return;
            if (const auto p = context.find<s> (id))
              {
                const auto *v = gtk_color_dialog_button_get_rgba (w);
                const auto chosen = choose_film_color (
                    *p, pick, { v->red, v->green, v->blue });
                if (chosen == *p)
                  show (w, film_swatch (*p, pick));
                else
                  apply (chosen);
              }
          }));
    return GTK_COLOR_DIALOG_BUTTON (button);
  }

  void
  show (GtkColorDialogButton *w, const s::rgb &v)
  {
    const GdkRGBA color{ v[0], v[1], v[2], 1 };
    refreshing = true;
    gtk_color_dialog_button_set_rgba (w, &color);
    refreshing = false;
  }

  void
  refresh (const instance &item)
  {
    pending.reset ();
    fields.refresh (item);
    const auto p = item.params.as<s> ();
    const bool bw = p.stock == film_stock::monochrome;
    auto *red = field_control (fields, "base_red");
    auto *visible = bw ? mono : red;
    if (!gtk::attached<field_address> (visible))
      {
        gtk::detach<field_address> (bw ? red : mono);
        gtk::attach<field_address> (visible, id, "base_red");
      }
    gtk_widget_set_visible (color, !bw);
    for (auto key : { "base_green", "base_blue" })
      gtk_widget_set_visible (field_control (fields, key), !bw);
    gtk_widget_set_visible (mono, bw);
    bauhaus::set_value (
        mono, display_value (slider_spec (s::name, "base_red"), p.base[0]));
    show (base, film_swatch (p, film_pick::base));
    show (low, film_swatch (p, film_pick::shadows));
    show (high, film_swatch (p, film_pick::illuminant));
  }

  void
  finish (bool cancel)
  {
    if (const auto end = std::exchange (active, {}))
      context.actions.send (context.editor.id (), end_drag{ *end, cancel });
  }

  void
  build ()
  {
    gtk_widget_add_css_class (GTK_WIDGET (tabs), "operation-tabs");
    gtk_box_append (GTK_BOX (fields.widget), GTK_WIDGET (tabs));
    pages.emplace_back ();
    auto *film = _page (tabs, _ ("film properties"));
    _section (film, C_ ("section", "color of the film base"));
    base = swatch (film, film_pick::base,
                   _ ("select color of film material from a swatch"),
                   _ ("pick color of film material from image"));
    color = gtk_box_new (GTK_ORIENTATION_VERTICAL, 4);
    gtk_box_append (film, color);
    for (const auto *key : { "base_red", "base_green", "base_blue" })
      move (GTK_BOX (color), key);
    const auto &spec = slider_spec (s::name, "base_red");
    mono = bauhaus::slider (
        _ ("D min"), field_limits (spec), 100,
        [this] (drag_phase phase, double value)
          {
            if (phase == drag_phase::end || phase == drag_phase::cancel)
              finish (phase == drag_phase::cancel);
            else if (auto p = context.find<s> (id))
              {
                if (phase == drag_phase::begin)
                  active = context.actions.begin (context.editor.id (), id);
                else if (active)
                  {
                    p->base.fill (float (value / 100));
                    apply (*p);
                  }
              }
          });
    gtk_widget_set_tooltip_text (mono, _ (spec.tooltip));
    gtk_box_append (film, mono);
    const auto slider = [this] (GtkBox *page, const char *key, film_pick pick)
      {
        auto *w = move (page, key);
        connect (bauhaus::add_picker (w, gtk_widget_get_tooltip_text (w)),
                 pick);
      };
    _section (film, C_ ("section", "dynamic range of the film"));
    slider (film, "dmax", film_pick::dmax);
    _section (film, C_ ("section", "scanner exposure settings"));
    slider (film, "offset", film_pick::offset);
    pages.emplace_back ();
    auto *corrections = _page (tabs, _ ("corrections"));
    _section (corrections, C_ ("section", "shadows color cast"));
    low = swatch (corrections, film_pick::shadows,
                  _ ("select color of shadows from a swatch"),
                  _ ("pick shadows color from image"));
    for (const auto *key : { "shadows_red", "shadows_green", "shadows_blue" })
      move (corrections, key);
    _section (corrections, C_ ("section", "highlights white balance"));
    high = swatch (corrections, film_pick::illuminant,
                   _ ("select color of illuminant from a swatch"),
                   _ ("pick illuminant color from image"));
    for (const auto *key :
         { "illuminant_red", "illuminant_green", "illuminant_blue" })
      move (corrections, key);
    pages.emplace_back ();
    auto *print = _page (tabs, _ ("print properties"));
    _section (print, C_ ("section", "virtual paper properties"));
    slider (print, "black", film_pick::black);
    move (print, "gamma");
    move (print, "soft_clip");
    _section (print, C_ ("section", "virtual print emulation"));
    slider (print, "ev", film_pick::exposure);
    refresh (present (context.find (id)));
  }

  void
  unbind ()
  {
    pending.reset ();
    links.clear ();
    bauhaus::set_change (mono, {});
    finish (true);
    fields.unbind ();
  }
};
}

panel_content
negadoctor_panel (const panel_context &context, instance_id id)
{
  auto state = std::make_shared<controls> (context, id);
  state->build ();
  panel_content result{ state->fields.widget, [state] { state->unbind (); },
                        [state] (const instance &item)
                          { state->refresh (item); }, state->fields.primary };
  bind_tabs (result, context, id, state->tabs,
             { .elements = negadoctor_actions () }, std::move (state->pages));
  return result;
}
}
