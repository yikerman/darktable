/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "catalog/variables.hpp"
#include "session/jobs/film_jobs.hpp"
#include "session/prepare_import.h"
#include "tests/unit/INPUT/fixtures.h"
#include "tests/unit/RECORDS/state.h"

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
      check (raw.initial.rating == (file.extension () == ".cr2" ? 1 : 0));
    }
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
}
