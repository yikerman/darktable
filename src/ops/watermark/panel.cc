/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ops/watermark/settings.h"
#include "ui/gtk_ffi.hpp"
#include "ui/gui/settings.hpp"
#include "ui/panels/alignment.hpp"
#include "ui/panels/operation_gui.hpp"
#include "ui/panels/variables.hpp"

#include <algorithm>
#include <format>
#include <glib/gi18n.h>
#include <set>

namespace dt::ops
{
namespace
{
using settings = watermark_settings;
namespace fs = std::filesystem;

std::set<std::string>
_files (const fs::path &directory, std::stop_token stop)
{
  std::set<std::string> names;
  std::error_code error;
  for (const auto &entry : fs::directory_iterator (directory, error))
    {
      check_canceled (stop);
      const auto &path = entry.path ();
      const auto ext = path.extension ().string ();
      if ((!g_ascii_strcasecmp (ext.c_str (), ".svg")
           || !g_ascii_strcasecmp (ext.c_str (), ".png"))
          && !path.filename ().string ().contains ('\\')
          && entry.is_regular_file (error)
          && g_utf8_validate (path.c_str (), -1, nullptr))
        names.insert (path.filename ().string ());
    }
  return names;
}

struct controls : std::enable_shared_from_this<controls>
{
  panel_context context;
  instance_id id;
  fs::path directory;
  GtkGrid *grid = GTK_GRID (gtk_grid_new ());
  GtkWidget *marker = gtk_drop_down_new (nullptr, nullptr);
  GtkWidget *reload = gtk_button_new_from_icon_name ("view-refresh-symbolic");
  GtkWidget *text = gtk_entry_new ();
  GtkWidget *font = gtk_button_new ();
  GtkWidget *font_label = gtk_label_new (nullptr);
  GtkWidget *picker = bauhaus::picker_button (_ ("pick color"));
  GtkColorDialogButton *swatch = GTK_COLOR_DIALOG_BUTTON (
      gtk_color_dialog_button_new (gtk_color_dialog_new ()));
  alignment_grid alignment{};
  std::array<GtkWidget *, 4> labels{};
  gtk::connections links{};
  std::vector<std::string> names{};
  std::set<std::string> custom{};
  std::optional<job<std::set<std::string>>> listing{};
  std::optional<job<pinned_asset>> reading{};
  std::string chosen{};
  std::optional<gtk::wakeup> ready{};
  gtk::owned<GCancellable> choosing{};
  std::shared_ptr<const edit_session::snapshot> pending{};
  bool showing = false;

  controls (const panel_context &context, instance_id id)
      : context (context), id (id),
        directory ((context.preferences
                        ? context.preferences->file ().parent_path ()
                        : fs::path (g_get_user_config_dir ()) / "darktable")
                   / "watermarks")
  {
  }

  void
  change (auto member, auto value)
  {
    if (showing)
      return;
    auto p = context.find<settings> (id);
    if (!p || (*p).*member == value)
      return;
    (*p).*member = std::move (value);
    context.actions.send (context.editor.id (), replace_settings{ id, *p });
  }

  void
  cancel ()
  {
    pending.reset ();
    if (auto old = std::exchange (choosing, {}))
      g_cancellable_cancel (old.get ());
    if (auto old = std::exchange (reading, {}))
      old->cancel ();
  }

  void
  unbind ()
  {
    cancel ();
    ready.reset ();
    if (listing)
      listing->cancel ();
    for (auto *label : labels)
      unbind_input (label);
    alignment.unbind ();
    links.clear ();
  }

  void
  select (const std::string &name)
  {
    const auto item = std::ranges::find (names, name);
    gtk_drop_down_set_selected (GTK_DROP_DOWN (marker),
                                item == names.end ()
                                    ? GTK_INVALID_LIST_POSITION
                                    : guint (item - names.begin ()));
  }

  void
  populate (const settings &p)
  {
    showing = true;
    names.clear ();
    for (const auto &file : watermarks ())
      names.emplace_back (file.filename);
    names.insert_range (names.end (), custom);
    if (p.artwork && !std::ranges::contains (names, p.filename))
      names.push_back (p.filename);
    g_autoptr (GtkStringList) items = gtk_string_list_new (nullptr);
    for (const auto &name : names)
      {
        const auto dot = name.rfind ('.');
        auto label = std::format ("{} ({})", name.substr (0, dot),
                                  name.substr (dot + 1));
        g_autofree char *valid = g_utf8_make_valid (label.c_str (), -1);
        gtk_string_list_append (items, valid);
      }
    gtk_drop_down_set_model (GTK_DROP_DOWN (marker), G_LIST_MODEL (items));
    select (p.filename);
    showing = false;
  }

  void
  scan ()
  {
    if (!context.workers || !context.own_asset || !context.find (id))
      return;
    if (listing)
      listing->cancel ();
    listing = context.workers->submit (
        [path = directory] (std::stop_token stop)
          { return _files (path, stop); }, ready->remote ());
  }

