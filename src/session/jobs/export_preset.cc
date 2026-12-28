/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "session/automation/value.h"
#include "session/jobs/export_batch.h"

#include <algorithm>
#include <glib/gi18n.h>
#include <stdexcept>

namespace dt
{
namespace
{
using namespace automation;
[[noreturn]] void
_bad (std::string_view name)
{
  throw std::invalid_argument (_ ("invalid export setting")
                               + (": " + std::string (name)));
}

template <typename T>
T
_read (const value &v, std::string_view key)
{
  if (const auto *x = v.as<T> ())
    return *x;
  _bad (key);
}

// the same field list describes complete presets and sparse CLI overrides
void
_fields (export_settings &s, record &fields, bool reading)
{
  const auto field = [&]<typename T> (const char *key, T &x)
    {
      if (!reading)
        {
          fields.emplace (key, x);
          return;
        }
      if (auto item = fields.extract (key))
        {
          const auto &v = item.mapped ();
          if constexpr (std::is_same_v<T, int>)
            {
              const auto n = _read<std::int64_t> (v, key);
              if (!std::in_range<int> (n))
                _bad (key);
              x = int (n);
            }
          else if constexpr (std::is_same_v<T, double>)
            x = v.as<std::int64_t> () ? double (*v.as<std::int64_t> ())
                                      : _read<double> (v, key);
          else
            x = _read<T> (v, key);
        }
    };
  const auto choice = [&] (const char *key, auto &x, const auto &names)
    {
      auto name = std::string (names[std::size_t (x)]);
      field (key, name);
      const auto found = std::ranges::find (names, name);
      if (found == std::end (names))
        _bad (key);
      x = std::remove_reference_t<decltype (x)> (found - std::begin (names));
    };
  auto format = s.output.format;
  choice ("format", format, format_names);
  if (reading)
    s = default_export (format);
  auto &o = s.output;
  auto &d = s.delivery;
  std::string folder = o.path.string ();
  field ("folder", folder);
  if (reading)
    {
      o.path = folder;
      if (!folder.empty ())
        s.pattern = "$(FILE_NAME)";
    }
  field ("pattern", s.pattern);
  choice ("conflict", s.conflict,
          std::array{ "unique", "replace", "newer", "skip" });
  field ("clipboard", s.clipboard);
  choice ("destination", s.destination,
          std::array{ "disk", "web", "latex", "email", "piwigo" });
  choice ("unit", s.size.unit, std::array{ "pixels", "cm", "inch", "scale" });
  field ("width", s.size.width);
  field ("height", s.size.height);
  field ("dpi", s.size.dpi);
  field ("scale", s.size.factor);
  field ("upscale", d.upscale);
  field ("high_quality", d.high_quality);
  choice ("depth", d.depth, depth_names);
  choice ("dithering", d.dithering, std::array{ "none", "automatic" });
  field ("mask", d.mask);
  field ("all_masks", d.all_masks);
  if (o.mask_name || fields.contains ("mask_name"))
    {
      std::string name = o.mask_name.value_or ("");
      field ("mask_name", name);
      o.mask_name = name;
    }
  if (d.plane || fields.contains ("mask_id"))
    {
      auto id = d.plane.value_or (mask_id{}).value;
      field ("mask_id", id);
      if (id <= 0 || !d.mask.empty ())
        _bad ("mask_id");
      d.plane = mask_id{ id };
    }
  for (const auto &[key, param] :
       { std::pair{ "quality", &o.quality },
         std::pair{ "compression", &o.compression } })
    if (*param || fields.contains (key))
      {
        int n = param->value_or (0);
        field (key, n);
        *param = n;
      }
  choice ("sampling", o.sampling,
          std::array{ "automatic", "444", "440", "422", "420" });
  choice ("webp", o.webp,
          std::array{ "automatic", "picture", "photo", "graphic" });
  choice ("cinema", o.cinema, std::array{ "none", "2k24", "2k48", "4k24" });
  field ("decoding_speed", o.decoding_speed);
  field ("keep_profile", o.keep_profile);
  field ("monochrome", o.monochrome);
  if (format == export_format::pdf)
    {
      auto page = o.pdf.value_or (pdf_page{});
      field ("page_width", page.width_points);
      field ("page_height", page.height_points);
      field ("margin", page.margin_points);
      field ("page_dpi", page.dpi);
      field ("rotate", page.rotate_to_fit);
      choice ("mode", page.mode, std::array{ "image", "draft", "debug" });
      o.pdf = page;
    }
  auto &t = s.target;
  static constexpr std::array profiles{
    DT_COLORSPACE_NONE,        DT_COLORSPACE_FILE,
    DT_COLORSPACE_SRGB,        DT_COLORSPACE_ADOBERGB,
    DT_COLORSPACE_REC709,      DT_COLORSPACE_LIN_REC709,
    DT_COLORSPACE_LIN_REC2020, DT_COLORSPACE_PROPHOTO_RGB,
    DT_COLORSPACE_PQ_REC2020,  DT_COLORSPACE_HLG_REC2020,
    DT_COLORSPACE_PQ_P3,       DT_COLORSPACE_HLG_P3,
    DT_COLORSPACE_DISPLAY_P3,  DT_COLORSPACE_SRGB_TRC_REC2020,
    DT_COLORSPACE_XYZ,         DT_COLORSPACE_BRG
  };
  auto pos = std::ranges::find (profiles, t.type) - profiles.begin ();
  if (std::size_t (pos) == profiles.size ())
    _bad ("profile");
  choice ("profile", pos,
          std::array{ "image", "file", "srgb", "adobergb", "rec709",
                      "linear_rec709", "linear_rec2020", "prophoto",
                      "pq_rec2020", "hlg_rec2020", "pq_p3", "hlg_p3",
                      "display_p3", "srgb_rec2020", "xyz", "brg" });
  t.type = profiles[pos];
  choice ("intent", t.intent,
          std::array{ "perceptual", "relative", "saturation", "absolute" });
  bool bpc = t.bpc;
  field ("bpc", bpc);
  t.bpc = bpc;
  double peak = t.peak;
  field ("peak", peak);
  if (peak < 0 || peak > DT_HDR_PQ_PEAK_NITS)
    _bad ("peak");
  t.peak = peak;
  std::string file = t.filename;
  field ("icc", file);
  if (file.size () >= sizeof t.filename)
    _bad ("icc");
  g_strlcpy (t.filename, file.c_str (), sizeof t.filename);

  field ("style", s.style);
  choice ("style_mode", s.style_mode, std::array{ "append", "overwrite" });
  field ("exif", s.exif);
  field ("iptc", s.iptc);
  field ("rating", s.rating);
  field ("gps", s.gps);
  field ("tags", s.tags);
  field ("hierarchy", s.hierarchy);
  field ("synonyms", s.synonyms);
  field ("private", s.include_private);
  if (s.omit_hierarchy || fields.contains ("omit_hierarchy"))
    {
      auto omit = s.omit_hierarchy.value_or (false);
      field ("omit_hierarchy", omit);
      s.omit_hierarchy = omit;
    }
  list keys (s.metadata.begin (), s.metadata.end ());
  field ("metadata", keys);
  s.metadata.clear ();
  for (const auto &key : keys)
    s.metadata.emplace (_read<std::string> (key, "metadata"));
  list formulas;
  for (const auto &[key, expression] : s.formulas)
    formulas.emplace_back (list{ key, expression });
  field ("formulas", formulas);
  s.formulas.clear ();
  for (const auto &item : formulas)
    {
      auto pair = _read<list> (item, "formulas");
      if (pair.size () != 2)
        _bad ("formulas");
      s.formulas.emplace (_read<std::string> (pair.front (), "formulas"),
                          _read<std::string> (pair.back (), "formulas"));
    }
}
}

std::string
encode_export (export_settings settings)
{
  record fields;
  _fields (settings, fields, false);
  return write_json (fields);
}
export_settings
decode_export (std::string_view json)
{
  auto fields = _read<record> (parse_json (json), "preset");
  export_settings settings = default_export ();
  _fields (settings, fields, true);
  if (!fields.empty ())
    _bad (fields.begin ()->first);
  const auto &o = settings.output;
  validate_masks (settings.delivery, o);
  const auto &formats = export_formats ();
  const auto &depths
      = std::ranges::find (formats, o.format, &export_format_info::format)
            ->depths;
  if (!depths.empty ()
      && std::ranges::find (depths, settings.delivery.depth) == depths.end ())
    _bad ("depth");
  const auto caps = supported_metadata (o.format);
  if ((settings.exif && !caps.exif) || (settings.iptc && !caps.iptc)
      || (!caps.xmp
          && (settings.rating || settings.gps || settings.tags
              || settings.hierarchy || !settings.metadata.empty ()
              || !settings.formulas.empty ())))
    _bad ("metadata");
  set_export_size (settings.delivery, settings.size);
  return settings;
}
}

namespace dt::labels
{
field_list
parse_fields (const std::string &text)
{
  g_autoptr (GVariant) data = g_variant_parse (
      G_VARIANT_TYPE ("a(ssbb)"), text.c_str (), nullptr, nullptr, nullptr);
  if (!data)
    throw std::invalid_argument (_ ("invalid metadata preferences"));
  field_list result;
  for (std::size_t i = 0; i < g_variant_n_children (data); ++i)
    {
      const char *key, *label;
      gboolean visible, hidden;
      g_variant_get_child (data, i, "(&s&sbb)", &key, &label, &visible,
                           &hidden);
      result.push_back ({ key, label, bool (visible), bool (hidden) });
    }
  return result;
}

void
filter_metadata (const field_list &fields, export_settings &output)
{
  for (const auto &field : fields)
    if (!field.visible || field.is_private)
      {
        output.hidden.insert (field.key);
        output.metadata.erase (field.key);
        output.output.metadata.erase (field.key);
      }
}

}
