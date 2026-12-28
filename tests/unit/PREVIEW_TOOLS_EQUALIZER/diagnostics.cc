/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ops/colorequal/settings.h"
#include "ops/contrastntexture/settings.h"
#include "ops/crop/settings.h"
#include "ops/exposure/settings.h"
#include "ops/satcurvergb/settings.h"
#include "ops/toneequal/settings.h"
#include "runtime/dispatch.h"
#include "runtime/frame_output.h"
#include "tests/unit/COLOR_BOUNDARY/check.h"
#include "tests/unit/support/edits.h"
#include "tests/unit/support/render.h"

using namespace dt;
using namespace dt::ops;
using cases::check;
using cases::close;

int
main ()
{
  constexpr instance_id target{ 1 }, later{ 2 }, crop{ 3 };
  constexpr mask_id mask{ 1 };
  constexpr pixel_rect bounds{ 0, 0, 64, 32 };
  const pinned_source source (std::array<std::uint8_t, 1>{ 4 });
  revision_resources files;
  files.originals.emplace (source.id (), source);
  auto rgb = image_buffer::allocate (
      bounds, { color_model::rgb, channel_role::alpha });
  for (int y = 0; y < bounds.height; ++y)
    for (int x = 0; x < bounds.width; ++x)
      {
        rgb (x, y, 0) = (x + 1) / 128.f;
        rgb (x, y, 1) = .25f;
        rgb (x, y, 2) = (y + 1) / 64.f;
        rgb (x, y, 3) = .5f;
      }
  const auto original = cases::rgb_original (source.id (), rgb);
  edit image{};
  image.source = source.id ();
  image.masks.emplace (mask, dt::mask{ target, 0.f });
  render_dispatch engine;
  const auto run = [&] (operation_values params, operation_view view,
                        bool diagnostic = true)
    {
      check (view.monitor_codes == diagnostic);
      image.stack = { { target, params, true, mask },
                      { later, exposure_settings{ 1 } },
                      { crop, crop_settings{ .25f, 0, .75f, 1 } } };
      const auto root = cases::valid (image);
      render_options options{ .region = bounds,
                              .through = target,
                              .view = view,
                              .display = display_targets{
                                  bind_target (image.output) } };
      const auto prefix = capture_request (root, files, options);
      const auto base = engine.render (prefix, original);
      options.through.reset ();
      options.region = photo_bounds (image, original, options);
      const auto request = capture_request (root, files, options);
      const auto &needed
          = request->closure.inputs.at (request->closure.order.back ());
      check (needed.candidates.contains (crop));
      const auto result = engine.render (request, original);
      const auto frame = make_frame (*request, result);
      const auto codes = encode_frame (frame);
      check (result.pixels.bounds () == pixel_rect{ 0, 0, 32, 32 });
      if (diagnostic)
        {
          check (needed.masks.empty () && !needed.candidates.contains (later));
          check (frame.mask_displayed && frame.monitor_codes);
          for (int y : { 0, 16, 31 })
            for (int x : { 0, 16, 31 })
              for (int c = 0; c < 4; ++c)
                close (codes (x, y, c), base.pixels (x + 16, y, c), 1e-5);
        }
      else
        {
          check (needed.candidates.contains (later) && !frame.mask_displayed);
          close (result.pixels (0, 0, 0), 2 * base.pixels (16, 0, 0), 1e-5);
        }
      options.view.reset ();
      const auto normal
          = engine.render (capture_request (root, files, options), original);
      close (normal.pixels (0, 0, 0), 2 * rgb (16, 0, 0), 1e-5);
    };
  run (colorequal_settings{},
       view_of<colorequal_settings> (target, colorequal_view{}));
  run (satcurvergb_settings{},
       view_of<satcurvergb_settings> (target, satcurvergb_view{}));
  run (contrastntexture_settings{},
       view_of<contrastntexture_settings> (target, contrastntexture_view{}));
  const toneequal_settings tone{ .details = toneequal_filter::none };
  for (bool display : { true, false })
    run (tone, view_of<toneequal_settings> (target, toneequal_view{ display }),
         display);
}