  void
  install (const std::string &name, std::optional<asset_id> asset)
  {
    if (auto p = context.find<settings> (id))
      {
        p->filename = name;
        p->artwork = asset;
        context.actions.send (context.editor.id (),
                              replace_settings{ id, *p });
      }
  }

  void
  choose ()
  {
    if (showing || !context.find (id))
      return;
    const auto i = gtk_drop_down_get_selected (GTK_DROP_DOWN (marker));
    if (i == GTK_INVALID_LIST_POSITION)
      return;
    cancel ();
    chosen = names.at (i);
    if (!custom.contains (chosen))
      {
        if (i < watermarks ().size ())
          install (chosen, {});
        return;
      }
    reading = context.workers->submit (
        [path = directory / chosen] (std::stop_token stop)
          {
            check_canceled (stop);
            auto source = pinned_asset::read (path);
            if (!source)
              throw std::invalid_argument (_ ("cannot read watermark"));
            return *source;
          },
        ready->remote ());
  }

  void
  finish ()
  {
    auto p = context.find<settings> (id);
    if (!p)
      return;
    if (auto done = take_finished (listing))
      {
        custom = done->get ();
        populate (*p);
      }
    if (auto done = take_finished (reading))
      {
        try
          {
            install (chosen, context.own_asset (done->get ()));
          }
        catch (...)
          {
            populate (*p);
            throw;
          }
      }
  }

  void
  choose_font ()
  {
    auto p = context.find<settings> (id);
    if (!p)
      return;
    cancel ();
    choosing.reset (g_cancellable_new ());
    g_autoptr (GtkFontDialog) dialog = gtk_font_dialog_new ();
    g_autofree char *current = g_utf8_make_valid (p->font.c_str (), -1);
    g_autoptr (PangoFontDescription) initial
        = pango_font_description_from_string (current);
    gtk::async (
        [weak = weak_from_this (), token = gtk::hold (choosing.get ())] (
            GtkFontDialog *from, GAsyncResult *result)
          {
            auto self = weak.lock ();
            if (!self || self->choosing != token)
              return;
            self->choosing.reset ();
            g_autoptr (PangoFontDescription) value
                = gtk_font_dialog_choose_font_finish (from, result, nullptr);
            if (value)
              {
                g_autofree char *name
                    = pango_font_description_to_string (value);
                self->change (&settings::font, std::string (name));
              }
          },
        gtk_font_dialog_choose_font, dialog,
        GTK_WINDOW (gtk_widget_get_root (font)), initial, choosing.get ());
  }

  void
  pick ()
  {
    if (!context.pick || !context.find (id))
      return;
    pending = std::make_shared<const edit_session::snapshot> (
        context.editor.current ());
    context.pick (
        id,
        [weak = weak_from_this (),
         ticket = std::weak_ptr (pending)] (std::array<float, 3> value)
          {
            auto self = weak.lock ();
            const auto before = ticket.lock ();
            if (self && before && *before == self->context.editor.current ())
              {
                self->pending.reset ();
                self->change (&settings::color, value);
              }
          });
  }

  void
  row (int index, const char *name, GtkWidget *widget, GtkWidget *extra,
       const std::function<void ()> &reset)
  {
    auto *label = labels[index] = gtk_label_new (name);
    gtk_label_set_xalign (GTK_LABEL (label), 0);
    gtk_label_set_mnemonic_widget (GTK_LABEL (label), widget);
    if (reset)
      bind_input (label,
                  { .double_click = [reset] (pointer_sample) { reset (); } });
    gtk_widget_set_hexpand (widget, true);
    gtk_grid_attach (grid, label, 0, index, 1, 1);
    gtk_grid_attach (grid, widget, 1, index, extra ? 1 : 2, 1);
    if (extra)
      gtk_grid_attach (grid, extra, 2, index, 1, 1);
  }

