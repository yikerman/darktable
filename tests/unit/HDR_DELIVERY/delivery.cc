/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "codecs/input.h"
#include "runtime/frame_output.h"
#include "runtime/photo.h"
#include "session/jobs/export_batch.h"
#include "tests/unit/INPUT/fixtures.h"
#include "tests/unit/support/edits.h"
#include "tests/unit/support/profile.h"

#include <cmath>
#include <fstream>

using namespace dt;
namespace fs = std::filesystem;

static bool
_refused (const pinned_export &job)
{
  try
    {
      validate_export (job);
      return false;
    }
  catch (const std::invalid_argument &)
    {
    }
  const auto result = deliver_file (job);
  return result.status == file_status::failed && !result.content
         && !result.message.empty () && !fs::exists (job.output.path);
}

int
main ()
{
  cases::profile paths;
  const auto input = paths.home / "chart.tif";
  cases::write_chart (input);
  const auto source = pinned_source::read (input).value ();
  revision_resources resources;
  resources.originals.emplace (source.id (), source);

  edit image{};
  image.working = DT_COLORSPACE_LIN_REC709;
  image.source = source.id ();
  image.output.type = DT_COLORSPACE_LIN_REC709;
  image.output.peak = 203;
  const auto sdr = cases::valid (image);
  image.output.peak = 406;
  const auto hdr = cases::valid (image);
  const auto white = bind_target (sdr->output);
  const auto twice = bind_target (hdr->output);

  using enum export_format;
  using enum precision;
  const auto job
      = [&] (const valid_edit &root, export_format format, precision depth,
             const char *name, std::optional<bound_target> replacement = {})
    {
      render_options options{ { 0, 0, 5, 3 } };
      options.depth = depth;
      export_output output{ paths.output / name, format };
      output.discard_alpha = format == jpeg;
      return pin_export (root, resources, options, output, replacement);
    };
  if (!_refused (job (hdr, jpeg, u8, "hdr.jpg"))
      || !_refused (job (hdr, tiff, u16, "hdr.tif"))
      || !_refused (job (sdr, jpeg, u8, "override.jpg", twice))
      || !fs::is_empty (paths.output))
    return 1;

  const auto valid = job (sdr, jpeg, u8, "sdr.jpg");
  const auto plain = deliver_file (valid);
  if (plain.status != file_status::delivered
      || deliver_file (job (sdr, tiff, u16, "sdr.tif")).status
             != file_status::delivered)
    return 2;

  const auto full = job (hdr, tiff, f32, "float.tif");
  if (deliver_file (full).status != file_status::delivered)
    return 3;
  const auto decoded
      = decode_source (pinned_source::read (full.output.path).value (),
                       decode_quality::full, DT_COLORSPACE_LIN_REC709);
  if (!(std::abs (decoded.rgb () (0, 0, 2) - 2.f) < 1e-5f))
    return 4;
  const auto original = deliver_file (job (hdr, copy, u8, "copy.tif"));
  if (original.status != file_status::delivered
      || original.content != source.id ())
    return 5;

  for (auto type : { DT_COLORSPACE_PQ_REC2020, DT_COLORSPACE_HLG_REC2020 })
    {
      const auto signal
          = bind_target ({ type, "", DT_INTENT_PERCEPTUAL, 0, 1000 });
      const auto name
          = type == DT_COLORSPACE_PQ_REC2020 ? "pq.png" : "hlg.png";
      if (!_refused (job (sdr, jpeg, u8, "signal.jpg", signal))
          || !_refused (job (sdr, png, u8, "signal.png", signal))
          || deliver_file (job (hdr, png, u16, name, signal)).status
                 != file_status::delivered)
        return 6;
    }

  const auto existing = paths.output / "existing.jpg";
  std::ofstream (existing) << "keep";
  const auto before = pinned_source::read (existing).value ();
  auto replace = valid.output;
  replace.path = existing;
  replace.collision = collision_policy::replace;
  photo_batch batch{ { { version_id{ 1 }, sdr, resources, replace } },
                     { .profile = twice, .depth = u8 } };
  batch.create_directories = true;
  bool submitted = false;
  const auto results = run_batch (batch, {},
                                  [&] (const auto &, const auto &, auto)
                                    {
                                      submitted = true;
                                      return handoff_status::delivered;
                                    });
  if (!results.front ().file
      || results.front ().file->status != file_status::failed || submitted
      || pinned_source::read (existing).value ().id () != before.id ())
    return 7;
  batch.items.front ().root = hdr;
  batch.delivery.profile = white;
  const auto result = run_batch (batch).front ().file;
  if (!result || result->status != file_status::delivered
      || result->content != plain.content)
    return 8;

  const auto folder = paths.output / "automatic";
  auto &output = batch.items.front ().output;
  output.path = folder / "chart.jpg";
  output.collision = collision_policy::skip;
  batch.delivery.profile.reset ();
  if (run_batch (batch).front ().file.value ().status != file_status::failed
      || fs::exists (folder))
    return 9;
  batch.items.front ().root = sdr;
  if (!format_available (heif))
    {
      output.format = heif;
      output.discard_alpha = false;
      if (run_batch (batch).front ().file.value ().status
              != file_status::failed
          || fs::exists (folder))
        return 10;
      output.format = jpeg;
      output.discard_alpha = true;
    }
  batch.create_directories = false;
  if (run_batch (batch).front ().file.value ().status != file_status::failed
      || fs::exists (folder))
    return 11;
  batch.create_directories = true;
  std::stop_source canceled;
  canceled.request_stop ();
  if (run_batch (batch, canceled.get_token ()).front ().file
      || fs::exists (folder))
    return 12;
  if (run_batch (batch).front ().file.value ().content != plain.content
      || run_batch (batch).front ().file.value ().status
             != file_status::skipped)
    return 13;

  render_options view{ { 0, 0, 5, 3 } };
  view.display = display_targets{ white, twice };
  const auto request = capture_request (sdr, resources, view);
  const auto frame = make_frame (
      *request, evaluate_photo (request, decode_original (*sdr, resources)));
  if (frame.delivery != white || frame.display.value ().proof != twice
      || deliver_file (job (sdr, jpeg, u8, "proof.jpg")).content
             != plain.content)
    return 14;
}
