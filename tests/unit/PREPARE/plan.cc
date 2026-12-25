/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ir/prepare.h"
#include "ops/crop/settings.h"

#include <stdexcept>

using namespace dt;

static bool
_rejects (auto test)
{
  try
    {
      test ();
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
  const pinned_source a (std::array<std::uint8_t, 1>{ 1 }),
      b (std::array<std::uint8_t, 1>{ 2 });
  revision_resources available{ {}, {}, { { a.id (), a }, { b.id (), b } } };
  constexpr instance_id first{ 4 }, second{ 1 }, last{ 9 };
  constexpr mask_id shared{ 11 }, red{ 3 }, unused{ 14 };
  render_options options{ { 7, 13, 5, 3 } };
  edit image{};
  image.source = a.id ();
  image.stack = { { first, exposure{ 1 }, true, shared },
                  { second, color_contrast{}, true, shared },
                  { last, exposure{ -1 }, false } };
  image.masks
      = { { shared,
            { first, mask_group{ { red, DT_MASKS_COMBINE_REPLACE } } } },
          { red, { first, threshold{ guide::candidate, channel::red, .5f } } },
          { unused, { last, 0.f } } };

  const auto prepare = [&] ()
    {
      return prepare_render (capture_request (
          std::make_shared<const edit> (image), available, options));
    };
  auto pilot = prepare ();
  const auto &steps = pilot.stages.back ().steps;
  if (steps.size () != 2 || steps[0].transform->scale != 2
      || steps[0].input_window != options.region)
    return 1;
  if (steps[0].produce != std::vector{ red, shared }
      || !steps[0].guide_candidate || steps[0].guide_input
      || steps[0].release != std::vector{ red }
      || steps[1].release != std::vector{ shared })
    return 2;
  constexpr sample_format rgb{ color_model::rgb, channel_role::alpha };
  if (steps[0].operation != rgb || steps[1].input != rgb
      || steps[1].output != rgb
      || steps[1].operation
             != sample_format{ color_model::lab, channel_role::alpha }
      || steps[1].enter != color_conversion::rgb_to_lab
      || steps[1].leave != color_conversion::lab_to_rgb)
    return 3;

  image.stack.front ().enabled = false;
  options.plane = shared;
  auto side = prepare ();
  const auto &producer = side.stages.back ().steps.front ();
  if (producer.apply || !producer.candidate || !producer.guide_candidate
      || !side.stages.back ().steps.back ().release.empty ())
    return 4;
  options.plane.reset ();
  std::get<threshold> (image.masks.at (red).value).from = guide::input;
  auto input = prepare ();
  const auto &guide = input.stages.back ().steps.front ();
  if (!guide.guide_input || guide.guide_candidate || guide.candidate
      || guide.transform)
    return 5;

  image.working = DT_COLORSPACE_NONE;
  if (!_rejects (prepare))
    return 6;
  image.working = DT_COLORSPACE_LIN_REC2020;
  image.masks.at (red).value
      = mask_group{ { shared, DT_MASKS_COMBINE_REPLACE } };
  if (!_rejects (prepare))
    return 7;
  image.masks.clear ();

  image.input = input_kind::bayer;
  image.stack = { { first, white_balance{ { 2, 1, 3, 1 } } },
                  { second, demosaic{} },
                  { last, calibration{} } };
  auto sensor = prepare ();
  const auto &raw = sensor.stages.back ().steps;
  if (raw[0].input.role != channel_role::sensor
      || raw[0].enter != color_conversion::none || raw[0].input_window
      || raw[1].output != rgb
      || raw[2].followed_balance != white_balance{ { 2, 1, 3, 1 } })
    return 8;
  image.stack.front ().enabled = false;
  if (prepare ().stages.back ().steps.back ().followed_balance
          != white_balance{}
      || raw[2].followed_balance != white_balance{ { 2, 1, 3, 1 } })
    return 9;
  image.stack.back ().params = exposure{ .deflicker = true };
  if (!_rejects (prepare))
    return 10;
  options.exposure[a.id ()] = { 0, 2, true };
  auto analysis = prepare ();
  const auto &automatic = analysis.stages.back ().steps.back ();
  if (automatic.analysis != analysis_domain::full_raw || automatic.transform)
    return 11;

  constexpr revision_id other{ 22 };
  edit layer{};
  layer.source = b.id ();
  layer.stack = { { first, exposure{} } };
  available.revisions[other] = std::make_shared<const edit> (layer);
  image.input = input_kind::rgb;
  image.stack = { { first, exposure{} },
                  { second, overlay{ other, {} } },
                  { last, crop_settings{ .25f }.values () } };
  options.exposure[b.id ()] = { 0, 1, false };
  auto composite = prepare ();
  const auto &layers = composite.stages;
  if (layers.size () != 2 || layers.front ().steps[0].transform->scale != 2
      || layers.back ().steps[0].transform->scale != 4
      || layers.front ().last_reader != 1
      || layers.back ().steps[1].secondary != 0
      || layers.back ().steps[0].input_window)
    return 12;
  options.unframed = { last };
  if (prepare ().stages.back ().steps.size () != 2)
    return 13;

  options.unframed.clear ();
  options.through = first;
  if (prepare ().stages.size () != 1)
    return 14;
  options.measurements.push_back ({ measurement_kind::picker,
                                    measurement_space::working,
                                    { 30, 40, 1, 1 },
                                    first });
  auto measured = prepare ();
  const auto &picked = measured.stages.back ().steps.front ();
  if (picked.measurements != std::vector<std::size_t>{ 0 }
      || picked.input_window)
    return 15;
  options.format = { color_model::cmyk, channel_role::ink };
  if (!_rejects (prepare))
    return 16;
  options.format = { color_model::none, channel_role::coverage };
  if (!_rejects (prepare))
    return 17;
  options.format = { color_model::none, channel_role::sensor };
  if (!_rejects (prepare))
    return 18;
  available = {};
  if (steps[0].transform->scale != 2
      || pilot.stages.back ().image->stack.size () != 3
      || pilot.request->original ().id () != a.id ())
    return 19;
}
