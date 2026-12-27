/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "catalog/variables.hpp"
#include "catalog/catalog_schema/sql.h"
#include "core/geo.h"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <format>
#include <glib/gi18n.h>
#include <ranges>
#include <stdexcept>
#include <utility>

namespace dt
{
std::string
format_exposure (float seconds)
{
  if (seconds >= 1)
    return std::format ("{:.{}f}″", seconds,
                        seconds == std::nearbyint (seconds) ? 0 : 1);
  if (seconds == 0)
    return "1/inf";
  if (seconds < .29f || std::nearbyint (1.f / seconds) == 1.f / seconds)
    return std::format ("1/{:.0f}", 1. / seconds);
  if (10 * std::nearbyint (10.f / seconds) == std::nearbyint (100.f / seconds))
    return std::format ("1/{:.1f}", 1. / seconds);
  return std::format ("{:.1f}″", seconds);
}

static char
_direction (double degrees, bool latitude)
{
  return latitude ? (degrees < 0 ? 'S' : 'N') : (degrees < 0 ? 'W' : 'E');
}

std::string
pretty_coordinate (double degrees, bool latitude)
{
  float whole;
  const auto fraction = std::modf (float (std::abs (degrees)), &whole);
  return std::format ("{} {:0{}}° {:06.3f}'", _direction (degrees, latitude),
                      int (whole), latitude ? 2 : 3, fraction * 60.);
}

variable_environment
capture_environment ()
{
  g_autoptr (GDateTime) now = g_date_time_new_now_local ();
  g_autofree char *time = g_date_time_format_iso8601 (now);
  const std::string home = g_get_home_dir ();
  const auto *pictures = g_get_user_special_dir (G_USER_DIRECTORY_PICTURES);
  const auto *desktop = g_get_user_special_dir (G_USER_DIRECTORY_DESKTOP);
  return { time, g_get_user_name (), home,
           pictures ? pictures : home + "/Pictures", desktop ? desktop : "" };
}

namespace
{
using view = std::string_view;

std::string
_sidecar (std::filesystem::path path)
{
  if (path.empty ())
    return {};
  for (const char *extension : { ".txt", ".TXT" })
    {
      std::error_code error;
      if (std::filesystem::is_regular_file (path.replace_extension (extension),
                                            error))
        {
          g_autofree char *contents = nullptr;
          if (g_file_get_contents (path.c_str (), &contents, nullptr, nullptr))
            return "\n" + std::string (contents);
          break;
        }
    }
  return {};
}

// look up only definitions on paths to attached tags, by the indexed name
void
_tags (catalog_store &store, output_variables &v, tag_options options)
{
  if (v.local_tags.empty ())
    return;
  statement rows (store, R"SQL(
    WITH RECURSIVE paths(name,separator) AS (
      SELECT name,instr(name||'|','|') FROM tags
      JOIN version_tags ON tag=id WHERE version=?
      UNION ALL
      SELECT name,separator+instr(substr(name,separator+1)||'|','|')
      FROM paths WHERE separator<=length(name)
    )
    SELECT t.name,t.category,t.private,s.name FROM tags t
    LEFT JOIN tag_synonyms s ON s.tag=t.id AND ?
    WHERE t.name IN (SELECT substr(name,1,separator-1) FROM paths)
  )SQL",
                  v.id.value, int (options.synonyms));
  std::map<std::string, tag_definition, std::less<>> definitions;
  while (rows.step ())
    {
      auto &tag = definitions[rows.text (0)];
      tag.category = rows.integer (1);
      tag.is_private = rows.integer (2) && !options.include_private;
      if (!rows.is_null (3))
        tag.synonyms.insert (rows.text (3));
    }
  for (const auto &tag : v.local_tags)
    {
      bool hidden = false;
      for (auto part : tag | std::views::split ('|'))
        {
          const view path (tag.begin (), part.end ());
          const auto it = definitions.find (path);
          if (it == definitions.end ())
            {
              if (!options.omit_hierarchy)
                v.flat_tags.emplace (part.begin (), part.end ());
              continue;
            }
          const auto &def = it->second;
          if (def.is_private)
            {
              // only a private category hides the flat names of its children
              hidden = true;
              if (def.category)
                break;
            }
          else if (!def.category)
            {
              v.flat_tags.emplace (part.begin (), part.end ());
              v.flat_tags.insert_range (def.synonyms);
            }
        }
      if (!hidden)
        v.hierarchical_tags.insert (tag);
    }
}
}

