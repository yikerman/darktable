/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "catalog/local_copy.h"
#include "catalog/variables.hpp"
#include "core/work_queue.h"
#include "ops/exposure/settings.h"
#include "session/jobs/film_jobs.hpp"
#include "session/prepare_import.h"
#include "tests/unit/INPUT/fixtures.h"
#include "tests/unit/RECORDS/state.h"
#include "tests/unit/support/edits.h"

#include <chrono>
#include <exiv2/exiv2.hpp>
#include <fstream>

using namespace dt;
using cases::check;
namespace fs = std::filesystem;

static void
_jpeg (const fs::path &path, auto write)
{
  auto image
      = Exiv2::ImageFactory::create (Exiv2::ImageType::jpeg, path.string ());
  write (*image);
  image->writeMetadata ();
}

static void
_defaults (const cases::profile &paths)
{
  const auto a = paths.home / "plain.jpg", b = paths.home / "dated.jpg";
  _jpeg (a, [] (auto &) {});
  _jpeg (b,
         [] (auto &image)
           {
             image.exifData ()["Exif.Photo.DateTimeOriginal"]
                 = "2010:02:03 04:05:06";
             image.exifData ()["Exif.Image.Rating"] = 4;
             image.xmpData ()["Xmp.dc.subject"] = "travel";
             image.iptcData ()["Iptc.Application2.Keywords"] = "boat";
             image.exifData ()["Exif.Image.ImageDescription"] = "EXIF";
             image.exifData ()["Exif.Image.Artist"] = "camera";
             image.exifData ()["Exif.Image.Copyright"] = "private";
             image.iptcData ()["Iptc.Application2.Caption"] = "IPTC";
             image.iptcData ()["Iptc.Application2.Byline"] = "kay";
             image.xmpData ()["Xmp.dc.description"] = "XMP";
             image.xmpData ()["Xmp.xmp.Label"] = "Blue";
           });
  std::ofstream (a.string () + ".xmp")
      << R"(<x:xmpmeta xmlns:x="adobe:ns:meta/"><rdf:RDF xmlns:rdf="http://www.w3.org/1999/02/22-rdf-syntax-ns#"><rdf:Description xmlns:xmp="http://ns.adobe.com/xap/1.0/" xmp:Rating="5"/></rdf:RDF></x:xmpmeta>)";
  using namespace std::chrono;
  fs::last_write_time (a, file_clock::from_sys (sys_days (2020y / June / 7)
                                                + 9h + 11min + 13s + 999ms));
  fs::last_write_time (b, file_clock::from_sys (sys_days (2021y / May / 1)));
  catalog_store store (paths.database);
  edit_events events;
  auto ids = import_photos (
      store, events, std::array{ prepare_import (a), prepare_import (b) });
  const auto plain = read_item (store, ids[0]),
             dated = read_item (store, ids[1]);
  check (plain.facts.rating == 1 && !plain.facts.rejected);
  check (!plain.source_metadata.contains ("capture_time"));
  check (effective_metadata (store, ids[0]).at ("capture_time")
         == "2020-06-07T09:11:13Z");
  check (dated.source_metadata.at ("capture_time") == "2010-02-03T04:05:06");
  check (!dated.facts.metadata.contains ("capture_time")
         && dated.facts.rating == 4);
  check (dated.source_metadata.at ("creator") == "kay");
  check (dated.source_metadata.at ("rights") == "private");
  check (dated.source_metadata.at ("description") == "XMP");
  check (dated.facts.labels == std::set<int>{ 3 });
  check (dated.facts.tags == std::set<std::string>{ "boat", "travel" });
  check (expand_variables ("$(EXIF.DATE)", capture_variables (store, ids[0]),
                           variable_context::markup)
         == "2020:06:07 09:11:13");
  const auto days = count_values (store, {}, collection_property::day);
  check (days
         == collection_counts{ { "2010:02:03", 1 }, { "2020:06:07", 1 } });
  const auto sorted
      = collect (store, { .sort = browse_sort::capture_time }, decode_edit);
  check (sorted[0].id == ids[1] && sorted[1].id == ids[0]);
  const auto copy = duplicate_version (store, events, ids[0]);
  change_facts (store, events, ids, { .rating = 0 });
  fs::last_write_time (a, file_clock::now ());
  auto again = std::array{ prepare_import (a), prepare_import (b) };
  check (refresh_photos (store, events, again).empty ());
  check (import_photos (store, events, again) == ids);
  check (read_facts (store, copy) == plain.facts
         && read_facts (store, ids[0]).rating == 0
         && read_facts (store, ids[1]).rating == 0);
  check (read_facts (store, ids[0]).metadata == plain.facts.metadata
         && find_version (store, ids[0])->head == plain.version.head);
}

