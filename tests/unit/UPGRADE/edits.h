/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "ir/edit.h"
#include "ops/blurs/settings.h"
#include "ops/channelmixerrgb/settings.h"
#include "ops/demosaic/settings.h"
#include "ops/exposure/settings.h"
#include "ops/overlay/settings.h"
#include "ops/rawprepare/settings.h"
#include "ops/sigmoid/settings.h"

// the values authored in the stored fixtures. they describe files that already
// exist, so they never follow a change of the application's defaults
namespace dt::cases
{
inline edit
authored_photo ()
{
  const auto id = [] (std::int64_t n) { return instance_id{ n }; };
  edit image{};
  image.source.bytes.fill (0x31);
  image.color = { DT_COLORSPACE_ADOBERGB, {}, color_gamut::rec709 };
  image.working = DT_COLORSPACE_LIN_REC2020;
  image.output = { DT_COLORSPACE_FILE, "paper.icc",
                   DT_INTENT_RELATIVE_COLORIMETRIC, 1, 203 };
  image.output_profile = asset_id{ { 0x41, 7 } };
  image.stack = {
    { .id = id (1),
      .params = exposure_settings{ 1.25f, -.125f, false, 30, -2, true, false },
      .coverage = mask_id{ 1 },
      .opacity = .75f,
      .mode = DEVELOP_BLEND_ADD,
      .name = "sky",
      .blend_ev = 1.5f,
      .name_edited = true },
    { id (2),
      operation_values{ "colorize",
                        { { "hue", .125f },
                          { "saturation", .5f },
                          { "lightness", 60.f },
                          { "source_mix", 20.f } } },
      false, mask_id{ 2 }, .5f, DEVELOP_BLEND_LIGHTNESS },
    { id (3), exposure_settings{ -.5f } },
    { id (4), channelmixerrgb_settings{ scene_illuminant::custom } },
    { id (5),
      channelmixerrgb_settings{ scene_illuminant::custom, .375f, .25f },
      true,
      {},
      1,
      DEVELOP_BLEND_GEOMETRIC_MEAN },
    { id (6), operation_values{ "crop",
                                { { "left", .25f },
                                  { "top", .125f },
                                  { "right", .75f },
                                  { "bottom", .625f },
                                  { "aspect", 0 },
                                  { "aspect_width", 1 },
                                  { "aspect_height", 1 } } } },
    { id (7), overlay_settings{ { {}, id (5) } } },
    { id (8), overlay_settings{ { revision_id{ 27 }, id (200) } }, false },
    { id (9), blurs_settings{ 12 } },
    { id (0x102030405060708), sigmoid_settings{ 2.5f, -.25f, 4, .001f } }
  };
  image.masks = {
    { mask_id{ 1 },
      { id (1),
        mask_group{
            { mask_id{ 3 }, DT_MASKS_COMBINE_REPLACE },
            { mask_id{ 4 }, DT_MASKS_COMBINE_DIFFERENCE, false, .5f, true },
            { mask_id{ 5 }, DT_MASKS_COMBINE_PRODUCT } },
        .875f,
        true,
        true,
        {},
        "group" } },
    { mask_id{ 2 },
      { id (2), gradient{ { .5f, .25f }, 30, .125f, -1.5f, true }, 1, false,
        false } },
    { mask_id{ 3 },
      { id (1),
        ellipse{ { .25f, .75f }, .5f, .125f, 45, .0625f, true },
        1,
        false,
        true,
        { guide::candidate, 8, 2, .25f, -.25f, .5f, false },
        "face" } },
    { mask_id{ 4 },
      { id (1),
        stroke{
            { { { .125f, .25f }, .5f, .25f, .5f, mask_point{ 0, .25f }, {} },
              { { .25f, .5f }, .25f },
              { { .5f, .125f }, .125f } },
            true } } },
    { mask_id{ 5 },
      { id (1), parametric{ guide::candidate,
                            mask_channel::lab_hue,
                            { .125f, .25f, .5f, .75f } } } },
    { mask_id{ 6 },
      { id (1), threshold{ guide::input, channel::green, -.25f } } },
    { mask_id{ 7 }, { id (1), asset_id{ { 0x51, 9 } } } },
    { mask_id{ 8 }, { id (1), .375f } }
  };
  return image;
}

inline edit
authored_sensor ()
{
  edit image{};
  image.source.bytes.fill (0x32);
  image.output.bpc = 0;
  image.input.kind = input_kind::bayer;
  image.color = { DT_COLORSPACE_FILE, asset_id{ { 0x42, 3 } } };
  image.working = DT_COLORSPACE_PROPHOTO_RGB;
  image.stack
      = { { instance_id{ 1 }, rawprepare_settings{ { { 2, 1, 1.5f, 1 } } } },
          { instance_id{ 3 },
            demosaic_settings{ reconstruction::amaze_dual, green_match::full,
                               .25f, .5f, 3, 2, 800, true, .75f, .625f, 1.25f,
                               .125f, 12, false } },
          { instance_id{ 4 },
            exposure_settings{ .5f, .125f, true, 30, -2, true, false } },
          { instance_id{ 5 },
            channelmixerrgb_settings{ scene_illuminant::as_shot } } };
  return image;
}

inline edit
authored_operations ()
{
  using fields = decltype (operation_values::fields);
  struct saved
  {
    std::int64_t id;
    const char *name;
    fields values;
  };
  const saved entries[]{
    { 1,
      "bilateral",
      { { "radius", 9.5f },
        { "red", .25f },
        { "green", .125f },
        { "blue", .0625f } } },
    { 2,
      "bloom",
      { { "size", 35.f }, { "threshold", 70.f }, { "strength", 45.f } } },
    { 3,
      "colorchecker",
      { { "patches",
          std::vector<float>{ 50, 1, 2, 60, 3, 4, 20, -5, 6, 25, -7, 8 } } } },
    { 4,
      "colorize",
      { { "hue", .25f },
        { "saturation", .75f },
        { "lightness", 40.f },
        { "source_mix", 30.f } } },
    { 5, "highpass", { { "sharpness", 20.f }, { "contrast", 80.f } } },
    { 6,
      "lowpass",
      { { "radius", 75.5f },
        { "algorithm", 1 },
        { "contrast", -1.f },
        { "brightness", .5f },
        { "saturation", -.25f },
        { "unbound", false },
        { "order", 2 } } },
    { 7,
      "monochrome",
      { { "highlights", .5f },
        { "a", 32.f },
        { "b", -64.f },
        { "size", 2.5f } } },
    { 8,
      "splittoning",
      { { "shadow_hue", .125f },
        { "shadow_saturation", .25f },
        { "highlight_hue", .375f },
        { "highlight_saturation", .625f },
        { "balance", 40.f },
        { "compress", 10.f } } },
    { 9, "velvia", { { "strength", 65.f }, { "bias", .5f } } }
  };
  edit image{};
  image.working = DT_COLORSPACE_LIN_REC709;
  image.output.bpc = 0;
  image.source.bytes.fill (0x33);
  for (const auto &[n, name, authored] : entries)
    image.stack.push_back (
        { instance_id{ n }, operation_values{ name, authored }, n % 2 == 0 });
  return image;
}
}