output_variables
capture_variables (catalog_store &store, version_id id, tag_options options)
{
  output_variables v;
  {
    // keep the same SQLite read snapshot until all the facts are captured
    statement next (
        store, "SELECT coalesce(max(id),0)+1 FROM versions WHERE removed=0");
    next.step ();
    v.id = id;
    v.next_id = { next.integer (0) };
    v.path = version_location (store, id).value_or (std::filesystem::path{});
    const auto versions = location_versions (store, v.path);
    v.version = std::ranges::find (versions, id) - versions.begin ();
    v.multiple = versions.size () > 1;
    auto facts = read_facts (store, id);
    v.stars = facts.rejected ? -1 : facts.rating;
    v.labels = std::move (facts.labels);
    v.local_tags = std::move (facts.tags);
    v.metadata = effective_metadata (store, id);
    _tags (store, v, options);
    if (!options.local_categories)
      v.local_tags.clear ();
  }
  v.sidecar = _sidecar (v.path);
  return v;
}

namespace
{
std::string
_join (const auto &values, view separator)
{
  std::string result;
  for (const auto &part : values)
    {
      if (!result.empty ())
        result += separator;
      result += part;
    }
  return result;
}

view
_take (view &s, std::size_t length)
{
  const auto part = s.substr (0, length);
  s.remove_prefix (part.size ());
  return part;
}

bool
_consume (view &s, char c)
{
  if (!s.starts_with (c))
    return false;
  s.remove_prefix (1);
  return true;
}

int
_integer (view &s)
{
  if (s.empty ())
    return 0;
  int value;
  const auto [end, ec]
      = std::from_chars (s.data (), s.data () + s.size (), value);
  if (ec != std::errc{})
    return 0;
  s.remove_prefix (end - s.data ());
  return value;
}

std::string
_field (const output_variables &v, const std::string &key)
{
  auto found = v.metadata.find (key);
  return found == v.metadata.end () ? "" : found->second;
}

std::string
_date (const output_variables &v, view name)
{
  const bool exif = name.starts_with ("EXIF.") || name.starts_with ("EXIF_");
  if (exif)
    name.remove_prefix (5);
  struct token
  {
    view name, alias;
    const char *format;
  };
  static constexpr std::array formats{
    token{ "YEAR.SHORT", "DATE.SHORT_YEAR", "%y" },
    token{ "YEAR", "DATE.LONG_YEAR", "%Y" },
    token{ "MONTH.SHORT", "DATE.SHORT_MONTH", "%b" },
    token{ "MONTH.LONG", "DATE.LONG_MONTH", "%B" },
    token{ "MONTH", "DATE.MONTH", "%m" },
    token{ "DAY", "DATE.DAY", "%d" },
    token{ "HOUR.AMPM", "DATE.HOUR_AMPM", "%I %p" },
    token{ "HOUR", "DATE.HOUR", "%H" },
    token{ "MINUTE", "DATE.MINUTE", "%M" },
    token{ "SECOND", "DATE.SECOND", "%S" },
    token{ "MSEC", "", "%f" },
    token{ "DATE", "", "%Y:%m:%d %H:%M:%S" },
    token{ "DATE.REGIONAL", "", "%x" },
    token{ "TIME.REGIONAL", "", "%X" }
  };
  if (name == "SHORT_YEAR")
    name = "YEAR.SHORT";
  for (const auto &token : formats)
    if (token.name == name || (!token.alias.empty () && token.alias == name))
      {
        g_autoptr (GTimeZone) utc = g_time_zone_new_utc ();
        g_autoptr (GDateTime) date
            = exif ? g_date_time_new_from_iso8601 (
                         _field (v, "capture_time").c_str (), utc)
                   : nullptr;
        if (!date)
          date = g_date_time_new_from_iso8601 (v.environment.time.c_str (),
                                               utc);
        if (!date)
          throw std::invalid_argument (_ ("invalid session date"));
        g_autofree char *text = g_date_time_format (date, token.format);
        if (name == "MSEC")
          return std::string (text, 3);
        if (name == "DATE" && v.milliseconds)
          return std::format ("{}.{:03}", text,
                              g_date_time_get_microsecond (date) / 1000);
        return text;
      }
  return {};
}

std::string
_location (const output_variables &v, view name, bool info)
{
  const auto gps = _field (v, "gps");
  const bool altitude = name == "ELEVATION" || name == "GPS.ELEVATION";
  if (gps.empty ())
    return altitude ? "nan" : "";
  const auto p = geo::parse_point (gps);
  if (name == "GPS.LOCATION.ICON")
    return "📌";
  const auto coordinate = [&] (double d, bool latitude)
    {
      if (info && v.pretty_location)
        return pretty_coordinate (d, latitude);
      return std::format ("{}{:0{}.6f}", _direction (d, latitude),
                          std::abs (d), latitude ? 9 : 10);
    };
  if (name == "LATITUDE" || name == "GPS.LATITUDE")
    return coordinate (p.latitude, true);
  if (name == "LONGITUDE" || name == "GPS.LONGITUDE")
    return coordinate (p.longitude, false);
  if (altitude)
    return p.elevation ? std::format ("{:.2f}", *p.elevation) : "nan";
  if (name == "GPS.LOCATION")
    {
      auto text = coordinate (p.latitude, true) + ", "
                  + coordinate (p.longitude, false);
      if (p.elevation)
        text += std::format (", {:.2f}", *p.elevation);
      return text;
    }
  return {};
}

std::string
_labels (const output_variables &v, bool icons)
{
  constexpr std::array names{ N_ ("red"), N_ ("yellow"), N_ ("green"),
                              N_ ("blue"), N_ ("purple") };
  std::string result;
  for (const auto label : v.labels)
    if (icons)
      result += std::format ("<span foreground='#{:06x}'>⬤ </span>",
                             label_colors.at (label));
    else
      {
        if (!result.empty ())
          result += ',';
        result += _ (names.at (label));
      }
  return result;
}

std::string
_dimension (const output_variables &v, view name)
{
  const bool width = name.starts_with ("WIDTH.") || name.ends_with ("_WIDTH");
  const auto kind = name.starts_with ("WIDTH.") || name.starts_with ("HEIGHT.")
                        ? name.substr (name.find ('.') + 1)
                        : name.substr (0, name.find ('_'));
  const auto size = [&] (output_variables::size value)
    { return width ? value.width : value.height; };
  if (kind == "MAX")
    return std::to_string (size (v.maximum));
  if (kind == "EXPORT" && size (v.exported))
    return std::to_string (size (v.exported));
  if ((kind == "EXPORT" || kind == "CROP") && size (v.crop))
    return std::to_string (size (v.crop));
  if (kind == "SENSOR" || kind == "RAW" || kind == "CROP" || kind == "EXPORT")
    {
      const auto field = kind == "SENSOR"
                             ? (width ? "full_width" : "full_height")
                             : (width ? "width" : "height");
      const auto value = _field (v, field);
      return value.empty () ? "0" : value;
    }
  return {};
}

std::string
_filename (const std::filesystem::path &path, view name, int levels)
{
  if (path.empty ())
    return {};
  const auto file = path.filename ().string ();
  const auto dot = file.rfind ('.');
  if (name == "FILE.BASE_NAME" || name == "FILE.NAME" || name == "FILE_NAME"
      || name == "IMAGE.BASENAME")
    return file.substr (0, dot);
  if (name == "FILE.EXTENSION" || name == "FILE_EXTENSION")
    return dot == file.npos ? "" : file.substr (dot + 1);
  const auto dir
      = path.has_parent_path () ? path.parent_path ().string () : ".";
  if (name == "FILE.FOLDER" || name == "FILE_FOLDER"
      || name == "FILE.DIRECTORY" || name == "FILE_DIRECTORY")
    return dir;
  if (name == "ROLL.NAME" || name == "ROLL_NAME")
    {
      auto end = dir.size ();
      for (int i = 0; i < std::clamp (levels, 1, 5); ++i)
        {
          end = dir.rfind ('/', end - 1);
          if (!end || end == dir.npos)
            return dir;
        }
      return dir.substr (end + 1);
    }
  return {};
}

std::string
_camera (const output_variables &v, view name, bool info)
{
  const auto number = [&] (const char *key, float fallback = 0.f)
    { return float (fact_number (_field (v, key)).value_or (fallback)); };
  const auto iso
      = [&] { return std::trunc (number ("iso", v.id.value ? 0 : 100)); };
  if (name == "IMAGE.EXIF")
    return std::format ("{} f/{:.1f} {:.0f}mm ISO {:.0f}",
                        format_exposure (number ("exposure")),
                        number ("aperture"),
                        std::trunc (number ("focal_length")), iso ());
  if (name == "EXIF.ISO" || name == "EXIF_ISO")
    return std::format ("{:.0f}", iso ());
  if (name == "EXIF.EXPOSURE" || name == "EXIF_EXPOSURE")
    {
      auto text = format_exposure (number ("exposure"));
      if (!info)
        std::ranges::replace (text, '/', '_');
      return text;
    }
  if (name == "EXIF.EXPOSURE.BIAS" || name == "EXIF_EXPOSURE_BIAS")
    return _field (v, "exposure_bias").empty ()
               ? ""
               : std::format ("{:+.2f}", number ("exposure_bias"));
  if (name == "EXIF.APERTURE" || name == "EXIF_APERTURE")
    return std::format ("{:.1f}", number ("aperture"));
  if (name == "EXIF.CROP_FACTOR")
    return std::format ("{:.1f}", number ("crop_factor"));
  if (name == "EXIF.FOCAL.LENGTH.EQUIV")
    return std::format ("{:.1f}",
                        number ("focal_length") * number ("crop_factor"));
  if (name == "EXIF.FOCAL.LENGTH" || name == "EXIF_FOCAL_LENGTH")
    return std::format ("{:.1f}", number ("focal_length"));
  if (name == "EXIF.FOCUS.DISTANCE" || name == "EXIF_FOCUS_DISTANCE")
    return std::format ("{:.2f}", number ("focus_distance"));
  if (name == "EXIF.FLASH.ICON")
    return _field (v, "flash_fired") == "1" ? "⚡" : "";
  if (name == "EXIF.FLASH")
    {
      const auto fired = _field (v, "flash_fired");
      return fired.empty () ? (v.id.value ? _ ("no info") : "")
             : fired == "1" ? _ ("yes")
                            : _ ("no");
    }
  return _date (v, name);
}

struct axis
{
  std::vector<view> paths{};
  std::size_t index = 0;
};
using axes = std::map<view, axis>;

view
_component (view path, int level)
{
  for (auto part : path | std::views::split ('|'))
    if (level-- == 0)
      return view (part);
  return {};
}

std::string
_category (const std::set<std::string> &tags, view name, int level,
           axes *lists)
{
  const auto prefix = std::string (name) + "|";
  const auto matching
      = [&] (const auto &tag) { return tag.starts_with (prefix); };
  if (lists)
    {
      auto [it, inserted] = lists->try_emplace (name);
      auto &list = it->second;
      if (inserted)
        for (const auto &tag : tags | std::views::filter (matching))
          list.paths.push_back (view (tag).substr (prefix.size ()));
      return list.paths.empty ()
                 ? ""
                 : std::string (_component (list.paths[list.index], level));
    }
  std::vector<view> parts;
  std::set<view> seen;
  for (const auto &tag : tags | std::views::filter (matching))
    {
      const auto part = _component (view (tag).substr (prefix.size ()), level);
      if (!part.empty () && seen.insert (part).second)
        parts.push_back (part);
    }
  return _join (parts, ",");
}

std::string
_value (const output_variables &v, view name, view first, view second,
        bool info, variable_context context, axes *lists)
{
  const int n = _integer (first);
  const auto width = [&] (int fallback)
    { return n > 0 ? int (static_cast<unsigned char> (n)) : fallback; };
  if (name == "CATEGORY" || name == "CATEGORY_EACH")
    return _category (context == variable_context::markup
                              && !v.local_tags.empty ()
                          ? v.local_tags
                          : v.hierarchical_tags,
                      second, n, name == "CATEGORY_EACH" ? lists : nullptr);
  if (name == "SEQUENCE")
    return std::format (
        "{:0{}}", v.sequence + std::max (1, _integer (second)) - 1, width (4));
  if (name == "CONFLICT")
    return v.conflict ? std::format ("{:0{}}", v.conflict, width (2)) : "";
  if (name == "ID" || name == "IMAGE.ID" || name == "IMAGE.ID.NEXT")
    return std::format ("{:0{}}",
                        name == "IMAGE.ID.NEXT" ? v.next_id.value : v.id.value,
                        width (1));
  if (name == "VERSION" || name == "VERSION.IF_MULTI"
      || name == "VERSION_IF_MULTI")
    return name == "VERSION" || v.multiple ? std::to_string (v.version) : "";
  if (name == "JOBCODE")
    return v.jobcode.empty () ? (info ? "infos" : "export") : v.jobcode;
  if (name == "EXPORT.EXTENSION")
    return v.export_extension;
  if (name == "IMAGE.FILENAME")
    return v.path.string ();
  if (name.starts_with ("FILE") || name.starts_with ("ROLL")
      || name == "IMAGE.BASENAME")
    return _filename (v.path, name, width (1));
  if (name == "NL")
    return info ? (v.html_newline ? "&#13;" : "\n") : "";
  if (name == "SIDECAR_TXT")
    return info ? v.sidecar : "";
  if (name == "STARS")
    return std::to_string (v.stars);
  if (name == "RATING.ICONS" || name == "RATING_ICONS"
      || name == "Xmp.xmp.Rating")
    {
      std::string stars;
      for (int i = 0; i < v.stars; ++i)
        stars += "★";
      return v.stars == -1 ? "X" : stars;
    }
  if (name == "LABELS")
    return _labels (v, false);
  if (name == "TAGS" || name == "IMAGE.TAGS")
    return _join (v.flat_tags, ", ");
  if (name == "IMAGE.TAGS.HIERARCHY")
    return _join (v.hierarchical_tags, ", ");
  if (name == "WORKSPACE.LABEL")
    return v.workspace;
  if (name == "OPENCL.ACTIVATED" || name == "OPENCL_ACTIVATED")
    return v.opencl ? _ ("yes") : _ ("no");
  if (name == "DARKTABLE.VERSION" || name == "DARKTABLE_VERSION")
    return DT_VERSION;
  if (name == "DARKTABLE.NAME" || name == "DARKTABLE_NAME")
    return "darktable";
  if (name == "USERNAME")
    return v.environment.username;
  if (name == "FOLDER.HOME" || name == "HOME_FOLDER" || name == "HOME")
    return v.environment.home;
  if (name == "FOLDER.PICTURES" || name == "PICTURES_FOLDER")
    return v.environment.pictures;
  if (name == "FOLDER.DESKTOP" || name == "DESKTOP_FOLDER"
      || name == "DESKTOP")
    return v.environment.desktop;
  if (name.starts_with ("WIDTH.") || name.ends_with ("_WIDTH")
      || name.starts_with ("HEIGHT.") || name.ends_with ("_HEIGHT"))
    return _dimension (v, name);
  if (name.starts_with ("GPS.") || name == "LATITUDE" || name == "LONGITUDE"
      || name == "ELEVATION")
    return _location (v, name, info);

  struct field
  {
    view name, alias;
    const char *key;
  };
  static constexpr std::array fields{
    field{ "EXIF.MAKER", "MAKER", "make" },
    field{ "EXIF.MODEL", "MODEL", "model" },
    field{ "EXIF.LENS", "LENS", "lens" },
    field{ "EXIF.METERING", "", "metering_mode" },
    field{ "EXIF.WHITEBALANCE", "", "white_balance" },
    field{ "EXIF.EXPOSURE.PROGRAM", "", "exposure_program" },
    field{ "VERSION.NAME", "VERSION_NAME", "version_name" },
    field{ "Xmp.darktable.version_name", "", "version_name" },
    field{ "Xmp.xmpMM.PreservedFileName", "", "preserved_filename" },
    field{ "Xmp.acdsee.notes", "", "notes" },
    field{ "Xmp.dc.title", "TITLE", "title" },
    field{ "Xmp.dc.description", "DESCRIPTION", "description" },
    field{ "Xmp.dc.publisher", "PUBLISHER", "publisher" },
    field{ "Xmp.dc.creator", "CREATOR", "creator" },
    field{ "Xmp.dc.rights", "RIGHTS", "rights" }
  };
  for (const auto &field : fields)
    if (name == field.name || (!field.alias.empty () && name == field.alias))
      return _field (v, field.key);
  if (name.starts_with ("Xmp."))
    return _field (v, std::string (name));
  return _camera (v, name, info);
}

std::string
_slice (const std::string &value, view &input)
{
  const auto count = g_utf8_strlen (value.c_str (), -1);
  const auto offset = _integer (input);
  const auto begin = offset < 0 ? std::max (0L, count + offset)
                                : std::min<long> (count, offset);
  auto end = count;
  if (_consume (input, ':'))
    {
      const auto length = _integer (input);
      end = length < 0 ? std::max (begin, count + length)
                       : std::min (count, begin + length);
    }
  const auto *start = g_utf8_offset_to_pointer (value.c_str (), begin);
  return std::string (start,
                      g_utf8_offset_to_pointer (start, end - begin) - start);
}

std::string
_case (const std::string &value, bool upper, bool all)
{
  if (value.empty ())
    return {};
  if (all)
    {
      g_autofree char *changed
          = (upper ? g_utf8_strup : g_utf8_strdown) (value.c_str (), -1);
      return changed;
    }
  const auto first = g_utf8_get_char (value.c_str ());
  std::array<char, 6> bytes;
  const auto n = g_unichar_to_utf8 (upper ? g_unichar_toupper (first)
                                          : g_unichar_tolower (first),
                                    bytes.data ());
  return std::string (bytes.data (), n) + g_utf8_next_char (value.c_str ());
}

struct expression
{
  view prefix{};
  std::string value{}, argument{};
  char operation = 0, mode = 0;
  std::optional<std::string> pattern{};