static void
_ratings (const cases::profile &paths)
{
  const auto source = paths.home / "rated.jpg",
             sensor = paths.home / "raw.dng";
  cases::write_bayer (sensor);
  check (prepare_import (sensor).initial.rating == 1);
  _jpeg (source,
         [] (auto &image)
           {
             image.exifData ()["Exif.Image.DateTime"] = "1999:01:01 12:00:00";
             image.exifData ()["Exif.Image.RatingPercent"] = 79;
           });
  auto photo = prepare_import (source);
  check (!photo.metadata.contains ("capture_time")
         && photo.initial.rating == 3);
  _jpeg (source,
         [] (auto &image) { image.exifData ()["Exif.Image.Rating"] = 0; });
  check (prepare_import (source).initial.rating == 0);
  _jpeg (source,
         [] (auto &image)
           {
             image.exifData ()["Exif.Image.Rating"] = 5;
             image.exifData ()["Exif.Photo.DateTimeOriginal"]
                 = "2000:11:25 03:05:07";
             auto &xmp = image.xmpData ();
             xmp["Xmp.xmp.Rating"] = "-1";
             xmp["Xmp.exif.DateTimeOriginal"] = "2001-11-25T03:05:07";
             xmp["Xmp.lr.hierarchicalSubject"] = "trip|sea";
             xmp["Xmp.dc.subject"] = "sea";
           });
  photo = prepare_import (source);
  check (photo.initial.rejected == true && photo.initial.rating == 0);
  check (photo.metadata.at ("capture_time") == "2001-11-25T03:05:07");
  check (photo.initial.tags.size () == 1
         && photo.initial.tags.at ("trip|sea"));
  auto batch = prepare_imports (
      { source, sensor }, { .rating = { .initial = 0, .ignore_exif = true } },
      {});
  check (batch.failures.empty () && batch.photos.size () == 2);
  check (batch.photos[0].initial.rating == 0
         && batch.photos[0].initial.rejected == false);
  check (batch.photos[1].initial.rating == 0);
  const auto plain = paths.home / "plain.jpg";
  batch = prepare_imports ({ plain, sensor, source },
                           { .rating = { .initial = 3 } }, {});
  check (batch.photos.size () == 3 && batch.photos[0].initial.rating == 3
         && batch.photos[1].initial.rating == 3
         && batch.photos[2].initial.rejected == true);
  _jpeg (source,
         [] (auto &image)
           {
             image.exifData ()["Exif.Photo.DateTimeOriginal"]
                 = "0000:00:00 00:00:00";
             image.xmpData ()["Xmp.dc.subject"] = "bad||tag";
             image.xmpData ()["Xmp.xmp.Rating"] = "99";
           });
  batch = prepare_imports ({ source, sensor }, {}, {});
  check (batch.photos.size () == 2 && batch.photos[0].initial.rating == 1
         && batch.photos[0].initial.tags.empty ());
  check (batch.photos[0].initial.metadata.contains ("capture_time"));
  catalog_store db (paths.database);
  edit_events events;
  check (import_photos (db, events, batch.photos).size () == 2);
}

static void
_camera (const cases::profile &paths, const fs::path &fixtures)
{
  for (auto name : { "mire1.cr2", "mire1-xtrans.raf" })
    {
      const auto file = paths.home / name;
      fs::copy_file (fixtures / name, file);
      const auto raw = prepare_import (file);
      check (raw.metadata.at ("kind") == "raw");
      const auto canon = file.extension () == ".cr2";
      check (raw.initial.rating == (canon ? 1 : 0));
      check (raw.metadata.at ("capture_time")
             == (canon ? "2007-09-11T13:53:33.18" : "2020-05-08T11:18:49"));
    }
}

