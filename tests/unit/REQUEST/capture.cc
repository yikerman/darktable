/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ir/request.h"
#include "ops/crop/settings.h"
#include "ops/exposure/settings.h"
#include "tests/unit/support/edits.h"

#include <stdexcept>

using namespace dt;

int
main ()
{
  const pinned_source source (std::array<std::uint8_t, 2>{ 1, 3 });
  revision_resources available;
  available.originals.emplace (source.id (), source);
  edit image{};
  image.source = source.id ();
  image.stack = { { instance_id{ 5 }, exposure_settings{ 1 } },
                  { instance_id{ 7 }, crop_settings{ .25f } } };
  const auto root = cases::valid (image);

  render_options options{ { 7, 13, 5, 3 } };
  options.purpose = render_purpose::export_file;
  options.depth = precision::u16;
  options.dithering = dither::automatic;
  auto file = capture_request (root, available, options);

  options.purpose = render_purpose::preview;
  options.grid.scale = .5;
  options.depth = precision::f32;
  options.unframed = { instance_id{ 7 } };
  options.measurements.push_back ({ measurement_kind::picker,
                                    measurement_space::working,
                                    { 7, 13, 1, 1 },
                                    instance_id{ 5 } });
  const dt_color_target_t hdr{ DT_COLORSPACE_PQ_REC2020, "",
                               DT_INTENT_PERCEPTUAL, 0, 2000 };
  auto preview = capture_request (root, available, options, bind_target (hdr));
  options.measurements.clear ();
  image.stack.clear ();
  available.originals.at (source.id ()).reset ();
  try
    {
      capture_request (root, available, options);
      return 1;
    }
  catch (const std::invalid_argument &)
    {
    }
  available = {};

  if (file->options.depth != precision::u16
      || file->options.dithering != dither::automatic
      || file->options.grid.scale != 1 || !file->options.unframed.empty ()
      || !file->options.measurements.empty ())
    return 2;
  if (preview->options.measurements.size () != 1
      || preview->options.grid.scale != .5
      || preview->options.unframed != std::set{ instance_id{ 7 } }
      || preview->delivery.settings != hdr)
    return 3;
  if (preview->closure.root != file->closure.root
      || file->delivery.settings.type != DT_COLORSPACE_SRGB
      || file->closure.root->stack.size () != 2
      || file->original ().bytes ()[1] != 3)
    return 4;
}
