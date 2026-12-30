/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "session/jobs/film_jobs.hpp"
#include "tests/unit/RECORDS/state.h"
#include "tests/unit/support/edits.h"

#include <chrono>
#include <exiv2/exiv2.hpp>

using namespace dt;
using cases::check;
namespace fs = std::filesystem;

int
main ()
{
  cases::profile paths;
  const auto a = paths.home / "a.jpg", b = paths.home / "é $(JOBCODE).jpg";
  {
    auto image
        = Exiv2::ImageFactory::create (Exiv2::ImageType::jpeg, a.string ());
    auto &exif = image->exifData ();
    exif["Exif.Photo.DateTimeOriginal"] = "2010:02:03 04:05:06";
    exif["Exif.Image.Model"] = "kit $(ID)";
    exif["Exif.Image.Rating"] = 4;
    exif["Exif.GPSInfo.GPSLatitude"] = "48/1 0/1 0/1";
    exif["Exif.GPSInfo.GPSLatitudeRef"] = "N";
    exif["Exif.GPSInfo.GPSLongitude"] = "7/1 0/1 0/1";
    exif["Exif.GPSInfo.GPSLongitudeRef"] = "E";
    image->xmpData ()["Xmp.dc.title"] = "original title";
    image->xmpData ()["Xmp.dc.description"] = "private description";
    image->xmpData ()["Xmp.dc.subject"] = "travel";
    image->writeMetadata ();
  }
  Exiv2::ImageFactory::create (Exiv2::ImageType::jpeg, b.string ())
      ->writeMetadata ();
  using namespace std::chrono;
  fs::last_write_time (b, file_clock::from_sys (sys_days (2019y / May / 3)));
  const auto original = pinned_source::read (a).value ();
  const auto plain = pinned_source::read (b).value ();
  catalog_store store (paths.database);
  edit_events events;
  import_options options{
    .metadata
    = { { "creator", "© $(FILE_NAME) & <x>" }, { "description", "" } },
    .tags = { "coast|$(FILE_NAME)" },
    .jobcode = "field trip",
    .environment
    = { "2024-02-29T14:15:16Z", "Alex", "/private", "/photos", "/desktop" },
    .formulas
    = { { "title", "frame $(FILE_NAME)" },
        { "rights", "$(EXIF.MODEL)" },
        { "version_name", "$(ID)/$(IMAGE.ID[3])/$(IMAGE.ID.NEXT)" },
        { "notes", "$(JOBCODE) $(SEQUENCE) $(STARS) $(YEAR) $(USERNAME)" },
        { "publisher", "$(TITLE-x)/$(CREATOR-x)/$(DESCRIPTION-x)/$(TAGS-x)/"
                       "$(GPS.LOCATION-x)/$(HOME-x)" },
        { "Xmp.photoshop.Headline",
          "$(IMAGE.FILENAME) in $(FILE.FOLDER), $(EXIF.YEAR)" } }
  };
  const auto local
      = prepare_imports ({ a, paths.home / "missing.jpg" }, options, {});
  check (local.failures.size () == 1 && local.photos.size () == 1);
  const auto first = import_photos (store, events, local.photos).at (0);
  const auto saved = read_item (store, first);
  const auto &fields = saved.facts.metadata;
  check (fields.at ("title") == "frame a"
         && fields.at ("rights") == "kit $(ID)");
  check (fields.at ("version_name") == "1/001/2");
  check (fields.at ("creator") == "© $(FILE_NAME) & <x>");
  check (fields.at ("notes") == "import 0000 4 2024 Alex");
  check (fields.at ("publisher") == "x/x/x/x/x/x");
  check (fields.at ("Xmp.photoshop.Headline") == "a.jpg in ., 2010");
  check (saved.source_metadata.at ("title") == "original title"
         && saved.source_metadata.at ("description") == "private description"
         && saved.source_metadata.contains ("gps")
         && !effective_metadata (store, first).contains ("description"));
  check (saved.facts.tags
         == std::set<std::string>{ "coast|$(FILE_NAME)", "travel" });
  auto revision = load_owned_revision (store, *saved.version.head);
  auto edit = *revision.root;
  edit.output.type = DT_COLORSPACE_LIN_REC709;
  const auto changed = save_revision (store, events, saved.version,
                                      cases::valid (edit), revision.resources);
  check (changed && changed != saved.version.head);
  change_facts (store, events, std::array{ first },
                { .rating = 2, .metadata = { { "title", "edited" } } });
  const auto prior = read_facts (store, first);
  const auto again = prepare_imports ({ a, b }, options, {}, {}, &store);
  const auto ids = import_photos (store, events, again.photos);
  check (ids.size () == 2 && ids[0] == first);
  check (find_version (store, first)->head == changed
         && read_facts (store, first) == prior);
  const auto next = read_facts (store, ids[1]);
  check (next.metadata.at ("version_name") == "2/002/3");
  check (next.metadata.at ("Xmp.photoshop.Headline")
         == "é $(JOBCODE).jpg in ., 2019");
  check (next.metadata.at ("title") == "frame é $(JOBCODE)"
         && next.metadata.at ("rights") == "$(EXIF.MODEL)");
  options.copy_to = paths.output;
  options.filename = "$(TITLE-absent)_$(SEQUENCE).jpg";
  options.import_tags = false;
  options.formulas["notes"] = "$(EXIF.YEAR) $(JOBCODE) $(SEQUENCE)";
  const auto occupied = paths.output / "original title_0001.jpg";
  fs::copy_file (b, occupied);
  const auto copy = prepare_imports ({ a }, options, {}, {}, &store);
  const auto path = paths.output / "original title_0002.jpg";
  check (copy.failures.empty () && copy.photos.at (0).location == path);
  options.formulas.clear ();
  const auto id = import_photos (store, events, copy.photos).at (0);
  const auto final = read_facts (store, id);
  check (final.metadata.at ("title") == "frame original title_0002"
         && final.metadata.at ("notes") == "2010 import 0000"
         && final.tags == options.tags);
  check (pinned_source::read (occupied) == plain
         && pinned_source::read (path) == original
         && pinned_source::read (a) == original
         && pinned_source::read (b) == plain);
}