static void
_copy (const cases::profile &paths)
{
  const auto card = paths.home / "camera", root = paths.output / "copies";
  fs::create_directory (card);
  const auto a = card / "a.jpg", b = card / "b.dng";
  _jpeg (a,
         [] (auto &image)
           {
             image.exifData ()["Exif.Photo.DateTimeOriginal"]
                 = "2013:03:10 10:20:30";
             image.xmpData ()["Xmp.dc.subject"] = "sea";
           });
  cases::write_bayer (b, true);
  using namespace std::chrono;
  fs::last_write_time (b, file_clock::from_sys (sys_days (2005y / April / 1)));
  fs::copy_file (a, card / "dup.jpg");
  std::ofstream (card / "a.jpg.xmp") << "sidecar";
  catalog_store store (paths.database);
  auto reader = catalog_store::read_only (paths.database);
  edit_events events;
  import_options settings{ .metadata = { { "title", "A & B" } },
                           .copy_to = root,
                           .tags = { "summer", "trip|lake" },
                           .new_only = true,
                           .jobcode = "voyage",
                           .subdirectory
                           = "$(YEAR)$(MONTH)$(DAY)_$(JOBCODE)/$(EXIF.YEAR)",
                           .filename
                           = "$(TITLE)-$(SEQUENCE).$(FILE_EXTENSION)  " };
  settings.environment.time = "2023-07-15T12:13:14+05:00";
  check (cases::rejected ([&] { prepare_imports ({ card }, settings, {}); }));
  const auto import
      = [&] { return prepare_imports ({ card }, settings, {}, {}, &reader); };
  save_preset (
      store, "camera", { exposure_settings{ 2 }, { "ev" } }, {},
      { .automatic = true, .conditions = { { "model", "test camera" } } });
  const auto files = import ();
  check (files.photos.size () == 2 && files.failures.empty ());
  const auto folder = root / "20230715_voyage";
  check (files.photos[0].location == folder / "2013" / "A & B-0001.jpg");
  check (files.photos[1].location == folder / "2005" / "A & B-0002.dng");
  check (pinned_source::read (files.photos[0].location)
         == pinned_source::read (a));
  check (pinned_source::read (files.photos[1].location)
         == pinned_source::read (b));
  save_preset (
      store, "changed", { exposure_settings{ 3 }, { "ev" } }, {},
      { .automatic = true, .conditions = { { "model", "test camera" } } },
      "camera");
  const auto ids = import_photos (store, events, files.photos);
  const auto first = *find_version (store, ids[1])->head;
  const auto initial = load_revision (store, first);
  check (cases::step<exposure_settings> (*initial.root)
             .params.as<exposure_settings> ()
             .ev
         == 2);
  check (import_photos (store, events, files.photos) == ids
         && find_version (store, ids[1])->head == first);
  const auto later = paths.output / "later.dng";
  fs::copy_file (b, later);
  const auto fresh = prepare_imports ({ later }, {}, {}, {}, &reader);
  const auto added = import_photos (store, events, fresh.photos).at (0);
  const auto revised
      = load_revision (store, *find_version (store, added)->head);
  check (added != ids[1]
         && cases::step<exposure_settings> (*revised.root)
                    .params.as<exposure_settings> ()
                    .ev
                == 3);
  check (read_facts (store, ids[0]).tags
         == std::set<std::string>{ "sea", "summer", "trip|lake" });
  check (read_facts (store, ids[0]).metadata.at ("title") == "A & B");
  check (effective_metadata (store, ids[1]).at ("capture_time")
         == "2005-04-01T00:00:00Z");
  fs::rename (a, card / "renamed.jpg");
  fs::rename (b, card / "renamed.raw");
  settings.copy_to = paths.output / "second";
  const auto known = card / "known.dat";
  std::ofstream (known) << "known but not decodable";
  import_source (store, events, known);
  const auto again = import ();
  check (again.photos.empty () && again.failures.empty ()
         && !fs::exists (settings.copy_to));
  const auto separate
      = prepare_imports ({ card / "dup.jpg" }, {}, {}, {}, &reader);
  const auto third = import_photos (store, events, separate.photos).front ();
  check (third != ids[0]
         && read_facts (store, third).tags == std::set<std::string>{ "sea" });
}

