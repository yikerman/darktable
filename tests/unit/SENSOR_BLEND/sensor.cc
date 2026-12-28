/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "catalog/edit_presets.h"
#include "codecs/input.h"
#include "codecs/render_assets.h"
#include "ir/edit_codec.h"
#include "ops/demosaic/settings.h"
#include "ops/exposure/settings.h"
#include "ops/highlights/settings.h"
#include "ops/hotpixels/settings.h"
#include "ops/rasterfile/settings.h"
#include "ops/rawdenoise/settings.h"
#include "runtime/cache.h"
#include "runtime/tiles.h"
#include "tests/unit/OP_demosaic/fixtures.h"
#include "tests/unit/support/render.h"

#include <cmath>
#include <cstdio>
#include <source_location>

using namespace dt;
using namespace dt::ops;

namespace
{
constexpr instance_id op{ 2 }, file{ 11 }, gain{ 4 };
constexpr mask_id form{ 5 }, plane{ 6 };
constexpr pixel_rect frame{ 5, 3, 181, 151 };
constexpr pixel_rect area{ 0, 0, 151, 181 };

void
_check (bool ok, std::source_location at = std::source_location::current ())
{
  if (!ok)
    throw std::runtime_error ("failed at line " + std::to_string (at.line ()));
}

void
_compare (const image_buffer &a, const image_buffer &b,
          float tolerance = 2e-6f)
{
  _check (a.bounds () == b.bounds () && a.grid () == b.grid ()
          && a.format () == b.format ());
  const auto r = a.bounds ();
  for (int y = r.y; y < r.y + r.height; ++y)
    for (int x = r.x; x < r.x + r.width; ++x)
      for (int c = 0; c < a.channels (); ++c)
        _check (std::abs (a (x, y, c) - b (x, y, c)) <= tolerance);
}

decoded_image
_sensor (source_id source, bool fuji)
{
  input_facts facts{ .decoder
                     = fuji ? image_decoder::xtrans : image_decoder::bayer,
                     .full = frame,
                     .active = frame,
                     .exif_orientation = 6,
                     .cfa = { { 0, 1, 1, 2 } },
                     .white = 1 };
  if (fuji)
    facts.xtrans = cases::fuji;
  auto raw = image_buffer::allocate (
      frame, { color_model::none, channel_role::sensor });
  for (int y = 3; y < 154; ++y)
    for (int x = 5; x < 186; ++x)
      raw (x, y) = x > 120 ? 1.2f : .01f + ((x * 7 + y * 13) % 11) * .001f;
  raw (95, 78) = 1;
  return { source, facts, raw };
}

edit
_stack (const decoded_image &original, settings params)
{
  edit image{};
  image.source = original.source;
  image.input = original.facts.traits ();
  image.stack = { { { 1 }, rawprepare_settings{ cases::unbalanced } },
                  { op, std::move (params) },
                  { { 3 }, demosaic_settings{ reconstruction::photosites } } };
  return image;
}

struct photo
{
  const decoded_image &original;
  revision_resources assets{};
  backend device;

  photo (const decoded_image &original, const pinned_source &source,
         backend device)
      : original (original), device (device)
  {
    assets.originals.emplace (source.id (), source);
  }

  request_ptr
  request (const edit &image, render_options options) const
  {
    return capture_request (checked (validate_order (image)), assets, options);
  }

