/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ir/edit_codec.h"
#include "ops/crop/settings.h"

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
    { first, exposure{ 1, -.125f, false, 30, -2, true, false }, true, shared },
    { second, exposure{ -1, .125f, true, 45, -6 }, false, shared, .4f,
      DEVELOP_BLEND_ADD, "manual" },
    { instance_id{ 8 }, calibration{} },
    { instance_id{ 9 }, calibration{ std::array{ .9f, 1.f, .8f } } },
    { instance_id{ 10 }, color_contrast{ 1.4f, -2, .7f, 3, false } },
    { instance_id{ 11 }, crop_settings{ .25f, .125f, .75f, .625f }.values () },
    { instance_id{ 12 }, overlay{ {}, first } },
    { instance_id{ 13 }, overlay{ revision_id{ 27 }, instance_id{ 200 } } }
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
  if (std::get<calibration> (decoded.stack[2].params).illuminant
      || decoded.stack[1].enabled
      || decoded.stack[1].coverage != decoded.stack[0].coverage)
    return 2;

  edit raw{};
  raw.input = input_kind::bayer;
  raw.stack = { { instance_id{ 1 }, raw_prepare{} },
                { instance_id{ 2 }, white_balance{ { 2, 1, 1.5f, 1 } } },
                { instance_id{ 3 }, demosaic{} } };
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
  const auto exposure_tag = find ("exposure");
  if (bytes.at (exposure_tag - 8) != 8 || bytes.at (exposure_tag - 1) != 1)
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
}
