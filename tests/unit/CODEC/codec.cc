/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ir/edit_codec.h"
#include "ops/blurs/settings.h"
#include "ops/channelmixerrgb/settings.h"
#include "ops/crop/settings.h"
#include "ops/demosaic/settings.h"
#include "ops/exposure/settings.h"
#include "ops/overlay/settings.h"
#include "ops/rawprepare/settings.h"
#include "ops/sigmoid/settings.h"
#include "ops/temperature/settings.h"

#include <algorithm>
#include <limits>
#include <stdexcept>
#include <string_view>

using namespace dt;

static bool
_rejects (auto check)
{
  try
    {
      check ();
    }
  catch (const std::invalid_argument &)
    {
      return true;
    }
  return false;
}

int
main ()
{
  const instance_id first{ 0x102030405060708 }, second{ 7 };
  const mask_id shared{ 9 }, node{ 10 }, raster{ 11 }, constant{ 12 };
  edit image{};
  image.source.bytes.back () = 17;
  image.working = DT_COLORSPACE_LIN_REC2020;
  image.output = { DT_COLORSPACE_FILE, "paper.icc",
                   DT_INTENT_RELATIVE_COLORIMETRIC, 1, 203 };
  image.output_profile = asset_id{ { 15 } };
  image.stack = {
    { first, exposure_settings{ 1, -.125f, false, 30, -2, true, false }, true,
      shared },
    { second, exposure_settings{ -1, .125f, false, 45, -6 }, false, shared,
      .4f, DEVELOP_BLEND_ADD, "manual" },
    { instance_id{ 8 }, sigmoid_settings{ 2, .5f } },
    { instance_id{ 9 },
      channelmixerrgb_settings{ scene_illuminant::custom, .35f, .375f } },
    { instance_id{ 10 }, blurs_settings{ 3 } },
    { instance_id{ 11 }, crop_settings{ .25f, .125f, .75f, .625f } },
    { instance_id{ 12 }, overlay_settings{ { {}, first } } },
    { instance_id{ 13 },
      overlay_settings{ { revision_id{ 27 }, instance_id{ 200 } } } }
  };
  image.masks
      = { { shared,
            { first,
              mask_group{ { node, DT_MASKS_COMBINE_REPLACE },
                          { raster, DT_MASKS_COMBINE_DIFFERENCE },
                          { constant, DT_MASKS_COMBINE_PRODUCT } },
              .8f, true } },
          { node,
            { first, threshold{ guide::candidate, channel::green, -.25f } } },
          { raster, { first, asset_id{ { 25 } } } },
          { constant, { first, .5f } } };

  const auto bytes = encode_edit (image);
  auto decoded = decode_edit (bytes);
  if (decoded != image || encode_edit (decoded) != bytes)
    return 1;
  if (decoded.stack[3].params.as<channelmixerrgb_settings> ().x != .35f
      || decoded.stack[1].enabled
      || decoded.stack[1].coverage != decoded.stack[0].coverage)
    return 2;

  edit raw{};
  raw.input = input_kind::bayer;
  raw.stack = { { instance_id{ 1 }, rawprepare_settings{} },
                { instance_id{ 2 }, temperature_settings{ 2, 1, 1.5f } },
                { instance_id{ 3 }, demosaic_settings{} },
                { instance_id{ 4 }, channelmixerrgb_settings{} },
                { instance_id{ 5 }, exposure_settings{ .deflicker = true } } };
  if (decode_edit (encode_edit (raw)) != raw
      || decode_edit (encode_edit (edit{})) != edit{})
    return 3;

  for (std::size_t n = 0; n < bytes.size (); ++n)
    if (!_rejects ([&]
                     { decoded = decode_edit (std::span (bytes).first (n)); }))
      return 4;
  auto bad = bytes;
  bad.push_back (0);
  if (!_rejects ([&] { decoded = decode_edit (bad); }))
    return 5;

  // independent wire checks. names include a terminator, sizes are
  // little-endian u32
  const auto find = [&] (std::string_view marker)
    {
      const auto match = std::ranges::search (bytes, marker);
      if (match.empty ())
        throw std::logic_error ("missing wire tag");
      return match.begin () - bytes.begin ();
    };
  // the ID of the first instance precedes the length of its operation's name
  const auto exposure_tag = find ("exposure");
  if (bytes.at (exposure_tag - 4) != 8 || bytes.at (exposure_tag - 12) != 8
      || bytes.at (exposure_tag - 5) != 1)
    return 6;
  bad = bytes;
  bad.at (exposure_tag) = '?';
  if (!_rejects ([&] { decoded = decode_edit (bad); }))
    return 7;
  bad = bytes;
  bad.at (find ("paper.icc") - 1) = 0xff;
  if (!_rejects ([&] { decoded = decode_edit (bad); }))
    return 8;
  bad = bytes;
  bad.at (find ("profile") + 8) = 0;
  if (!_rejects ([&] { decoded = decode_edit (bad); }))
    return 9;
  bad = bytes;
  bad.at (find ("group") + 6 + 4) = 99;
  if (!_rejects ([&] { decoded = decode_edit (bad); }))
    return 10;
  bad = bytes;
  bad.at (find ("group") + 6 + 4) = shared.value;
  if (!_rejects ([&] { decoded = decode_edit (bad); }))
    return 11;
  bad = bytes;
  bad.at (find ("group") + 6 + 3) = 0xff;
  if (!_rejects ([&] { decoded = decode_edit (bad); }))
    return 12;
  bad = bytes;
  bad.at (find ("output") + 7) = 17;
  if (!_rejects ([&] { decoded = decode_edit (bad); }))
    return 18;
  if (decoded != image)
    return 13;

  auto invalid = image;
  invalid.stack[1].id = first;
  if (!_rejects ([&] { encode_edit (invalid); }))
    return 14;
  invalid = image;
  invalid.stack[1].opacity = std::numeric_limits<float>::quiet_NaN ();
  if (!_rejects ([&] { encode_edit (invalid); }))
    return 15;
  invalid = image;
  invalid.output_profile.reset ();
  if (!_rejects ([&] { encode_edit (invalid); }))
    return 16;
  invalid = image;
  std::ranges::fill (invalid.output.filename, 'x');
  if (!_rejects ([&] { encode_edit (invalid); }))
    return 17;

  // a preset names some of the complete settings of its operation
  const partial_settings preset{ exposure_settings{ 2, -.5f },
                                 { "ev", "black" } };
  const auto stored = encode_settings (preset);
  const auto read = decode_settings (stored);
  if (read.values != preset.values || read.keys != preset.keys)
    return 19;
  for (std::size_t n = 0; n < stored.size (); ++n)
    if (!_rejects ([&] { decode_settings (std::span (stored).first (n)); }))
      return 20;
  for (const auto &keys :
       { std::vector<std::string>{}, { "ev", "ev" }, { "brightness" } })
    if (!_rejects ([&] { encode_settings ({ preset.values, keys }); }))
      return 21;
}
