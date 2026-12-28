/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "codecs/input.h"
#include "session/jobs/export_batch.h"
#include "session/jobs/film_jobs.hpp"
#include "tests/unit/INPUT/fixtures.h"
#include "tests/unit/support/profile.h"

#include <fstream>

using namespace dt;
namespace fs = std::filesystem;

int
main ()
{
  cases::profile paths;
  const auto card = paths.home / "card", copies = paths.home / "copies";
  fs::create_directories (card / "sub");
  fs::create_directory (copies);
  cases::write_chart (card / "sub" / "image.tif", 6);
  std::ofstream (card / "raw.jpg") << "excluded";
  std::ofstream (card / "other.txt") << "unsupported";
  const import_options defaults{
    DT_COLORSPACE_LIN_REC709, { { "artist", "initial" } }, true, true, copies
  };
  std::stop_source cancel;
  cancel.request_stop ();
  try
    {
      prepare_imports ({ card }, defaults, cancel.get_token ());
      return 1;
    }
  catch (const job_canceled &)
    {
    }
  if (!fs::is_empty (copies))
    return 2;

  const auto batch = prepare_imports ({ card }, defaults, {});
  const auto original = copies / "image.tif";
  if (batch.photos.size () != 1 || batch.failures.size () != 1
      || batch.photos.front ().location != original)
    return 3;
  const auto source = pinned_source::read (original).value ();
  if (source.id () != pinned_source::read (card / "sub" / "image.tif")->id ())
    return 4;
  auto again = prepare_imports ({ card / "sub" / "image.tif" }, defaults, {});
  if (again.photos.size () != 1 || !again.failures.empty ()
      || again.photos.front ().location != original)
    return 5;
  if (pinned_source::read (original)->id () != source.id ())
    return 6;

  catalog_store store (paths.database);
  edit_events events;
  auto ids = import_photos (store, events, batch.photos);
  const auto item = read_item (store, ids.front ());
  const auto sibling = duplicate_version (store, events, item.version.id);
  browse_session browse;
  browse.refresh (store, { .group_sources = true });
  if (browse.size () != 1 || browse.position (sibling)
      || browse.filename (sibling) != "image.tif")
    return 14;
  original_bindings sources;
  const auto document = load_revision (store, *item.version.head, sources);
  if (document.root->output.type != defaults.output
      || item.facts.metadata.at ("artist") != "initial")
    return 7;

  const auto a = paths.output / "first.tif", b = paths.output / "other.tif",
             c = paths.output / "last.tif";
  photo_export photo{ ids.front (), document.root, document.resources, { a } };
  photo_batch frozen{ { photo, photo }, {} };
  try
    {
      run_batch (frozen);
      return 8;
    }
  catch (const std::invalid_argument &)
    {
    }
  if (fs::exists (a))
    return 9;
  frozen.items[1].output.path = b;
  frozen.delivery.profile
      = bind_target ({ DT_COLORSPACE_FILE, "", DT_INTENT_PERCEPTUAL, 0, 203 },
                     builtin_icc (DT_COLORSPACE_ADOBERGB));
  frozen.delivery.max_width = 2;
  frozen.items.front ().output.metadata["title"] = "capture";
  std::promise<void> release;
  work_queue queue;
  auto job = queue.submit (
      [frozen, &release] (std::stop_token stop)
        {
          release.get_future ().wait ();
          return run_batch (frozen, stop);
        });
  const auto icc = frozen.delivery.profile->profile->id ();
  frozen.delivery.depth = precision::u8;
  frozen.delivery.profile.reset ();
  frozen.items.front ().output.metadata.clear ();
  fs::remove (original);
  release.set_value ();
  auto sibling_document
      = load_revision (store, *find_version (store, sibling)->head, sources);
  if (sources.size () != 1
      || !sibling_document.resources.originals.at (source.id ())
      || load_revision (store, *item.version.head)
             .resources.originals.at (source.id ()))
    return 15;
  const auto result = job->get ();
  if (result.size () != 2 || result[0].file->status != file_status::delivered
      || result[1].file->status != file_status::delivered)
    return 10;
  {
    std::unique_ptr<TIFF, decltype (&TIFFClose)> file (
        TIFFOpen (a.c_str (), "r"), TIFFClose);
    std::uint16_t bits;
    std::uint32_t width, height, size;
    const std::uint8_t *profile;
    const char *title;
    if (!file || !TIFFGetField (file.get (), TIFFTAG_IMAGEWIDTH, &width)
        || width != 2
        || !TIFFGetField (file.get (), TIFFTAG_IMAGELENGTH, &height)
        || height != 3
        || !TIFFGetField (file.get (), TIFFTAG_BITSPERSAMPLE, &bits)
        || bits != 16
        || !TIFFGetField (file.get (), TIFFTAG_DOCUMENTNAME, &title)
        || std::string_view (title) != "capture"
        || !TIFFGetField (file.get (), TIFFTAG_ICCPROFILE, &size, &profile)
        || pinned_asset ({ profile, size }).id () != icc)
      return 11;
  }

  frozen.items[0].resources.originals.at (document.root->source).reset ();
  frozen.items.push_back (photo);
  frozen.items[2].output.path = c;
  auto mixed = run_batch (frozen);
  if (mixed[0].file->status != file_status::failed
      || mixed[1].file->status != file_status::skipped
      || mixed[2].file->status != file_status::delivered)
    return 12;

  frozen.items = { photo, photo };
  frozen.items[0].output.path = paths.output / "sent.tif";
  frozen.items[1].output.path = paths.output / "not-sent.tif";
  std::stop_source during;
  auto partial = run_batch (frozen, during.get_token (),
                            [&] (const auto &, const auto &, auto)
                              {
                                during.request_stop ();
                                return handoff_status::delivered;
                              });
  if (partial[0].file->status != file_status::delivered || partial[1].file
      || fs::exists (partial[1].path))
    return 13;
}