  void
  build ()
  {
    ready.emplace (
        [weak = weak_from_this ()]
          {
            if (auto self = weak.lock ())
              self->finish ();
          });
    gtk_widget_add_css_class (GTK_WIDGET (grid), "watermark-source");
    gtk_grid_set_column_spacing (grid, 10);
    gtk_widget_add_css_class (marker, "bauhaus-chooser");
    auto *files = GTK_DROP_DOWN (marker);
    gtk_drop_down_set_list_factory (files, gtk_drop_down_get_factory (files));
    set_filename_labels (files);
    gtk_drop_down_set_enable_search (files, true);
    g_autofree char *tip = g_strdup_printf (_ ("SVG and PNG watermarks in %s"),
                                            directory.c_str ());
    gtk_widget_set_tooltip_text (marker, tip);
    gtk_widget_add_css_class (reload, "flat");
    gtk_widget_set_tooltip_text (reload, _ ("refresh watermarks"));
    gtk_accessible_update_property (GTK_ACCESSIBLE (reload),
                                    GTK_ACCESSIBLE_PROPERTY_LABEL,
                                    gtk_widget_get_tooltip_text (reload), -1);
    gtk_widget_set_sensitive (reload, context.workers && context.own_asset);
    complete_variables (GTK_ENTRY (text));
    gtk_editable_set_width_chars (GTK_EDITABLE (text), 5);
    gtk_entry_set_max_length (GTK_ENTRY (text), 511);
    gtk_entry_set_placeholder_text (GTK_ENTRY (text), _ ("content"));
    gtk_widget_set_tooltip_text (text,
                                 _ ("text string, tag: $(WATERMARK_TEXT)\nuse "
                                    "$(NL) to insert a line break"));
    gtk_label_set_ellipsize (GTK_LABEL (font_label), PANGO_ELLIPSIZE_MIDDLE);
    gtk_button_set_child (GTK_BUTTON (font), font_label);
    gtk_widget_set_tooltip_text (
        font, _ ("text font, "
                 "tags:\n$(WATERMARK_FONT_FAMILY)\n$(WATERMARK_FONT_STYLE)\n$("
                 "WATERMARK_FONT_WEIGHT)"));
    auto *color = gtk_color_dialog_button_get_dialog (swatch);
    gtk_color_dialog_set_with_alpha (color, false);
    gtk_color_dialog_set_title (color, _ ("select watermark color"));
    gtk_widget_set_tooltip_text (
        GTK_WIDGET (swatch), _ ("watermark color, tag:\n$(WATERMARK_COLOR)"));
    gtk_widget_set_tooltip_text (picker, _ ("pick color from image"));
    row (0, _ ("marker"), marker, reload,
         [this]
           {
             cancel ();
             install (settings{}.filename, {});
           });
    row (1, _ ("text"), text, nullptr, {});
    row (2, _ ("font"), font, nullptr,
         [this] { change (&settings::font, settings{}.font); });
    row (3, _ ("color"), GTK_WIDGET (swatch), picker,
         [this] { change (&settings::color, settings{}.color); });
    links.push_back (gtk::connect (reload, "clicked", [this] { scan (); }));
    links.push_back (
        gtk::connect (marker, "notify::selected", [this] { choose (); }));
    links.push_back (gtk::connect (
        text, "changed",
        [this]
          {
            change (&settings::text,
                    std::string (gtk_editable_get_text (GTK_EDITABLE (text))));
          }));
    links.push_back (
        gtk::connect (font, "clicked", [this] { choose_font (); }));
    links.push_back (gtk::connect (picker, "clicked", [this] { pick (); }));
    links.push_back (gtk::connect (
        swatch, "notify::rgba",
        [this]
          {
            const auto &rgba = *gtk_color_dialog_button_get_rgba (swatch);
            change (&settings::color,
                    std::array{ rgba.red, rgba.green, rgba.blue });
          }));
    populate (present (context.find<settings> (id)));
    scan ();
  }

  void
  refresh (const settings &p)
  {
    cancel ();
    showing = true;
    select (p.filename);
    const auto ext = fs::path (p.filename).extension ().string ();
    const bool svg = !g_ascii_strcasecmp (ext.c_str (), ".svg");
    for (auto *w : { text, font, GTK_WIDGET (swatch) })
      gtk_widget_set_sensitive (w, svg);
    gtk_widget_set_sensitive (picker, svg && bool (context.pick));
    if (p.text != gtk_editable_get_text (GTK_EDITABLE (text)))
      {
        g_autofree char *value = g_utf8_make_valid (p.text.c_str (), -1);
        gtk_editable_set_text (GTK_EDITABLE (text), value);
      }
    g_autofree char *name = g_utf8_make_valid (p.font.c_str (), -1);
    g_autoptr (PangoFontDescription) face
        = pango_font_description_from_string (name);
    pango_font_description_unset_fields (face, PANGO_FONT_MASK_SIZE);
    g_autofree char *label = pango_font_description_to_string (face);
    gtk_label_set_text (GTK_LABEL (font_label), label);
    const auto channel = [] (float c) { return std::clamp (c, 0.f, 1.f); };
    const GdkRGBA rgba{ channel (p.color[0]), channel (p.color[1]),
                        channel (p.color[2]), 1 };
    gtk_color_dialog_button_set_rgba (swatch, &rgba);
    alignment.select (p.alignment);
    showing = false;
  }
};
}

panel_content
watermark_panel (const panel_context &context, instance_id id)
{
  auto panel = field_panel (context, id);
  auto state = std::make_shared<controls> (context, id);
  state->build ();
  auto *image = field_control (panel, "scale_img"),
       *marker = field_control (panel, "scale_svg");
  state->alignment.build (panel, GTK_WIDGET (state->grid),
                          [s = state.get ()] (int i)
                            {
                              s->alignment.select (i);
                              s->change (&watermark_settings::alignment, i);
                            });
  panel.refresh
      = [state, image, marker, refresh = panel.refresh] (const instance &item)
    {
      refresh (item);
      const auto p = item.params.as<watermark_settings> ();
      state->refresh (p);
      const bool advanced = p.scale_base == overlay_scale::advanced;
      gtk_widget_set_visible (image, advanced);
      gtk_widget_set_visible (marker, advanced);
    };
  panel.unbind = [state, unbind = panel.unbind]
    {
      state->unbind ();
      unbind ();
    };
  panel.reset = [state] { state->cancel (); };
  panel.refresh (present (context.find (id)));
  return panel;
}
}