static void
_collisions (const cases::profile &paths)
{
  const auto card = paths.home / "disk", root = paths.output / "keep";
  fs::create_directories (card / "two");
  fs::create_directories (root);
  auto one = card / "roll.tif", two = card / "two" / "roll.tif";
  cases::write_chart (one);
  cases::write_chart (two, 3);
  auto original = root / "roll.tif";
  cases::write_chart (original, 5);
  const auto first = pinned_source::read (original);
  auto files = prepare_imports ({ one, two }, { .copy_to = root }, {});
  check (files.photos.size () == 2 && files.failures.empty ());
  check (first == pinned_source::read (original));
  check (pinned_source::read (root / "roll_01.tif")
         == pinned_source::read (one));
  check (pinned_source::read (root / "roll_02.tif")
         == pinned_source::read (two));
  catalog_store store (paths.database);
  edit_events events;
  const auto same = prepare_imports (
      { one, two }, { .copy_to = root, .new_only = true }, {}, {}, &store);
  check (same.photos.size () == 2
         && same.photos.front ().location == files.photos.front ().location);
  const auto ids = import_photos (store, events, same.photos);
  const auto old = read_item (store, ids[0]);
  const auto intent
      = plan_file_op (store, old.version.source, file_operation::copy,
                      same.photos[0].location, root / "reserved.tif");
  check (!can_import_at (store, intent.to, old.version.source)
         && !can_import_at (store, intent.from, old.version.source));
  check (recover_file_ops (store, events).empty ());
  check (can_import_at (store, intent.to, old.version.source));
  make_local_copy (store, events, old.version.source);
  const auto offline = source_locations (store, old.version.source).back ();
  check (offline.offline);
  const auto active = same.photos.front ().location;
  fs::copy_file (two, active, fs::copy_options::overwrite_existing);
  const auto changed = prepare_imports ({ active }, {}, {}, {}, &store);
  check (changed.photos.empty () && changed.failures.size () == 1);
  const auto fresh = prepare_imports (
      { active }, { .copy_to = root, .filename = "next$(CONFLICT).tif" }, {},
      {}, &store);
  check (fresh.photos.size () == 1
         && fresh.photos.front ().location == root / "next.tif");
  check (import_photos (store, events, fresh.photos).front () != ids[0]);
  fs::remove (active);
  auto next = prepare_imports (
      { original }, { .copy_to = root, .filename = "roll_01$(CONFLICT).tif" },
      {}, {}, &store);
  check (next.photos.size () == 1
         && next.photos.front ().location == root / "roll_0101.tif");
  check (!fs::exists (active));
  check (!can_import_at (store, offline.path, old.version.source));
  check (read_item (store, ids[0]).version.head == old.version.head);
  check (std::get<resolved_source> (resolve_source (store, old.version.source))
             .offline);
  check (recover_file_ops (store, events).empty ());
}

static void
_errors (const cases::profile &paths)
{
  const auto a = paths.home / "right.tif", b = paths.home / "bad.tif";
  cases::write_chart (a, 7);
  cases::write_chart (b, 8);
  const auto captured = read_import_file (a);
  fs::rename (a, paths.home / "gone.tif");
  check (prepare_import (captured).defaults->source == captured.source.id ());
  fs::rename (paths.home / "gone.tif", a);
  const auto root = paths.output / "bad";
  import_options settings{ .copy_to = root };
  for (auto pattern : { "$(FILE_NAME", "$(FILE_NAME[", "$(FILE_NAME/x)",
                        "../escape", "$(FILE_NAME/bad/x/y)", "" })
    {
      settings.filename = pattern;
      check (
          cases::rejected ([&] { prepare_imports ({ a, b }, settings, {}); }));
      check (!fs::exists (root));
    }
  settings.filename.reset ();
  settings.subdirectory = "../escape";
  check (cases::rejected ([&] { prepare_imports ({ a }, settings, {}); }));
  fs::create_directories (root);
  fs::create_directory_symlink (paths.home, root / "outside");
  settings.subdirectory = "outside";
  check (cases::rejected ([&] { prepare_imports ({ a }, settings, {}); }));
  settings.subdirectory = {};
  settings.filename = R"dt(\$(FILE_NAME)-$(SEQUENCE).tif)dt";
  auto partial
      = prepare_imports ({ a, b }, settings, {},
                         [&] (auto, auto)
                           {
                             if (fs::exists (root / "$(FILE_NAME)-0001.tif"))
                               fs::remove (b);
                           });
  check (partial.photos.size () == 1 && partial.failures.size () == 1);
  check (pinned_source::read (root / "$(FILE_NAME)-0001.tif")
         == pinned_source::read (a));
  check (!fs::exists (root / "$(FILE_NAME)-0002.tif"));
  cases::write_chart (b, 8);
  settings.filename = "$(SEQUENCE).tif";
  const auto changed = prepare_imports ({ a, b }, settings, {},
                                        [&] (auto done, auto total)
                                          {
                                            if (done * 2 == total)
                                              cases::write_chart (b, 1);
                                          });
  check (changed.photos.size () == 1 && changed.failures.size () == 1
         && !fs::exists (root / "0002.tif"));
  settings.filename = "cancel_$(SEQUENCE).tif";
  std::stop_source cancel;
  try
    {
      prepare_imports ({ a, b }, settings, cancel.get_token (),
                       [&] (auto, auto)
                         {
                           if (fs::exists (root / "cancel_0001.tif"))
                             cancel.request_stop ();
                         });
      check (false);
    }
  catch (const job_canceled &)
    {
    }
  check (pinned_source::read (root / "cancel_0001.tif")
             == pinned_source::read (a)
         && !fs::exists (root / "cancel_0002.tif"));
}

int
main (int argc, char **argv)
{
  cases::profile paths;
  if (argc == 2)
    {
      _camera (paths, argv[1]);
      return 0;
    }
  _defaults (paths);
  _ratings (paths);
  _copy (paths);
  _collisions (paths);
  _errors (paths);
}
