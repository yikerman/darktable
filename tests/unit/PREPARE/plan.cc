/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "core/decoded_image.h"
#include "ir/prepare.h"
#include "ops/channelmixerrgb/settings.h"
#include "ops/crop/settings.h"
#include "ops/demosaic/settings.h"
#include "ops/exposure/settings.h"
#include "ops/overlay/settings.h"
#include "ops/rawprepare/settings.h"
#include "ops/temperature/settings.h"
#include "tests/unit/support/edits.h"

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
  constexpr instance_id first{ 4 }, second{ 1 }, last{ 9 }, unprepared{ 2 };
  constexpr mask_id shared{ 11 }, red{ 3 }, unused{ 14 };
  render_options options{ { 7, 13, 5, 3 } };
  edit image{};
  image.source = a.id ();
  image.stack = { { first, exposure_settings{ 1 }, true, shared },
                  { second, defaults ("bloom"), true, shared },
                  { last, exposure_settings{ -1 }, false } };
  image.masks
      = { { shared,
            { first, mask_group{ { red, DT_MASKS_COMBINE_REPLACE } } } },
          { red, { first, threshold{ guide::candidate, channel::red, .5f } } },
          { unused, { last, 0.f } } };

  input_facts facts{};
  facts.decoder = image_decoder::bayer;
  facts.active = facts.full = { 0, 0, 40, 60 };
  const auto prepare = [&] ()
    {
      return prepare_render (
          capture_request (cases::valid (image), available, options),
          [&] (const edit &)
            { return operation_frame{ { 0, 0, 40, 60 }, 1, &facts }; });
    };
  auto pilot = prepare ();
  const auto &steps = pilot.stages.back ().steps;
  if (steps.size () != 2 || steps[0].index != 0 || steps[1].index != 1)
    return 1;
  if (steps[0].produce != std::vector{ red, shared }
      || steps[0].release != std::vector{ red }
      || steps[1].release != std::vector{ shared })
    return 2;
  constexpr sample_format rgb{ color_model::rgb, channel_role::alpha };
  if (steps[0].input != rgb || steps[1].input != rgb || steps[1].output != rgb
      || steps[0].needs_everything () || steps[0].moves ()
      || steps[0].replaces ()
      || steps[0].change.bounds != rect_in<space::output>{ 0, 0, 40, 60 })
    return 3;

  image.stack.front ().enabled = false;
  options.plane = shared;
  auto side = prepare ();
  const auto &producer = side.stages.back ().steps.front ();
  if (producer.apply || !producer.candidate
      || !side.stages.back ().steps.back ().release.empty ())
    return 4;
  options.plane.reset ();
  std::get<threshold> (image.masks.at (red).value).from = guide::input;
  auto input = prepare ();
  const auto &guide = input.stages.back ().steps.front ();
  if (guide.candidate || guide.produce.empty ())
    return 5;

  image.working = DT_COLORSPACE_NONE;
  if (validate_order (image))
    return 6;
  image.working = DT_COLORSPACE_LIN_REC2020;
  image.masks.at (red).value
      = mask_group{ { shared, DT_MASKS_COMBINE_REPLACE } };
  if (validate_order (image))
    return 7;
  image.masks.clear ();

  // the levels where the sensor clips follow the enabled operations
  facts.active = { 3, 1, 30, 50 };
  facts.exif_orientation = 6;
  image.input = input_kind::bayer;
  image.stack = { { unprepared, rawprepare_settings{} },
                  { first, temperature_settings{ 2, 1, 3, 1 } },
                  { second, demosaic_settings{} },
                  { last, channelmixerrgb_settings{} } };
  auto sensor = prepare ();
  const auto &raw = sensor.stages.back ().steps;
  if (raw.size () != 4 || raw[1].input.role != channel_role::sensor
      || !raw[0].replaces () || !raw[0].moves () || raw[1].replaces ()
      || raw[1].frame.bounds != rect_in<space::input>{ 3, 1, 30, 50 }
      || raw[2].output != rgb || !raw[2].replaces ()
      || raw[3].frame.bounds != rect_in<space::input>{ 0, 0, 50, 30 }
      || raw[1].saturation != sensor_levels{ 1, 1, 1, 1 }
      || raw[2].saturation != sensor_levels{ 2, 1, 3, 1 }
      || raw[3].saturation != sensor_levels{ 2, 1, 3, 1 })
    return 8;
  image.stack[1].enabled = false;
  if (prepare ().stages.back ().steps.back ().saturation
      != sensor_levels{ 1, 1, 1, 1 })
    return 9;
  image.stack.back ().params = exposure_settings{ .deflicker = true };
  if (!prepare ().stages.back ().steps.back ().op.histogram ())
    return 11;
  // what is measured in the complete sensor needs all of it
  image.stack[2].params = demosaic_settings{ .greens = green_match::full };
  if (!prepare ().stages.back ().steps[1].needs_everything ())
    return 10;

  constexpr revision_id other{ 22 };
  edit layer{};
  layer.source = b.id ();
  layer.stack = { { first, exposure_settings{} } };
  available.revisions.insert_or_assign (other, cases::valid (layer));
  image.input = input_kind::rgb;
  image.stack = { { first, exposure_settings{} },
                  { second, overlay_settings{ { other, {} } } },
                  { last, crop_settings{ .25f } } };
  auto composite = prepare ();
  const auto &layers = composite.stages;
  if (layers.size () != 2 || layers.front ().last_reader != 1
      || layers.back ().steps[1].layer != 0 || layers.back ().steps[0].layer
      || layers.front ().frame.bounds != rect_in<space::input>{ 0, 0, 40, 60 }
      || layers.back ().frame.bounds != rect_in<space::input>{ 0, 0, 30, 60 })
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
  if (picked.measurements != std::vector<std::size_t>{ 0 })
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
  if (steps[0].op.settings.as<exposure_settings> ().ev != 1
      || pilot.stages.back ().image->stack.size () != 3
      || pilot.request->original ().id () != a.id ())
    return 19;
}
