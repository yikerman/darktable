/*
    This file is part of darktable,
    Copyright (C) 2020-2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ops/channelmixerrgb/presets.h"

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <json-glib/json-glib.h>

namespace dt::ops::calibration
{
triple
camera_preset::at (int tuning) const
{
  const auto hi = neutral.lower_bound (tuning);
  if (hi == neutral.end ())
    return neutral.rbegin ()->second;
  if (hi == neutral.begin () || hi->first == tuning)
    return hi->second;
  const auto lo = std::prev (hi);
  const float t = float (tuning - lo->first) / (hi->first - lo->first);
  triple value{};
  for (int i = 0; i < 3; ++i)
    value[i] = std::lerp (lo->second[i], hi->second[i], t);
  return value;
}

std::vector<camera_preset>
camera_presets (const std::string &make, const std::string &model)
{
  const auto prefix = std::filesystem::read_symlink ("/proc/self/exe")
                          .parent_path ()
                          .parent_path ();
  const auto path = prefix / "share/darktable/wb_presets.json";
  g_autoptr (JsonParser) parser = json_parser_new ();
  if (!json_parser_load_from_file (parser, path.c_str (), nullptr))
    throw std::runtime_error ("cannot load white balance presets");
  g_autoptr (JsonReader) reader
      = json_reader_new (json_parser_get_root (parser));
  const auto matches = [&] (const char *key, const std::string &name)
    {
      json_reader_read_member (reader, key);
      const auto *value = json_reader_get_string_value (reader);
      const bool ok
          = value
            && (g_ascii_strcasecmp (value, name.c_str ()) == 0
                || (name == model
                    && g_ascii_strcasecmp ((make + " " + value).c_str (),
                                           name.c_str ())
                           == 0));
      json_reader_end_member (reader);
      return ok;
    };
  const auto find
      = [&] (const char *array, const char *key, const std::string &name)
    {
      json_reader_read_member (reader, array);
      const int size = json_reader_count_elements (reader);
      for (int i = 0; i < size; ++i)
        {
          json_reader_read_element (reader, i);
          if (matches (key, name))
            return true;
          json_reader_end_element (reader);
        }
      return false;
    };
  if (!find ("wb_presets", "maker", make) || !find ("models", "model", model))
    return {};
  json_reader_read_member (reader, "presets");
  std::vector<camera_preset> result;
  const int count = json_reader_count_elements (reader);
  for (int i = 0; i < count; ++i)
    {
      json_reader_read_element (reader, i);
      json_reader_read_member (reader, "name");
      const auto *name = json_reader_get_string_value (reader);
      if (!name)
        throw std::invalid_argument ("missing white balance preset name");
      json_reader_end_member (reader);
      int tune = 0;
      if (json_reader_read_member (reader, "tuning"))
        tune = int (json_reader_get_int_value (reader));
      json_reader_end_member (reader);
      json_reader_read_member (reader, "channels");
      triple neutral{};
      for (int k = 0; k < 3; ++k)
        {
          json_reader_read_element (reader, k);
          const double gain = json_reader_get_double_value (reader);
          if (!(gain > 0 && std::isfinite (gain)))
            throw std::invalid_argument ("invalid white balance coefficient");
          // wb_presets.c:313-323 interpolates reciprocal coefficients
          neutral[k] = float (1 / gain);
          json_reader_end_element (reader);
        }
      json_reader_end_member (reader);
      json_reader_end_element (reader);
      if (result.empty () || result.back ().name != name)
        result.push_back ({ name, {} });
      result.back ().neutral.emplace (tune, neutral);
    }
  return result;
}
}