  evaluated_image
  render (const edit &image, render_options options = { area }) const
  {
    tile_stats stats;
    auto result = evaluate_tiled (request (image, options), original,
                                  memory_budget (SIZE_MAX),
                                  { 53, 43, false, &stats, device });
    _check (!stats.retry_code
            && (device == backend::cpu || stats.device_tiles > 0));
    return result;
  }
};

void
_pair (const photo &p, pixel_rect window)
{
  const render_options options{ window };
  for (const settings &params : std::array<settings, 3>{
           highlights_settings{ .clip = .05f },
           hotpixels_settings{
               .strength = 1, .threshold = 0, .permissive = true },
           rawdenoise_settings{ .threshold = .03f } })
    {
      auto image = _stack (p.original, params);
      auto &item = image.stack[1];
      item.enabled = false;
      const auto before = p.render (image, options).pixels;
      item.enabled = true;
      const auto after = p.render (image, options).pixels;
      item.opacity = 0;
      _compare (before, p.render (image, options).pixels);
      item.opacity = .5f;
      const auto half = p.render (image, options).pixels;
      float effect = 0, error = 0;
      for (int y = window.y; y < window.y + window.height; ++y)
        for (int x = window.x; x < window.x + window.width; ++x)
          for (int c = 0; c < 3; ++c)
            {
              effect = std::max (
                  effect, std::abs (before (x, y, c) - after (x, y, c)));
              error = std::max (
                  error,
                  std::abs (half (x, y, c)
                            - .5f * (before (x, y, c) + after (x, y, c))));
            }
      std::printf ("%s %s %s maximum change %.7g midpoint error %.7g\n",
                   p.original.facts.make.c_str (),
                   p.original.facts.model.c_str (), params.name.c_str (),
                   effect, error);
      _check (error < 4e-6f);
      _check (effect > 1e-4f);
    }
}

void
_shapes (const photo &p)
{
  auto image = _stack (p.original, hotpixels_settings{ .markfixed = true });
  auto &item = image.stack[1];
  item.opacity = .5f;
  item.coverage = form;
  image.masks[form] = { op, ellipse{ { .5f, .5f }, .12f, .12f } };
  const auto saved
      = decode_edit (encode_edit (checked (validate_order (image))));
  _check (*saved == image);
  const auto preset = capture_preset (saved, op, { "threshold" }, true);
  const auto styled
      = decode_fragment (encode_fragment (checked (detach (saved))));
  auto bare = checked (remove_instance (image, op));
  auto copy = checked (append_fragment (*bare, styled));
  const render_options visible{
    .region = area, .plane = form, .detail = true, .readings = { op }
  };
  const auto result = p.render (image, visible);
  _check (result.readings.at (op).as<std::uint32_t> () == 1);
  _check (result.plane && (*result.plane) (75, 90) == 1
          && (*result.plane) (0, 0) == 0);
  const auto detail = p.render (image, { .region = area, .detail = true });
  _check (result.detail && detail.detail);
  _compare (*result.detail, *detail.detail);
  const auto map = edit_projection (image, op, photo_frame (p.original));
  _check (pixel_rect (map.bounds) == frame);
  const auto corner = map.forward (point_in<space::input>{ 5, 3 });
  _check (corner.x == 150 && corner.y == 0);
  _compare (result.pixels, detail.pixels);
  _compare (detail.pixels, p.render (*copy).pixels);
  auto fresh = _stack (p.original, hotpixels_settings{ .markfixed = true });
  auto applied = checked (
      apply_preset (fresh, op, decode_settings (encode_settings (preset))));
  _compare (detail.pixels, p.render (*applied).pixels);
  auto output = visible;
  output.purpose = render_purpose::export_file;
  const auto exported = p.render (image, output);
  _check (exported.readings.empty ());
  float center = 0;
  for (int c = 0; c < 3; ++c)
    center = std::max (center, exported.pixels (75, 90, c));
  // the isolated unit spike is replaced by a neighbor in [.01, .02]
  _check (center > .504f && center < .511f);
  item.params = hotpixels_settings{};
  _compare (exported.pixels, p.render (image).pixels);
  item.mode = DEVELOP_BLEND_RGB_R;
  _check (!validate_order (image));
  item.mode = DEVELOP_BLEND_NORMAL2;
  for (const auto &bad :
       { mask{ op, threshold{ guide::input, channel::red, .25f } },
         mask{ op, parametric{} },
         mask{ op, 1.f, 1, false, true, { .details = .4f } },
         mask{ op, 1.f, 1, false, true, { .feather = 2 } },
         mask{ op, operation_raster{} } })
    {
      image.masks[form] = bad;
      _check (validate_order (image).error ().what
              == edit_problem::mask_stage);
    }
  image.masks[form] = {
    op,
    mask_group{
        { form, DT_MASKS_COMBINE_MAXIMUM, true, 1, false, { .feather = 1 } } }
  };
  _check (validate_order (image).error ().what == edit_problem::mask_stage);
  _check (!move_instance (*saved, op));
  item.params = defaults ("cacorrect");
  item.coverage.reset ();
  image.masks.clear ();
  _check (validate_order (image).error ().what == edit_problem::blending);
}

void
_highlights (const photo &p, edit image)
{
  image.masks[form] = { op, operation_raster{} };
  const auto unused = p.request (image, { area });
  const auto wanted = p.request (image, { .region = area, .plane = form });
  const auto demanded = [&] (const request_ptr &request)
    {
      const auto plan = cases::plan (request, p.original);
      return std::ranges::count_if (plan.stages.back ().steps,
                                    [] (const prepared_step &step)
                                      { return step.frame.raster; });
    };
  _check (!demanded (unused) && demanded (wanted) == 1);
  const auto plain = evaluate_photo (unused, p.original);
  const auto with = evaluate_photo (wanted, p.original);
  _compare (plain.pixels, with.pixels);
  _check (!plain.plane && with.plane);
  const auto tiles = p.render (image, wanted->options);
  _compare (*with.plane, *tiles.plane);
  // a solid patch clipped to one has excess (1 - .95) / .95 over
  // the reconstructed picture, independent of the blend below it
  _check (std::abs ((*tiles.plane) (80, 137) - 1.f / 19) < 2e-6f);
  image.stack.push_back ({ gain, exposure_settings{ 1 }, true, form });
  const auto consumed = p.render (image);
  for (int c = 0; c < 3; ++c)
    _check (std::abs (consumed.pixels (80, 137, c)
                      - plain.pixels (80, 137, c) * 20 / 19)
            < 2e-6f);
  _check (!remove_instance (image, op));
  const auto style = checked (detach (checked (validate_order (image))));
  _check (style->stack.front ().params.is<highlights_settings> ());
  image.stack.back ().blend_enabled = false;
  _check (!demanded (p.request (image, { area })));
  image.stack.back ().enabled = false;
  _compare (p.render (image).pixels, plain.pixels);
}

rasterfile_import
_import (float green, int width)
{
  const auto header
      = std::string ("PF\n") + std::to_string (width) + " 2\n-1.0\n";
  std::vector<std::uint8_t> bytes (header.begin (), header.end ());
  for (int i = 0; i < width * 2; ++i)
    for (const auto v : { .25f, green, .5f })
      bytes.append_range (std::bit_cast<std::array<std::uint8_t, 4>> (v));
  return import_rasterfile (pinned_asset (bytes),
                            rasterfile_settings::channels::red,
                            "channels.pfm");
}

void
_file (photo &p)
{
  const auto a = _import (.75f, 5), b = _import (.625f, 3);
  for (const auto *imported : { &a, &b })
    p.assets.assets.emplace (imported->data.id (), imported->data);
  auto image = _stack (p.original, highlights_settings{});
  image.stack.insert (image.stack.begin () + 1, instance{ file, a.settings });
  image.masks[plane] = { file, operation_raster{} };
  image.stack[2].coverage = plane;
  image.stack.push_back ({ gain, exposure_settings{ 1 }, true, plane });
  const render_options options{ .region = area, .plane = plane };
  const auto original = checked (validate_order (image));
  const auto key = [&] (const edit &root)
    { return make_cache_key (*p.request (root, options), p.original); };
  const auto check = [&] (const edit &root, float amount)
    {
      const auto rendered = p.render (root, options);
      _check (std::abs ((*rendered.plane) (80, 137) - amount) < 1e-6f);
      const float expected = (1.2f - .2f * amount) * (1 + amount);
      float largest = 0;
      for (int c = 0; c < 3; ++c)
        largest = std::max (largest, rendered.pixels (80, 137, c));
      _check (std::abs (largest - expected) < 3e-6f);
    };
  check (image, .25f);
  auto next = a.settings;
  next.mode = rasterfile_settings::channels::green;
  const auto changed
      = checked (apply_preset (image, file, { next, { "mode" } }));
  _check (key (image) != key (*changed));
  check (*changed, .75f);
  next = b.settings;
  next.mode = rasterfile_settings::channels::green;
  image.stack[1].params = next;
  const auto replaced
      = decode_edit (encode_edit (checked (validate_order (image))));
  _check (key (*changed) != key (*replaced));
  check (*replaced, .625f);
  check (*original, .25f);
  auto scaled = options;
  scaled.grid = { .5, .25, .125 };
  scaled.region = photo_bounds (image, p.original, scaled);
  const auto half = p.render (image, scaled);
  _check (half.plane->grid () == scaled.grid);
  _check (std::abs ((*half.plane) (32, 49) - .625f) < 2e-6f);
  const auto duplicate
      = checked (duplicate_instances (image, file, file, { 20 }, { 21 }));
  _check (duplicate->masks.at (plane).producer == file
          && duplicate->masks.at ({ 21 }).producer == instance_id{ 20 });
  check (*duplicate, .625f);
  auto clean = checked (remove_instance (*duplicate, { 20 }));
  check (*clean, .625f);
  image.stack[1].enabled = false;
  check (image, 0);
  image.stack[1].enabled = true;
  image.stack[1].params = rasterfile_settings{};
  check (image, 0);
  const auto detached = checked (detach (original));
  const auto style = decode_fragment (encode_fragment (detached));
  auto bare = _stack (p.original, highlights_settings{});
  auto applied = checked (append_fragment (bare, style));
  _compare (p.render (*applied).pixels, p.render (*original).pixels);
}
}

