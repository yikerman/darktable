/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "codecs/render_assets.h"
#include "ir/edit_codec.h"
#include "ops/crop/settings.h"
#include "ops/exposure/settings.h"
#include "ops/liquify/settings.h"
#include "tests/unit/OP_crop/labels.h"

using namespace dt;
using cases::check;
using ops::liquify_settings;

namespace
{
constexpr instance_id first{ 1 }, warp{ 2 }, last{ 3 };
constexpr mask_id spot{ 1 };
constexpr int width = 65, height = 49;

// a single linear stamp translates its center by half the handle vector
liquify_settings
_push (float dx, float dy, float radius)
{
  return { { { .point = { 32.f / width, 24.f / width },
               .radius = radius / width,
               .strength = { 2 * dx / width, 2 * dy / width } } } };
}

evaluated_image
_render (const cases::labels &photo, const edit &image,
         render_options options = {})
{
  const auto request = photo.request (image, options);
  const auto complete = evaluate_photo (request, photo.image);
  tile_stats stats;
  const auto tiled = evaluate_tiled (
      request, photo.image, memory_budget (64 << 20), { 9, 7, false, &stats });
  check (stats.tiles > 1 && !stats.whole_frame);
  check (cases::same (tiled.pixels, complete.pixels, 1e-6f));
  if (options.plane)
    check (cases::same (tiled.plane.value (), complete.plane.value (), 1e-6f));
  if (options.channel)
    check (cases::same (tiled.channel.value (), complete.channel.value (),
                        1e-6f));
  check (tiled.masks.size () == complete.masks.size ());
  for (const auto &[id, mask] : complete.masks)
    check (cases::same (tiled.masks.at (id), mask, 1e-6f));
  return complete;
}

void
_blending (const cases::labels &photo)
{
  auto image = photo.photo ({ { warp, _push (12, 0, 8), true, {}, .25f } });
  check (validate_order (image).has_value ());
  auto &item = image.stack.front ();
  const auto center = [&] { return _render (photo, image).pixels (32, 24); };
  check (center () == 29.f / 128);
  item.mode = DEVELOP_BLEND_AVERAGE;
  check (center () == 30.5f / 128);
  item.blend_enabled = false;
  check (center () == 20.f / 128);
  item.enabled = false;
  check (center () == 32.f / 128);
  item.enabled = item.blend_enabled = true;
  const auto rejected = [&]
    {
      const auto valid = validate_order (image);
      check (!valid && valid.error ().what == edit_problem::blending);
    };
  item.mode = DEVELOP_BLEND_OVERLAY;
  rejected ();
  item.mode = DEVELOP_BLEND_NORMAL2;
  item.params = crop_settings{ .25f, 0, .75f, 1 };
  rejected ();
  item.params = crop_settings{};
  rejected ();
}

void
_guides (const cases::labels &photo)
{
  auto image = photo.photo ({ { warp, _push (12, 0, 8), true, spot, .5f } });
  render_options options{ .region = { 11, 9, 39, 29 },
                          .plane = spot,
                          .display
                          = display_targets{ bind_target (image.output) } };
  for (const auto side : { guide::input, guide::candidate })
    {
      options.channel = channel_view{ warp, side, mask_channel::red };
      image.masks
          = { { spot,
                { warp, threshold{ side, channel::red, 26.f / 128 }, .5f } } };
      for (bool enabled : { true, false })
        {
          image.stack.front ().enabled = enabled;
          const auto result = _render (photo, image, options);
          const bool input = side == guide::input;
          check (result.channel.value () (32, 24)
                 == (input ? 32.f : 20.f) / 128);
          check (result.plane.value () (32, 24) == (input ? .5f : 0.f));
          check (result.pixels (32, 24)
                 == (enabled && input ? 29.f : 32.f) / 128);
        }
    }
}

void
_bypass (const cases::labels &photo)
{
  auto image = photo.photo ({ { warp, _push (12, 0, 8) } });
  image.masks = {
    { spot, { warp, threshold{ guide::candidate, channel::red, 26.f / 128 } } }
  };
  const render_options options{ .region = {},
                                .unframed = { warp },
                                .plane = spot };
  const auto key = [&]
    { return make_cache_key (*photo.request (image, options), photo.image); };
  const auto before = key ();
  const auto result = _render (photo, image, options);
  check (result.pixels (32, 24) == 32.f / 128);
  check (result.plane.value () (32, 24) == 1);
  image.stack.front ().params = liquify_settings{};
  check (before == key ());
  check (cases::same (*result.plane, *_render (photo, image, options).plane));
}

void
_fold (const cases::labels &photo)
{
  auto image = photo.photo ({ { first, exposure_settings{} },
                              { warp, _push (12, 0, 8), true, spot, .25f },
                              { last, exposure_settings{ 1 }, true, spot } });
  image.masks = {
    { spot,
      { first, threshold{ guide::input, channel::red, 26.f / 128 }, 1, true } }
  };
  check (*decode_edit (encode_edit (cases::valid (image))) == image);
  const edit_projection view (image, first, photo_frame (photo.image));
  check (view.reverse ({ 32, 24 }) == view.reverse ({ 20, 24 }));
  const auto result = _render (photo, image, { .region = {}, .plane = spot });
  // the two preimages share full coverage, even though the warp blends at 25%
  check (result.plane.value () (20, 24) == 1
         && result.plane.value () (32, 24) == 1);
  check (result.pixels (20, 24) == 40.f / 128);
  check (result.pixels (32, 24) == 58.f / 128);
  image.stack[1].opacity = 0;
  const auto clear = _render (photo, image, { .region = {}, .plane = spot });
  check (clear.plane.value () (32, 24) == 1);
  check (clear.pixels (32, 24) == 64.f / 128);
  image.stack[1].enabled = false;
  const auto disabled
      = _render (photo, image, { .region = {}, .plane = spot });
  check (disabled.plane.value () (32, 24) == 0);
  check (disabled.pixels (32, 24) == 32.f / 128);
}

void
_fold_projection ()
{
  auto grow = _push (12, 0, 8);
  grow.nodes.front ().mode = ops::warp_mode::grow;
  for (const auto &p : { grow, _push (16, 0, 8) })
    {
      const auto change
          = present (bind_operation (p))
                .geometry (cases::frame_of ({ 0, 0, width, height }));
      // any branch of the fold must sample the authored point
      for (double y = 16; y <= 32; y += .5)
        for (double x = 24; x <= 40; x += .5)
          {
            const auto q = change.reverse (change.forward ({ x, y }));
            check (std::hypot (q.x - x, q.y - y) < 1e-5);
          }
    }
}

void
_spatial (cases::labels &photo)
{
  auto image = photo.photo ({ { warp, _push (3, 2, 16), true, spot, .5f } });
  const mask_point authored{ 29.5f / width, 22.5f / height };
  const edit_projection view (image, warp, photo_frame (photo.image));
  const auto marker = view.forward (authored);
  check (std::hypot (marker.x - 32, marker.y - 24) < 1e-5);
  image.masks = { { spot, { warp, ellipse{ authored, .02f, .02f } } } };
  const auto verify = [&]
    {
      const auto result
          = _render (photo, image, { .region = {}, .plane = spot });
      check (result.plane.value () (32, 24) == 1);
      check (result.plane.value () (29, 22) == 0);
      check (result.pixels (32, 24) == 30.5f / 128);
      check (result.pixels (32, 24, 1) == 23.f / 128);
    };
  verify ();
  auto plane = image_buffer::allocate (
      { 0, 0, width, height }, { color_model::none, channel_role::coverage });
  for (int y = 0; y < height; ++y)
    for (int x = 0; x < width; ++x)
      plane (x, y) = float (x == 29 && y == 22);
  const auto raster = encode_raster (plane);
  photo.resources.assets.emplace (raster.id (), raster);
  image.masks.at (spot).value = raster.id ();
  verify ();
}

void
_export ()
{
  cases::labels photo (64, 48);
  auto &rgb = std::get<image_buffer> (photo.image.pixels);
  auto ramp = image_buffer::allocate (
      rgb.bounds (), { color_model::none, channel_role::coverage });
  for (int y = 0; y < 48; ++y)
    for (int x = 0; x < 64; ++x)
      {
        ramp (x, y) = x / 64.f;
        for (int c = 0; c < 3; ++c)
          rgb (x, y, c) = ramp (x, y);
      }
  const auto asset = encode_raster (ramp);
  photo.resources.assets.emplace (asset.id (), asset);
  // a stamp touching the origin must leave distant samples in place
  const liquify_settings push{
    { { .point = { 0, 0 }, .radius = 12.f / 64, .strength = -8.f / 64 },
      { .point = { .5f, .375f }, .radius = .25f, .strength = 8.f / 64 } }
  };
  constexpr instance_id after{ 4 };
  constexpr mask_id own{ 2 }, fresh{ 3 };
  auto image = photo.photo ({ { first, exposure_settings{}, true, spot, .5f },
                              { warp, push, true, own, .25f },
                              { last, exposure_settings{}, true, spot, .75f },
                              { after, exposure_settings{}, true, fresh } });
  image.masks = { { spot, { first, asset.id () } },
                  { own, { warp, asset.id () } },
                  { fresh, { after, asset.id () } } };
  const auto verify = [&] (int divisor, bool early)
    {
      render_options options{ .region = {},
                              .grid = { 1. / divisor },
                              .purpose = render_purpose::export_file,
                              .all_masks = true,
                              .resize_early = early };
      options.filters.scaling = pixel_filter::bilinear;
      const auto result = _render (photo, image, options);
      const auto &layers = result.masks;
      check (layers.size () == 4);
      const auto sample = [&] (int x, int y, float input, float warped)
        {
          check (layers.at (first) (x, y) == .5f * warped / 64);
          check (layers.at (warp) (x, y) == .25f * warped / 64);
          check (layers.at (last) (x, y) == .75f * warped / 64);
          check (layers.at (after) (x, y) == input / 64);
          check (result.pixels (x, y)
                 == (input + .25f * warped / 64 * (warped - input)) / 64);
        };
      // the half-size tent has weights 1,3,3,1 over 8, repeating the edge
      const float phase = divisor == 1 ? 0.f : .5f;
      sample (56 / divisor, 24 / divisor, 56 + phase, 56 + phase);
      if (divisor == 1 || early)
        {
          sample (0, 0, early ? .625f : 0.f, 4 + phase);
          sample (32 / divisor, 24 / divisor, 32 + phase, 28 + phase);
        }
      else
        {
          // reducing the warped ramp preserves the ratios between layers
          const float prior = layers.at (first) (16, 12);
          check (2 * prior < layers.at (after) (16, 12));
          check (std::abs (2 * layers.at (warp) (16, 12) - prior) < 1e-6f);
          check (std::abs (layers.at (last) (16, 12) - 1.5f * prior) < 1e-6f);
        }
    };
  verify (1, false);
  verify (2, true);
  verify (2, false);
}
}

int
main ()
{
  cases::labels photo (width, height);
  auto &rgb = std::get<image_buffer> (photo.image.pixels);
  for (int y = 0; y < height; ++y)
    for (int x = 0; x < width; ++x)
      {
        rgb (x, y, 0) = x / 128.f;
        rgb (x, y, 1) = y / 128.f;
        rgb (x, y, 2) = .5f;
      }
  _blending (photo);
  _guides (photo);
  _bypass (photo);
  _fold (photo);
  _fold_projection ();
  _spatial (photo);
  _export ();
}
