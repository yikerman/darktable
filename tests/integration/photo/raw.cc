/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "codecs/input.h"
#include "ir/edit_codec.h"
#include "ops/blurs/settings.h"
#include "ops/channelmixerrgb/settings.h"
#include "ops/crop/settings.h"
#include "ops/exposure/edit.h"
#include "ops/overlay/settings.h"
#include "ops/rawprepare/settings.h"
#include "ops/retouch/settings.h"
#include "ops/sigmoid/settings.h"
#include "runtime/delivery.h"
#include "runtime/photo.h"
#include "session/edited_export.h"
#include "session/session_store.h"
#include "tests/unit/INPUT/fixtures.h"
#include "tests/unit/support/edits.h"
#include "tests/unit/support/profile.h"
#include "tests/unit/support/render.h"

#include <cmath>
#include <spawn.h>
#include <sys/wait.h>
#include <unistd.h>

using namespace dt;

static bool
_same (const image_buffer &a, const image_buffer &b)
{
  if (a.bounds () != b.bounds () || a.format () != b.format ()
      || a.grid () != b.grid ())
    return false;
  const auto r = a.bounds ();
  for (int y = r.y; y < r.y + r.height; ++y)
    for (int x = r.x; x < r.x + r.width; ++x)
      for (int c = 0; c < a.channels (); ++c)
        if (!(std::abs (a (x, y, c) - b (x, y, c)) < 5e-6f))
          return false;
  return true;
}