int
main (int argc, char **argv)
{
  if (argc == 3)
    {
      for (const auto *name : { "hlrecovery.arw", "xtransIV.raf" })
        {
          const auto file = present (
              pinned_source::read (std::filesystem::path (argv[2]) / name));
          const auto original = decode_source (file);
          _pair ({ original, file, backend::cpu },
                 { 1703, original.facts.xtrans ? 1107 : 1307, 251, 185 });
        }
      return 0;
    }
  const auto device = argc == 1 ? backend::cpu
                      : std::string_view (argv[1]) == "vulkan"
                          ? backend::vulkan
                          : backend::opencl;
  const pinned_source source (std::array<std::uint8_t, 1>{ 7 });
  for (bool fuji : { false, true })
    {
      const auto original = _sensor (source.id (), fuji);
      photo p{ original, source, device };
      _pair (p, area);
      _shapes (p);
      auto image = _stack (original, highlights_settings{});
      image.stack[1].opacity = 0;
      _highlights (p, image);
      _file (p);
    }
  auto rgb = image_buffer::allocate (
      area, { color_model::rgb, channel_role::alpha });
  for (int y = 0; y < area.height; ++y)
    for (int x = 0; x < area.width; ++x)
      for (int c = 0; c < 4; ++c)
        rgb (x, y, c) = c == 1 ? 1.25f : .5f;
  const auto original = cases::rgb_original (source.id (), rgb);
  edit image{};
  image.source = source.id ();
  image.stack.push_back ({ op, highlights_settings{} });
  _highlights ({ original, source, device }, image);
}
