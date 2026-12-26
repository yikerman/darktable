/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ir/edit_codec.h"
#include "ops/exposure/settings.h"
#include "runtime/cache.h"
#include "runtime/tiles.h"
#include "tests/unit/support/edits.h"

#include <cmath>

using namespace dt;

int
main ()
{
  const pinned_source source (std::array<std::uint8_t, 1>{ 96 });
  const pixel_rect bounds{ 0, 0, 25, 17 };
  auto input = image_buffer::allocate (
      bounds, { color_model::rgb, channel_role::alpha });
  for (int y = 0; y < bounds.height; ++y)
    for (int x = 0; x < bounds.width; ++x)
      for (int c = 0; c < 4; ++c)
        input (x, y, c) = .125f;
  input_facts facts{};
  facts.decoder = image_decoder::tiff;
  facts.full = facts.active = bounds;
  facts.working = DT_COLORSPACE_LIN_REC709;
  const decoded_image original{ source.id (), facts, input };
  revision_resources resources;
  resources.originals.emplace (source.id (), source);
  constexpr instance_id a{ 1 }, b{ 2 };
  constexpr mask_id shared{ 1 }, group{ 2 }, inactive{ 3 }, disabled{ 4 };
  edit image{};
  image.source = source.id ();
  image.working = facts.working;
  image.stack = { { a, exposure_settings{ 1 }, false },
                  { b, exposure_settings{ 1 }, true, group } };
  image.masks
      = { { shared, { a, .25f } },
          { inactive, { a, .9f, 1, false, false } },
          { disabled, { a, asset_id{ { 7 } } } },
          { group,
            { b, mask_group{ { shared,
                               DT_MASKS_COMBINE_DIFFERENCE,
                               true,
                               1,
                               false,
                               { .brightness = .5f } },
                             { inactive, DT_MASKS_COMBINE_DIFFERENCE },
                             { disabled, DT_MASKS_COMBINE_DIFFERENCE, false },
                             { shared, DT_MASKS_COMBINE_DIFFERENCE } } } } };
  mask_group empty;
  empty.combine = DT_MASKS_COMBINE_PRODUCT;
  image.masks.emplace (mask_id{ 5 }, mask{ b, empty });
  std::get<mask_group> (image.masks.at (group).value).combine
      = DT_MASKS_COMBINE_DIFFERENCE;
  if (mask_closure (image.masks, { group }).size () != 4
      || *decode_edit (encode_edit (cases::valid (image))) != image)
    return 1;
  const auto request = [&] (std::optional<mask_id> plane = {})
    {
      render_options options{ bounds };
      options.plane = plane;
      return capture_request (cases::valid (image), resources, options);
    };
  const auto key = [&] { return make_cache_key (*request (), original); };
  const auto first = key ();
  image.stack.back ().mask_locked = true;
  if (key () != first)
    return 2;
  auto &edges = std::get<mask_group> (image.masks.at (group).value).members;
  const auto value = [&]
    {
      const auto result = evaluate_photo (request (group), original);
      return result.plane.value () (7, 5);
    };
  // at +.5 brightness the lower endpoint is unchanged and .25 becomes .5
  if (value () != .5f * (1.f - .25f))
    return 3;
  std::ranges::reverse (edges);
  if (value () != .25f * (1.f - .5f) || key () == first)
    return 4;
  auto &edge = edges.back ();
  edge.refine = { .from = guide::candidate, .feather = 1 };
  const memory_budget budget (32 * 1024 * 1024);
  tile_stats stats;
  const auto tiled = evaluate_tiled (request (group), original, budget,
                                     { 9, 7, false, &stats });
  if (stats.whole_frame
      || std::abs (tiled.plane.value () (7, 5) - .1875f) > .001f)
    return 5;
  edge.refine.blur = 2;
  evaluate_tiled (request (group), original, budget, { 9, 7, false, &stats });
  if (!stats.whole_frame)
    return 6;
  image.stack.back ().blend_enabled = false;
  if (!request ()->closure.inputs.begin ()->second.masks.empty ()
      || key () == first
      || evaluate_photo (request (), original).pixels (7, 5, 0) != .25f)
    return 7;
  image.stack.back ().enabled = false;
  const auto demanded = request (group);
  if (!demanded->closure.inputs.begin ()->second.candidates.contains (b))
    return 8;
  edge.enabled = false;
  if (request (group)->closure.inputs.begin ()->second.candidates.contains (b))
    return 9;
  edge.refine.feather = -1;
  if (validate_order (image))
    return 10;
}
