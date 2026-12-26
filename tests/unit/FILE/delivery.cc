/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "codecs/input.h"
#include "ops/exposure/settings.h"
#include "session/edited_export.h"
#include "tests/unit/INPUT/fixtures.h"
#include "tests/unit/support/edits.h"
#include "tests/unit/support/profile.h"

#include <csignal>
#include <fstream>
#include <sys/resource.h>

using namespace dt;

static bool
_check (const std::filesystem::path &path, int bits, const char *title)
{
  std::unique_ptr<TIFF, decltype (&TIFFClose)> t (
      TIFFOpen (path.c_str (), "r"), TIFFClose);
  std::uint16_t depth = 0;
  std::uint32_t size = 0;
  void *profile;
  char *stored;
  return t && TIFFGetField (t.get (), TIFFTAG_BITSPERSAMPLE, &depth)
         && depth == bits
         && TIFFGetField (t.get (), TIFFTAG_ICCPROFILE, &size, &profile)
         && size > 128
         && TIFFGetField (t.get (), TIFFTAG_DOCUMENTNAME, &stored)
         && std::string_view (stored) == title;
}

int
main ()
{
  cases::profile paths;
  const auto original = paths.home / "source.tif";
  cases::write_chart (original);
  const auto source = pinned_source::read (original).value ();
  edit image{};
  image.working = DT_COLORSPACE_LIN_REC709;
  image.source = source.id ();
  image.output.type = DT_COLORSPACE_LIN_REC709;
  image.stack = { { instance_id{ 1 }, exposure_settings{ 1 } } };
  const auto value = cases::valid (image);
  revision_resources available;
  available.originals.emplace (source.id (), source);
  render_options options{ { 0, 0, 5, 3 } };
  const auto path = paths.output / "delivery.tif";
  const export_output output{ path,
                              export_format::tiff,
                              collision_policy::skip,
                              { { "title", "morning" } } };
  const auto job = pin_export (value, available, options, output);

  std::stop_source early;
  early.request_stop ();
  try
    {
      deliver_file (job, early.get_token ());
      return 1;
    }
  catch (const job_canceled &)
    {
    }
  if (std::filesystem::exists (path))
    return 2;

  work_queue queue;
  auto submitted = submit_export (
      queue, job, [] (const pinned_export &input, std::stop_token stop)
        { return deliver_file (input, stop); });
  const auto saved = submitted->get ();
  submitted->cancel ();
  if (saved.status != file_status::delivered || !saved.message.empty ()
      || !_check (path, 32, "morning")
      || submitted->status () != job_status::completed)
    return 3;
  if (deliver_file (job).status != file_status::skipped)
    return 4;
  const auto bytes = pinned_source::read (path).value ();
  const auto decoded
      = decode_source (bytes, decode_quality::full, DT_COLORSPACE_LIN_REC709);
  if (saved.content != bytes.id ()
      || decoded.facts.embedded_profile->id ()
             != linear_icc (value->working).id ())
    return 5;
  for (int i = 0; i < 15; ++i)
    for (int c = 0; c < 4; ++c)
      if (decoded.rgb () (i % 5, i / 5, c)
          != cases::chart[i][c] * (c == 3 ? 1.f : 2.f))
        return 6;

  const file_result uncertain{ file_status::unknown, saved.content };
  if (reconcile_file (path, uncertain).status != file_status::delivered)
    return 7;
  std::ofstream (path) << "another publication";
  if (reconcile_file (path, uncertain).status != file_status::unknown)
    return 8;
  if (reconcile_file (path, saved).status != file_status::delivered)
    return 9;

  auto replace = output;
  replace.collision = collision_policy::replace;
  const auto srgb
      = bind_target ({ DT_COLORSPACE_SRGB, "", DT_INTENT_PERCEPTUAL, 0, 203 });
  for (auto depth : { precision::u8, precision::u16 })
    {
      options.depth = depth;
      auto integer = pin_export (value, available, options, replace, srgb);
      if (deliver_file (integer).status != file_status::delivered
          || !_check (path, depth == precision::u8 ? 8 : 16, "morning"))
        return 10;
      auto packed
          = decode_source (*pinned_source::read (path), decode_quality::full,
                           DT_COLORSPACE_LIN_REC709);
      const auto &rgb = packed.rgb ();
      const float tolerance = depth == precision::u8 ? .005f : .0001f;
      if (std::abs (rgb (0, 0, 0) - .625f) > tolerance
          || std::abs (rgb (0, 0, 3) - .75f) > tolerance)
        return 11;
    }
  const auto previous = pinned_source::read (path)->id ();
  struct rlimit limit;
  if (getrlimit (RLIMIT_FSIZE, &limit))
    return 12;
  const struct rlimit full{ 1, limit.rlim_max };
  std::signal (SIGXFSZ, SIG_IGN);
  if (setrlimit (RLIMIT_FSIZE, &full))
    return 13;
  const auto failed
      = deliver_file (pin_export (value, available, options, replace));
  if (setrlimit (RLIMIT_FSIZE, &limit))
    return 14;
  if (failed.status != file_status::failed
      || pinned_source::read (path)->id () != previous)
    return 15;
  replace.path = original;
  if (deliver_file (pin_export (value, available, options, replace)).status
          != file_status::failed
      || pinned_source::read (original)->id () != source.id ())
    return 16;
  for (const auto &entry : std::filesystem::directory_iterator (paths.output))
    if (entry.path () != path)
      return 17;
}