  std::string
  finish ()
  {
    switch (operation)
      {
      case '-':
      case '+':
        if (value.empty () == (operation == '-'))
          return std::move (argument);
        break;
      case '#':
        if (value.starts_with (argument))
          value.erase (0, argument.size ());
        break;
      case '%':
        if (value.ends_with (argument))
          value.resize (value.size () - argument.size ());
        break;
      case '/':
        if (!pattern)
          return std::string (prefix) + argument + ")";
        if (mode == '#' && !value.starts_with (*pattern))
          break;
        if (mode == '%' && !value.ends_with (*pattern))
          break;
        if (mode == '/' && pattern->empty ())
          break;
        for (auto at = mode == '%' ? value.size () - pattern->size ()
                                   : value.find (*pattern);
             at != value.npos;
             at = value.find (*pattern, at + argument.size ()))
          {
            value.replace (at, pattern->size (), argument);
            if (mode != '/')
              break;
          }
        break;
      }
    return std::move (value);
  }
};

bool
_start (expression &e, view &input, const output_variables &v,
        variable_context context, axes *lists)
{
  auto s = input.substr (2);
  auto name = _take (
      s,
      s.find_first_not_of (
          "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789._"));
  view first, second;
  if (name.size () == 9 && g_ascii_isdigit (name.back ())
      && (name.starts_with ("SEQUENCE") || name.starts_with ("CATEGORY")))
    {
      first = name.substr (8);
      name.remove_suffix (1);
      if (name == "CATEGORY" && _consume (s, '('))
        {
          second = _take (s, s.find (')'));
          if (!_consume (s, ')'))
            return false;
        }
    }
  else if (_consume (s, '['))
    {
      auto params = _take (s, s.find (']'));
      if (!_consume (s, ']'))
        return false;
      first = _take (params, params.find (','));
      if (_consume (params, ','))
        second = params;
    }
  const bool info = v.jobcode.empty () ? context != variable_context::filename
                                       : v.jobcode == "infos";
  const bool icons = name == "LABELS.ICONS" || name == "LABELS_ICONS"
                     || name == "LABELS.COLORICONS"
                     || name == "LABELS_COLORICONS";
  if (icons)
    e.value = info ? _labels (v, true) : "";
  else
    {
      e.value = _value (v, name, first, second, info, context, lists);
      if ((context == variable_context::markup || s.starts_with (':')
           || s.starts_with ('^') || s.starts_with (','))
          && !g_utf8_validate (e.value.c_str (), -1, nullptr))
        {
          g_autofree char *valid = g_utf8_make_valid (e.value.c_str (), -1);
          e.value = valid;
        }
      if (context == variable_context::markup)
        {
          g_autofree char *escaped
              = g_markup_escape_text (e.value.c_str (), -1);
          e.value = escaped;
        }
    }
  if (!s.starts_with (')'))
    {
      if (s.empty ())
        return false;
      e.operation = _take (s, 1).front ();
      switch (e.operation)
        {
        case ':':
          e.value = _slice (e.value, s);
          break;
        case '^':
        case ',':
          e.value
              = _case (e.value, e.operation == '^', _consume (s, e.operation));
          break;
        case '-':
        case '+':
        case '#':
        case '%':
          break;
        case '/':
          if (s.starts_with ('/') || s.starts_with ('#')
              || s.starts_with ('%'))
            e.mode = _take (s, 1).front ();
          break;
        default:
          return false;
        }
      if (view (":^,").contains (e.operation) && !s.starts_with (')'))
        return false;
    }
  e.prefix = _take (input, input.size () - s.size ());
  return true;
}

// a frame holds one pending operator, so even malformed, deeply nested input
// needs no recursion or retry of a partially expanded expression
std::string
_expand (view input, const output_variables &v, variable_context context,
         axes *lists)
{
  std::vector<expression> stack (1);
  while (!input.empty ())
    {
      if (input.starts_with ("$("))
        {
          expression next;
          if (_start (next, input, v, context, lists))
            {
              stack.push_back (std::move (next));
              continue;
            }
        }
      auto &top = stack.back ();
      if (stack.size () > 1 && _consume (input, ')'))
        {
          auto result = top.finish ();
          stack.pop_back ();
          stack.back ().argument += result;
        }
      else if (top.operation == '/' && !top.pattern && _consume (input, '/'))
        top.pattern = std::exchange (top.argument, {});
      else
        {
          if (input.size () > 1)
            _consume (input, '\\');
          top.argument += _take (input, 1);
        }
    }
  std::string result;
  for (const auto &part : stack)
    {
      result += part.prefix;
      if (part.pattern)
        result += *part.pattern + "/";
      result += part.argument;
    }
  return result;
}
}

std::string
expand_variables (std::string_view pattern, const output_variables &variables,
                  variable_context context)
{
  return _expand (pattern, variables, context, nullptr);
}

std::vector<std::string>
expand_paths (std::string_view pattern, const output_variables &variables)
{
  axes lists;
  auto expand = [&]
    {
      return _expand (pattern, variables, variable_context::filename, &lists);
    };
  auto first = expand ();
  std::size_t count = 1;
  for (const auto &list : lists | std::views::values)
    {
      const auto size = std::max<std::size_t> (1, list.paths.size ());
      if (size > 1024 / count)
        throw std::length_error (_ ("too many output paths"));
      count *= size;
    }
  std::vector<std::string> paths{ std::move (first) };
  for (std::size_t i = 1; i < count; ++i)
    {
      for (auto &list : lists | std::views::values | std::views::reverse)
        {
          if (++list.index < list.paths.size ())
            break;
          list.index = 0;
        }
      auto next = expand ();
      if (!std::ranges::contains (paths, next))
        paths.push_back (std::move (next));
    }
  return paths;
}
}
