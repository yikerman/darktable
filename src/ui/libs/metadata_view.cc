/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "catalog/activity.h"
#include "catalog/library.h"
#include "core/geo.h"
#include "ui/gui/metadata_tags.hpp"
#include "ui/gui/view_router.hpp"

#include <cmath>
#include <format>
#include <glib/gi18n.h>

namespace dt::labels
{
namespace
{
std::string
_time (std::optional<activity_time> time)
{
  return time ? std::format ("{:%F %T}",
                             std::chrono::floor<std::chrono::seconds> (*time))
              : "-";
}

std::string
_coordinate (double value, bool latitude, bool pretty)
{
  const char direction
      = latitude ? (value < 0 ? 'S' : 'N') : (value < 0 ? 'W' : 'E');
  const int width = latitude ? 2 : 3;
  const double magnitude = std::abs (value);
  if (!pretty)
    return std::format ("{} {:0{}.6f}", direction, magnitude, width + 7);
  const int minutes = int (std::round (magnitude * 60000));
  return std::format ("{} {:0{}}° {:06.3f}'", direction, minutes / 60000,
                      width, (minutes % 60000) / 1000.);
}

std::string
_format (const std::string &key, const std::string &value)
{
  const auto number = fact_number (value);
  if (!number)
    return value;
  if (key == "aperture")
    return std::format ("f/{:.1f}", *number);
  if (key == "exposure" && *number > 0)
    return *number < 0.5 ? std::format ("1/{:.0f}", 1 / *number)
                         : std::format ("{} s", *number);
  if (key == "focal_length")
    return std::format ("{:.1f} mm", *number);
  if (key == "exposure_bias")
    return std::format ("{:+.2f} EV", *number);
  if (key == "focus_distance")
    return std::format ("{:.2f} m", *number);
  return value;
}

using rows = std::vector<std::pair<std::string, std::string>>;

rows
_details (desk &d)
{
  auto photos = d.targets ();
  if (photos.versions.empty ())
    return {};
  const auto id = photos.versions.front ();
  auto &store = d.store ();
  auto item = read_item (store, id);
  const auto source = item.version.source;
  const auto path
      = version_location (store, id).value_or (std::filesystem::path{});
  const auto versions = source_versions (store, source);
  const auto activity = read_activity (store, id);
  const bool local = std::ranges::any_of (source_locations (store, source),
                                          &source_location::offline);
  rows result{
    { _ ("filmroll"), path.parent_path ().filename ().string () },
    { _ ("image id"), std::to_string (id.value) },
    { _ ("group id"), std::to_string (read_place (store, id)->group) },
    { _ ("filename"), path.filename ().string () },
    { _ ("version"),
      std::to_string (std::ranges::find (versions, id) - versions.begin ()) },
    { _ ("full path"), path.string () },
    { _ ("local copy"), local ? _ ("yes") : _ ("no") },
    { _ ("import timestamp"), _time (activity.imported) },
    { _ ("change timestamp"), _time (activity.changed) },
    { _ ("export timestamp"), _time (activity.exported) },
    { _ ("print timestamp"), _time (activity.printed) },
    { _ ("rating"), item.facts.rejected ? _ ("rejected")
                                        : std::to_string (item.facts.rating) }
  };
  const auto add = [&] (std::string key, const std::string &value)
    {
      if (key != "gps" || value.empty ())
        {
          result.emplace_back (std::move (key), value);
          return;
        }
      const auto point = geo::parse_point (value);
      const bool pretty = d.settings ().get (pretty_location);
      result.emplace_back (_ ("latitude"),
                           _coordinate (point.latitude, true, pretty));
      result.emplace_back (_ ("longitude"),
                           _coordinate (point.longitude, false, pretty));
      if (point.elevation)
        {
          const auto e = *point.elevation;
          result.emplace_back (
              _ ("elevation"),
              pretty ? std::format ("{:.2f} {} {}", std::abs (e), _ ("m"),
                                    e < 0 ? _ ("below sea level")
                                          : _ ("above sea level"))
                     : std::format ("{:.2f} {}", e, _ ("m")));
        }
    };
  auto &camera = item.source_metadata;
  auto &edits = item.facts.metadata;
  auto field = [&] (const std::string &key, const std::string &label)
    {
      const auto original = camera.extract (key);
      const auto change = edits.extract (key);
      if (!change || original)
        add (label, original ? _format (key, original.mapped ()) : "-");
      if (change)
        {
          const auto value = change.mapped ().empty ()
                                 ? _ ("cleared")
                                 : _format (key, change.mapped ());
          if (original || change.mapped ().empty ())
            result.emplace_back (
                std::string (_ ("correction")) + " (" + label + ")", value);
          else
            add (label, value);
        }
    };
  field ("model", _ ("model"));
  field ("make", _ ("maker"));
  field ("lens", _ ("lens"));
  field ("aperture", _ ("aperture"));
  field ("exposure", _ ("exposure"));
  field ("exposure_bias", _ ("exposure bias"));
  field ("exposure_program", _ ("exposure program"));
  field ("white_balance", _ ("white balance"));
  field ("flash", _ ("flash"));
  camera.erase ("flash_fired");
  field ("metering_mode", _ ("metering mode"));
  field ("focal_length", _ ("focal length"));
  field ("crop_factor", _ ("crop factor"));
  field ("focus_distance", _ ("focus distance"));
  field ("iso", _ ("ISO"));
  field ("capture_time", _ ("datetime"));
  field ("width", _ ("width"));
  field ("height", _ ("height"));
  while (!camera.empty () || !edits.empty ())
    {
      const auto key = (!camera.empty () ? camera : edits).begin ()->first;
      auto label = key;
      std::ranges::replace (label, '_', ' ');
      field (key, label);
    }
  std::string tags;
  for (const auto &name : item.facts.tags)
    {
      if (!tags.empty ())
        tags += ", ";
      tags += d.settings ().get (omit_hierarchy)
                  ? name.substr (name.rfind ('|') + 1)
                  : name;
    }
  result.emplace_back (_ ("tags"), tags);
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
  return { .widget = GTK_WIDGET (grid),
           .update = [&d, grid]
             {
               int row = 0;
               for (const auto &[name, value] : _details (d))
                 {
                   for (int col : { 0, 1 })
                     {
                       const auto &text = col ? value : name;
                       auto *widget = gtk_grid_get_child_at (grid, col, row);
                       if (!widget)
                         {
                           widget = gtk_label_new (nullptr);
                           auto *label = GTK_LABEL (widget);
                           gtk_label_set_ellipsize (
                               label, col ? PANGO_ELLIPSIZE_MIDDLE
                                          : PANGO_ELLIPSIZE_END);
                           gtk_label_set_max_width_chars (label,
                                                          col ? 20 : 11);
                           gtk_label_set_selectable (label, col);
                           gtk_label_set_xalign (label, 0);
                           gtk_widget_set_hexpand (widget, col);
                           gtk_grid_attach (grid, widget, col, row, 1, 1);
                         }
                       if (text != gtk_label_get_text (GTK_LABEL (widget)))
                         {
                           gtk_label_set_text (GTK_LABEL (widget),
                                               text.c_str ());
                           gtk_widget_set_tooltip_text (widget, text.c_str ());
                         }
                     }
                   ++row;
                 }
               while (gtk_grid_get_child_at (grid, 0, row))
                 gtk_grid_remove_row (grid, row);
             } };
}
}
