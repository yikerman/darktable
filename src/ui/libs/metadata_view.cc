/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "catalog/keywords.h"
#include "catalog/variables.hpp"
#include "ui/gui/desktop/input.h"
#include "ui/gui/metadata_tags.hpp"
#include "ui/gui/view_router.hpp"
#include "ui/views/darkroom.hpp"

#include <cmath>
#include <format>
#include <glib/gi18n.h>

namespace dt::labels
{
namespace
{
std::string
_time (GDateTime *date)
{
  if (!date)
    return "-";
  g_autofree char *text = g_date_time_format (date, "%a %x %X");
  return text;
}

std::string
_coordinate (double value, bool latitude, bool pretty)
{
  const char direction
      = latitude ? (value < 0 ? 'S' : 'N') : (value < 0 ? 'W' : 'E');
  const int width = latitude ? 2 : 3;
  if (!pretty)
    return std::format ("{} {:0{}.6f}", direction, std::abs (value),
                        width + 7);
  return pretty_coordinate (value, latitude);
}

std::string
_format (const std::string &key, const std::string &value, bool pretty,
         bool milliseconds)
{
  if (key == "capture_time")
    {
      g_autoptr (GTimeZone) zone = g_time_zone_new_utc ();
      g_autoptr (GDateTime) date
          = g_date_time_new_from_iso8601 (value.c_str (), zone);
      if (!date)
        return value;
      auto text = _time (date);
      if (milliseconds)
        text += std::format (".{:03}",
                             g_date_time_get_microsecond (date) / 1000);
      return text;
    }
  const auto number = fact_number (value);
  if (!number)
    return value;
  if (key == "latitude" || key == "longitude")
    return _coordinate (*number, key == "latitude", pretty);
  if (key == "elevation")
    return pretty ? std::format ("{:.2f} {} {}", std::abs (*number), _ ("m"),
                                 *number < 0 ? _ ("below sea level")
                                             : _ ("above sea level"))
                  : std::format ("{:.2f} {}", *number, _ ("m"));
  if (key == "aperture")
    return std::format ("f/{:.1f}", *number);
  if (key == "exposure" && *number > 0)
    return format_exposure (*number);
  if (key == "focal_length" || key == "focal_length_35")
    return std::format ("{:.1f} mm", *number);
  if (key == "exposure_bias")
    return std::format ("{:+.2f} EV", *number);
  if (key == "crop_factor")
    return *number ? std::format ("{:.1f}", *number) : "-";
  if (key == "focus_distance")
    return *number >= 0xffffff00 ? _ ("infinity")
           : *number             ? std::format ("{:.2f} m", *number)
                                 : "-";
  if (key == "iso")
    return std::format ("{:.0f}", *number);
  return value;
}

std::string
_tags (const std::optional<std::vector<std::string>> &names, bool categories)
{
  if (!names)
    return _ ("<various values>");
  std::string text;
  for (const auto &path : *names)
    {
      const auto split = path.rfind ('|');
      if (!text.empty ())
        text += categories ? "\n" : ", ";
      if (categories && split != path.npos)
        {
          const auto parent = path.substr (0, split);
          text += parent.substr (parent.rfind ('|') + 1) + ": ";
        }
      text += path.substr (split + 1);
    }
  return text.empty () ? "-" : text;
}

void
_equivalent (common_values &values)
{
  const auto lens = values.find ("focal_length"),
             factor = values.find ("crop_factor");
  if (lens == values.end () || factor == values.end ())
    return;
  if (!lens->second || !factor->second)
    values["focal_length_35"] = {};
  else if (const auto focal = fact_number (*lens->second),
           crop = fact_number (*factor->second);
           focal && crop && *crop)
    values["focal_length_35"] = fact_text (*focal * *crop);
}

void
_internal (selection_information &data)
{
  auto &library = data.library;
  auto &film = library.at ("filmroll");
  if (film)
    film = std::filesystem::path (*film).filename ().string ();
  for (auto *key : { "imported", "changed", "exported", "printed" })
    if (auto &stamp = library.at (key); stamp && !stamp->empty ())
      {
        g_autoptr (GDateTime) date
            = g_date_time_new_from_unix_local (std::stoll (*stamp) / 1000);
        stamp = _time (date);
      }
  auto &local = library.at ("local");
  auto &rating = library.at ("rating");
  const auto value = [&] (const char *key) -> std::optional<std::string>
    {
      auto it = data.camera.find (key);
      return it == data.camera.end () ? std::optional<std::string> ("")
                                      : it->second;
    };
  const auto kind = value ("kind"), mono = value ("monochrome");
  auto &flags = library["flags"];
  if (rating && local && kind && mono)
    {
      std::string text (13, '.');
      text[0] = rating->front ();
      if (*kind == "standard")
        text[3] = 'l';
      if (*kind == "raw")
        text[4] = 'r';
      if (*kind == "hdr")
        text[5] = 'h';
      if (*local == "1")
        text[8] = 'c';
      if (*mono == "1")
        text[11] = 'm';
      flags = text;
    }
  if (local)
    local = *local == "1" ? _ ("yes") : _ ("no");
  if (rating == "x")
    rating = _ ("rejected");
  library["tags"] = _tags (data.tags, false);
  library["categories"] = _tags (data.categories, true);
}
}

field_list
information_fields (desk &d)
{
  field_list fields{ { "filmroll", _ ("filmroll") },
                     { "id", _ ("image id") },
                     { "group", _ ("group id") },
                     { "filename", _ ("filename") },
                     { "version", _ ("version") },
                     { "path", _ ("full path") },
                     { "local", _ ("local copy") },
                     { "imported", _ ("import timestamp") },
                     { "changed", _ ("change timestamp") },
                     { "exported", _ ("export timestamp") },
                     { "printed", _ ("print timestamp") },
                     { "flags", _ ("flags") },
                     { "model", _ ("model") },
                     { "make", _ ("maker") },
                     { "lens", _ ("lens") },
                     { "aperture", _ ("aperture") },
                     { "exposure", _ ("exposure") },
                     { "exposure_bias", _ ("exposure bias") },
                     { "exposure_program", _ ("exposure program") },
                     { "white_balance", _ ("white balance") },
                     { "flash", _ ("flash") },
                     { "metering_mode", _ ("metering mode") },
                     { "focal_length", _ ("focal length") },
                     { "focal_length_35", _ ("35mm equiv focal length") },
                     { "crop_factor", _ ("crop factor") },
                     { "focus_distance", _ ("focus distance") },
                     { "iso", _ ("ISO") },
                     { "capture_time", _ ("datetime") },
                     { "width", _ ("width") },
                     { "height", _ ("height") },
                     { "export_width", _ ("export width") },
                     { "export_height", _ ("export height") },
                     { "latitude", _ ("latitude") },
                     { "longitude", _ ("longitude") },
                     { "elevation", _ ("elevation") },
                     { "tags", _ ("tags") },
                     { "categories", _ ("categories") },
                     { "rating", _ ("rating") } };
  for (const auto &field : editor_fields (d))
    if (field.key != "gps"
        && std::ranges::find (fields, field.key, &metadata_field::key)
               == fields.end ())
      fields.push_back ({ field.key, field.label });
  for (const auto &extra :
       field_list{ { "artist", _ ("artist"), false },
                   { "copyright", _ ("copyright"), false },
                   { "exif_make", _ ("exif make"), false },
                   { "exif_model", _ ("exif model"), false },
                   { "full_width", _ ("full width"), false },
                   { "full_height", _ ("full height"), false },
                   { "kind", _ ("kind"), false },
                   { "monochrome", _ ("monochrome"), false } })
    if (std::ranges::find (fields, extra.key, &metadata_field::key)
        == fields.end ())
      fields.push_back (extra);
  return fields;
}

namespace
{
struct detail
{
  std::string label, value;
  bool filmroll = false;
};
using rows = std::vector<detail>;

rows
_details (desk &d)
{
  auto photos = d.targets ();
  auto data = selected_information (d.store (), photos.versions);
  if (!photos.versions.empty ())
    _internal (data);
  if (photos.versions.size () == 1 && d.editor ())
    if (const auto area
        = d.editor ()->processed_bounds (photos.versions.front ()))
      {
        data.library["export_width"] = std::to_string (area->width);
        data.library["export_height"] = std::to_string (area->height);
      }
  if (data.corrections.contains ("focal_length")
      || data.corrections.contains ("crop_factor"))
    {
      auto corrected = data.corrections;
      corrected.insert (data.camera.begin (), data.camera.end ());
      _equivalent (corrected);
      if (auto equivalent = corrected.extract ("focal_length_35"))
        data.corrections.insert (std::move (equivalent));
    }
  _equivalent (data.camera);
  auto fields = information_fields (d);
  for (const auto &[key, value] : data.corrections)
    if (std::ranges::find (fields, key, &metadata_field::key) == fields.end ())
      fields.push_back ({ key, key });
  fields = ordered_fields (d.settings (), false, std::move (fields));
  const bool pretty = d.settings ().get (pretty_location);
  const bool milliseconds = d.settings ().get (show_milliseconds);
  rows result;
  for (const auto &[key, label, visible, privacy] : fields)
    if (visible)
      {
        const auto library = data.library.find (key);
        if (library != data.library.end ())
          {
            const auto &text = library->second;
            result.emplace_back (label,
                                 !text            ? _ ("<various values>")
                                 : text->empty () ? "-"
                                                  : *text,
                                 key == "filmroll");
            continue;
          }
        auto show = [&] (const std::optional<std::string> &value)
          {
            return !value ? std::string (_ ("<various values>"))
                   : value->empty ()
                       ? std::string (_ ("cleared"))
                       : _format (key, *value, pretty, milliseconds);
          };
        auto camera = data.camera.find (key),
             edit = data.corrections.find (key);
        if (camera != data.camera.end ())
          result.emplace_back (label, show (camera->second));
        else if (edit == data.corrections.end ())
          result.emplace_back (label, "-");
        if (edit != data.corrections.end ())
          result.emplace_back (
              camera != data.camera.end () || edit->second == ""
                  ? std::string (_ ("correction")) + " (" + label + ")"
                  : label,
              show (edit->second));
      }
  return result;
}
}

panel_instance
information (desk &d)
{
  auto *grid = GTK_GRID (gtk_grid_new ());
  gtk_widget_set_margin_start (GTK_WIDGET (grid), 10);
  gtk_widget_set_margin_end (GTK_WIDGET (grid), 10);
  gtk_widget_set_margin_top (GTK_WIDGET (grid), 4);
  gtk_grid_set_column_spacing (grid, 8);
  auto *scroll = GTK_SCROLLED_WINDOW (gtk_scrolled_window_new ());
  gtk_scrolled_window_set_policy (scroll, GTK_POLICY_NEVER,
                                  GTK_POLICY_AUTOMATIC);
  gtk_scrolled_window_set_max_content_height (scroll, 1000);
  gtk_scrolled_window_set_propagate_natural_height (scroll, true);
  gtk_scrolled_window_set_child (scroll, GTK_WIDGET (grid));
  return {
    .widget = GTK_WIDGET (scroll),
    .update =
        [&d, grid]
      {
        int row = 0;
        for (const auto &[name, value, roll] : _details (d))
          {
            for (int col : { 0, 1 })
              {
                const auto &text = col ? value : name;
                auto *widget = gtk_grid_get_child_at (grid, col, row);
                if (!widget)
                  {
                    widget = gtk_label_new (nullptr);
                    auto *label = GTK_LABEL (widget);
                    gtk_label_set_ellipsize (label,
                                             col ? PANGO_ELLIPSIZE_MIDDLE
                                                 : PANGO_ELLIPSIZE_END);
                    gtk_label_set_max_width_chars (label, col ? 20 : 11);
                    gtk_label_set_selectable (label, col);
                    gtk_label_set_xalign (label, 0);
                    gtk_widget_set_hexpand (widget, col);
                    gtk_grid_attach (grid, widget, col, row, 1, 1);
                  }
                const bool jump = col && roll;
                const bool changed_role
                    = jump
                      != (std::string_view (gtk_widget_get_name (widget))
                          == "filmroll");
                if (changed_role)
                  {
                    gtk_widget_set_name (widget, jump ? "filmroll" : nullptr);
                    if (jump)
                      bind_input (widget,
                                  { .double_click = [&d] (pointer_sample)
                                      { d.run ("collect/filmroll"); },
                                    .capture = true });
                    else
                      unbind_input (widget);
                  }
                if (changed_role
                    || text != gtk_label_get_text (GTK_LABEL (widget)))
                  {
                    if (col && text == _ ("<various values>"))
                      {
                        g_autofree char *italic = g_markup_printf_escaped (
                            "<i>%s</i>", text.c_str ());
                        gtk_label_set_markup (GTK_LABEL (widget), italic);
                      }
                    else
                      gtk_label_set_text (GTK_LABEL (widget), text.c_str ());
                    if (jump && text != "-" && text != _ ("<various values>"))
                      {
                        g_autofree char *tooltip = g_strdup_printf (
                            _ ("double-click to jump to film roll\n%s"),
                            text.c_str ());
                        gtk_widget_set_tooltip_text (widget, tooltip);
                      }
                    else
                      gtk_widget_set_tooltip_text (widget, text.c_str ());
                  }
              }
            ++row;
          }
        while (gtk_grid_get_child_at (grid, 0, row))
          gtk_grid_remove_row (grid, row);
      },
    .reset = [&d] { information_presets (d).apply ("[]"); },
    .presets = information_presets (d)
  };
}
}