int
main ()
{
  cases::profile paths;
  catalog_store store (paths.database);
  edit_events events;
  const auto path = paths.home / "sensor.dng";
  cases::write_bayer (path, true, { 64, 65, 66, 67 });
  const auto id = import_source (store, events, path);
  auto doc = document_session::open (store, id);
  const auto &original
      = doc.resources.originals.at (doc.version ().source).value ();
  const auto decoded = decode_source (original);
  edit value = *initial_edit (decoded);
  const auto &exposure = cases::step<exposure_settings> (value);
  if (value.input.kind != input_kind::bayer || value.stack.size () != 5
      || exposure.params.as<exposure_settings> ().ev != .95f)
    return 1;
  value.stack[0].params = rawprepare_settings{ cases::unbalanced };
  value = *checked (remove_instance (value, exposure.id));
  value.output.type = DT_COLORSPACE_LIN_REC709;
  value.working = DT_COLORSPACE_LIN_REC709;
  doc.editor.apply (cases::valid (value));
  const auto full = photo_bounds (value, decoded);
  if (full != pixel_rect{ 0, 0, 3, 5 })
    return 2;

  render_options options{ full };
  options.detail = true;
  options.measurements
      = { { measurement_kind::picker,
            measurement_space::working,
            { 2, 0, 1, 1 },
            cases::step<channelmixerrgb_settings> (value).id } };
  const auto capture = [&]
    {
      return capture_request (doc.editor.current (), doc.resources, options);
    };
  const auto first = evaluate_photo (capture (), decoded);
  const auto &read
      = std::get<picker_values> (first.observations.at (0).values);
  if (!first.detail || !(first.detail.value () (1, 2) > 0)
      || !(std::abs (read.mean[0] + .16847518f) < 5e-6f)
      || !(std::abs (read.mean[1] - .13464590f) < 5e-6f)
      || !(std::abs (read.mean[2] - .35853097f) < 5e-6f))
    return 3;

  auto updated = value;
  updated.stack[0].params = rawprepare_settings{ { { 1.5f, 1, 1.25f, 1 } } };
  doc.editor.apply (cases::valid (updated));
  const auto changed = evaluate_photo (capture (), decoded);
  if (!(std::abs (changed.pixels (2, 0, 0) + .25033833f) < 5e-6f)
      || _same (changed.pixels, first.pixels))
    return 4;
  if (!doc.editor.undo ()
      || !_same (first.pixels, evaluate_photo (capture (), decoded).pixels))
    return 5;

  const instance_id effect{ 6 };
  const mask_id shared{ 1 };
  value.stack.push_back (
      { effect, exposure_settings{ .5f, 0, true, 40, -2 }, true, shared });
  value.masks.emplace (
      shared,
      mask{ effect, threshold{ guide::candidate, channel::red, .25f } });
  value.stack.push_back ({ instance_id{ 7 }, blurs_settings{} });
  value.stack.push_back (
      { instance_id{ 8 },
        ops::retouch_settings{ { { .shape = ellipse{ { .2f, .1f }, .1f, .1f },
                                   .algorithm = ops::repair::clone,
                                   .source = { .7f, .8f } } } } });
  value.stack.push_back ({ instance_id{ 9 }, crop_settings{ 0, 0, 1, .8f } });
  value.stack.push_back (
      { instance_id{ 10 }, exposure_settings{ -.2f }, true, shared });
  doc.editor.apply (cases::valid (value));
  options.plane = shared;
  options.region = photo_bounds (value, decoded);
  const auto cropped = evaluate_photo (capture (), decoded);
  if (!cropped.plane || cropped.plane->bounds () != pixel_rect{ 0, 0, 3, 4 }
      || cropped.detail->bounds () != cropped.plane->bounds ())
    return 6;

  options.unframed = { instance_id{ 9 } };
  options.region = full;
  const auto tool = evaluate_photo (capture (), decoded);
  if (!_same (cropped.pixels, tool.pixels.crop (cropped.pixels.bounds ()))
      || !_same (*cropped.plane, tool.plane->crop (cropped.pixels.bounds ())))
    return 7;
  options.unframed.clear ();
  options.region = { 0, 1, 2, 2 };
  const auto partial = evaluate_photo (capture (), decoded);
  if (!_same (cropped.pixels.crop (options.region), partial.pixels))
    return 8;

  value.stack.push_back ({ instance_id{ 11 },
                           overlay_settings{ { {}, instance_id{ 7 } } },
                           true,
                           {},
                           .25f });
  value.stack.push_back ({ instance_id{ 12 }, sigmoid_settings{} });
  doc.editor.apply (cases::valid (value));
  if (!doc.save (store, events) || doc.dirty ())
    return 9;
  auto reopened = document_session::open (store, id);
  if (*reopened.editor.current () != value)
    return 10;
  options.region = photo_bounds (value, decoded);
  options.purpose = render_purpose::export_file;
  const auto file = paths.output / "raw.tif";
  const auto sdr
      = pin_export (doc.editor.current (), doc.resources, options, { file });
  auto hdr = capture_request (reopened.editor.current (), reopened.resources,
                              options,
                              bind_target ({ DT_COLORSPACE_PQ_REC2020, "",
                                             DT_INTENT_PERCEPTUAL, 0, 1000 }));
  const auto narrow = evaluate_photo (sdr.request, decoded);
  const auto bright = evaluate_photo (hdr, decoded);
  if (_same (narrow.pixels, bright.pixels)
      || !_same (*narrow.plane, *bright.plane)
      || std::get<picker_values> (narrow.observations.at (0).values).mean
             != std::get<picker_values> (bright.observations.at (0).values)
                    .mean)
    return 11;
  auto delivery = deliver_pixels (*hdr, bright);
  if (delivery.icc || !delivery.cicp || delivery.cicp->transfer != 16)
    return 12;
  if (!_same (narrow.pixels,
              evaluate_photo (capture_request (reopened.editor.current (),
                                               reopened.resources, options),
                              decode_source (original))
                  .pixels))
    return 13;
  if (deliver_file (sdr).status != file_status::delivered)
    return 14;
  const auto readback
      = decode_source (*pinned_source::read (file), decode_quality::full,
                       DT_COLORSPACE_LIN_REC709);
  if (!_same (readback.rgb (), narrow.pixels)
      || !readback.facts.embedded_profile)
    return 15;

  std::string cli = DT_CLI_PATH, catalog = paths.database.string (),
              version = std::to_string (id.value);
  auto filename = (paths.output / "cli.tif").string ();
  char *args[]{ cli.data (), catalog.data (), version.data (),
                filename.data (), nullptr };
  pid_t child;
  if (posix_spawn (&child, cli.c_str (), nullptr, nullptr, args, environ))
    return 16;
  int status;
  if (waitpid (child, &status, 0) != child || !WIFEXITED (status)
      || WEXITSTATUS (status))
    return 17;
  if (!_same (decode_source (*pinned_source::read (filename),
                             decode_quality::full, DT_COLORSPACE_LIN_REC709)
                  .rgb (),
              narrow.pixels))
    return 18;
}
