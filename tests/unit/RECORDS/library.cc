/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "catalog/activity.h"
#include "catalog/photo_groups.h"
#include "catalog/portable.h"
#include "catalog/retention.h"
#include "ops/exposure/settings.h"
#include "session/prepare_import.h"
#include "session/session_store.h"
#include "tests/unit/INPUT/fixtures.h"
#include "tests/unit/RECORDS/state.h"
#include "tests/unit/support/edits.h"

#include <cstdio>
#include <exiv2/exiv2.hpp>
#include <jpeglib.h>
#include <locale.h>

using namespace dt;
using cases::check;
namespace fs = std::filesystem;

static void
_jpeg (const fs::path &path, int shade)
{
  auto *file = fopen (path.c_str (), "wb");
  check (file);
  jpeg_compress_struct image{};
  jpeg_error_mgr errors;
  image.err = jpeg_std_error (&errors);
  jpeg_create_compress (&image);
  jpeg_stdio_dest (&image, file);
  image.image_width = 16;
  image.image_height = 8;
  image.input_components = 3;
  image.in_color_space = JCS_RGB;
  jpeg_set_defaults (&image);
  jpeg_start_compress (&image, true);
  std::array<JSAMPLE, 48> row;
  row.fill (shade);
  for (auto *line = row.data (); image.next_scanline < image.image_height;)
    jpeg_write_scanlines (&image, &line, 1);
  jpeg_finish_compress (&image);
  jpeg_destroy_compress (&image);
  fclose (file);
}

static void
_exif (const fs::path &path,
       std::initializer_list<std::pair<const char *, const char *>> tags)
{
  auto file = Exiv2::ImageFactory::open (path.string ());
  file->readMetadata ();
  for (const auto &[key, value] : tags)
    file->exifData ()[key].setValue (value);
  file->writeMetadata ();
}

static metadata_fields
_camera (const fs::path &path)
{
  return read_camera (pinned_source::read (path)->bytes ());
}

static void
_camera_facts (const fs::path &path)
{
  _jpeg (path, 9);
  check (_camera (path).empty ());
  _exif (path, { { "Exif.Image.Make", "Maker  " },
                 { "Exif.Image.Model", "M 1" },
                 { "Exif.Photo.ExposureTime", "10/1250" },
                 { "Exif.Photo.FNumber", "28/10" },
                 { "Exif.Photo.ISOSpeedRatings", "400" },
                 { "Exif.Photo.FocalLength", "35/1" },
                 { "Exif.Photo.FocalLengthIn35mmFilm", "70" },
                 { "Exif.Photo.ExposureBiasValue", "-2/3" },
                 { "Exif.Photo.LensModel", "NIKKOR Z 35mm" },
                 { "Exif.Photo.Flash", "0" },
                 { "Exif.Photo.WhiteBalance", "1" },
                 { "Exif.Photo.ExposureProgram", "3" },
                 { "Exif.Photo.MeteringMode", "5" },
                 { "Exif.Photo.SubjectDistance", "5/2" },
                 { "Exif.Image.Artist", "someone" },
                 { "Exif.Image.Copyright", "\xa9 me" } });
  const metadata_fields expected{ { "make", "Maker" },
                                  { "model", "M 1" },
                                  { "exposure", "0.008" },
                                  { "aperture", "2.8" },
                                  { "iso", "400" },
                                  { "focal_length", "35" },
                                  { "crop_factor", "2" },
                                  { "exposure_bias", "-0.6666667" },
                                  { "lens", "Nikkor Z 35mm" },
                                  { "flash", "No flash" },
                                  { "flash_fired", "0" },
                                  { "white_balance", "Manual" },
                                  { "exposure_program", "Aperture priority" },
                                  { "metering_mode", "Multi-segment" },
                                  { "focus_distance", "2.5" },
                                  { "artist", "someone" },
                                  { "copyright", "\u00a9 me" } };
  for (const char *name : { "C", "de_DE.UTF-8" })
    {
      // a decimal comma and translated mode names, where this locale is
      // installed
      setlocale (LC_ALL, name);
      check (_camera (path) == expected);
    }
  setlocale (LC_ALL, "C");
  _exif (path, { { "Exif.Photo.Flash", "25" } });
  check (_camera (path).at ("flash_fired") == "1");

  // APEX values, the diagonal of a 24 x 16 mm sensor, and codes without a name
  _jpeg (path, 10);
  _exif (path, { { "Exif.Photo.ShutterSpeedValue", "5/1" },
                 { "Exif.Photo.ApertureValue", "4/1" },
                 { "Exif.Photo.PixelXDimension", "6000" },
                 { "Exif.Photo.PixelYDimension", "4000" },
                 { "Exif.Photo.FocalPlaneXResolution", "2500/1" },
                 { "Exif.Photo.FocalPlaneYResolution", "2500/1" },
                 { "Exif.Photo.FocalPlaneResolutionUnit", "3" },
                 { "Exif.Photo.MeteringMode", "77" },
                 { "Exif.Photo.ExposureProgram", "0" } });
  check (_camera (path)
         == metadata_fields{ { "exposure", "0.03125" },
                             { "aperture", "4" },
                             { "crop_factor", "1.5" } });
}

static void
_rules ()
{
  const metadata_fields facts{ { "model", "X-T3" },
                               { "iso", "400" },
                               { "exposure", "0.008" },
                               { "kind", "raw" },
                               { "lens", "a_b" } };
  const std::vector<std::vector<fact_condition>> hold{
    {},
    { { "model", "x-t*" },
      { "iso", {}, 400, 400 },
      { "exposure", {}, {}, .008 } },
    { { "kind", "standard" }, { "kind", "raw" }, { "iso", {}, 100 } },
    { { "lens", "*_*" } },
    { { "model", "*-*3" } }
  };
  const std::vector<std::vector<fact_condition>> fail{
    { { "model", "x-t*" }, { "iso", {}, 401 } },
    { { "iso", {}, {}, 399 } },
    { { "kind", "standard" }, { "kind", "hdr" }, { "iso", {}, 100 } },
    { { "aperture", {}, 0 } },
    { { "flash", "*" } },
    { { "model", "*_*" } },
    { { "model", "X-T" } },
    { { "model", {}, 0, 9 } }
  };
  for (const auto &rule : hold)
    check (matches (rule, facts));
  for (const auto &rule : fail)
    check (!matches (rule, facts));
}

struct leftovers
{
  version_id raw;
  revision_id start, last;
  facts_change dropped;
};

static leftovers
_library (const cases::profile &paths, edit_events &events)
{
  catalog_store store (paths.database), reader (paths.database);
  const auto folder = paths.home / "roll", other = paths.home / "other";
  fs::create_directory (folder);
  fs::create_directory (other);
  const auto place
      = [&] (version_id id) { return read_place (reader, id).value (); };

  // `_` is a character like any other, and only the folder and the stem decide
  _jpeg (folder / "IMG_0001.JPG", 20);
  _jpeg (folder / "IMGA0001.JPG", 30);
  _jpeg (folder / "IMG_0001.1.JPG", 40);
  _jpeg (other / "IMG_0001.JPG", 50);
  cases::write_bayer (folder / "IMG_0001.dng", false, { 60, 64, 64, 64 });
  cases::write_bayer (folder / "IMGA0001.dng", false, { 61, 64, 64, 64 });
  _exif (folder / "IMG_0001.dng",
         { { "Exif.Photo.DateTimeOriginal", "2020:08:09 10:00:03" },
           { "Exif.GPSInfo.GPSLatitudeRef", "N" },
           { "Exif.GPSInfo.GPSLatitude", "10/1 0/1 0/1" },
           { "Exif.GPSInfo.GPSLongitudeRef", "E" },
           { "Exif.GPSInfo.GPSLongitude", "20/1 0/1 0/1" },
           { "Exif.Photo.ISOSpeedRatings", "200" } });
  std::vector<photo_import> batch;
  for (const auto &file :
       { folder / "IMG_0001.JPG", folder / "IMGA0001.dng",
         folder / "IMG_0001.dng", folder / "IMGA0001.JPG",
         folder / "IMG_0001.1.JPG", other / "IMG_0001.JPG" })
    batch.push_back (prepare_import (file));
  batch[2].initial = { .rating = 3,
                       .tags = { { "trip", true } },
                       .metadata = { { "title", "typed" } } };
  const auto ids = import_photos (store, events, batch);
  const auto raw = ids[2];
  check (place (ids[0]) == place (raw) && place (raw).leader == raw);
  check (place (ids[1]) == place (ids[3]) && place (ids[1]).leader == ids[1]
         && place (ids[1]).group != place (raw).group);
  check (place (ids[4]).leader == ids[4] && place (ids[5]).leader == ids[5]);
  cases::check_groups (reader);

  // what the user typed is a fact of the photograph, and import is not a
  // change
  const auto facts = read_facts (reader, raw);
  check (facts.rating == 3 && facts.tags.contains ("trip")
         && facts.metadata.at ("title") == "typed");
  const auto source = find_version (reader, raw)->source;
  const auto camera = read_metadata (reader, source);
  check (!camera.contains ("title") && camera.at ("kind") == "raw"
         && camera.at ("monochrome") == "0" && camera.at ("iso") == "200"
         && camera.at ("gps") == "10,20"
         && camera.at ("model") == "test camera");
  check (read_metadata (reader, find_version (reader, ids[0])->source)
             .at ("width")
         == "16");
  auto activity = read_activity (reader, raw);
  check (activity.imported && !activity.changed && !activity.edited
         && !activity.exported && !activity.printed);

  // the camera's word and the correction stay apart when the file is read
  // again
  const auto corrected = change_facts (
      store, events, std::array{ raw },
      { .metadata = { { "capture_time", "2020-08-09T12:00:03" },
                      { "gps", "1,2" },
                      { "iso", "" },
                      { "lens", "old lens" } } });
  auto fresh = prepare_import (folder / "IMG_0001.dng");
  check (refresh_photos (store, events, { &fresh, 1 }).empty ());
  fresh.metadata["iso"] = "250";
  fresh.metadata["gps"] = "11,21";
  const auto refreshed = refresh_photos (store, events, { &fresh, 1 });
  check (refreshed.sources.size () == 1
         && read_metadata (reader, source).at ("gps") == "11,21");
  check (read_metadata (reader, source).at ("capture_time")
         == "2020-08-09T10:00:03");
  auto now = effective_metadata (reader, raw);
  check (now.at ("gps") == "1,2"
         && now.at ("capture_time") == "2020-08-09T12:00:03"
         && !now.contains ("iso") && now.at ("lens") == "old lens"
         && now.at ("title") == "typed" && now.at ("model") == "test camera");
  check (undo_facts (store, events, refreshed)
         && undo_facts (store, events, corrected));
  now = effective_metadata (reader, raw);
  check (now.at ("gps") == "10,20" && now.at ("iso") == "200"
         && !now.contains ("lens"));
  auto stranger = prepare_import (paths.home / "camera.jpg");
  check (cases::rejected (
      [&] { refresh_photos (store, events, { &stranger, 1 }); }));

  // importing again neither splits the group nor describes the photograph
  // again
  change_facts (store, events, std::array{ raw }, { .rating = 1 });
  ungroup_versions (store, events, std::array{ ids[0] });
  const auto before = cases::library_state (reader);
  check (import_photos (store, events, batch) == ids
         && cases::library_state (reader) == before);

  // edits, and the way back to the first one
  const auto start = *find_version (reader, raw)->head;
  const auto save = [&] (version_id id)
    {
      auto document = document_session::open (store, id);
      auto image = *document.editor.current ();
      auto &params = cases::step<exposure_settings> (image).params;
      auto light = params.as<exposure_settings> ();
      light.ev += .125f;
      params = light;
      document.editor.apply (cases::valid (image));
      check (document.save (store, events));
      return *document.version ().head;
    };
  save (raw);
  activity = read_activity (reader, raw);
  check (activity.edited && activity.changed >= activity.imported);
  const auto plain
      = duplicate_versions (store, events, std::array{ raw }, false)
            .places.begin ()
            ->first;
  check (find_version (reader, plain)->head == start
         && !read_activity (reader, plain).edited
         && !read_activity (reader, plain).changed
         && place (plain).group == place (raw).group);
  record_delivery (store, events, std::array{ raw }, delivery::exported);
  check (read_activity (reader, raw).exported
         && !read_activity (reader, plain).exported);

  // a computed original names its inputs
  stranger.inputs = { { source, "denoise 0.5" },
                      { find_version (reader, ids[1])->source, "shift 1" } };
  const auto merged = import_photos (store, events, { &stranger, 1 }).front ();
  check (derived_from (reader, stranger.defaults->source) == stranger.inputs
         && derived_from (reader, source).empty ());

  // a portable copy describes the photograph. what this catalog knows wins
  define_tags (
      store, events,
      std::array{ tag_definition{ "trip", false, true, { "journey" } } });
  export_portable (paths.output / "copy", store, raw,
                   portable_originals::embed);
  {
    catalog_store empty (paths.output / "empty.db");
    define_tags (empty, events, std::array{ tag_definition{ "coast" } });
    const auto sent = import_portable (empty, events, paths.output / "copy");
    check (read_facts (empty, sent.version) == read_facts (reader, raw)
           && list_tags (empty).size () == 2);
    check (list_tags (empty)[1].tag
           == tag_definition{ "trip", false, true, { "journey" } });
    check (read_metadata (empty, source) == read_metadata (reader, source));
    delete_tags (empty, events, std::array{ std::string ("trip") });
    define_tags (empty, events, std::array{ tag_definition{ "trip" } });
    const auto second = import_portable (empty, events, paths.output / "copy");
    check (second.version != sent.version
           && list_tags (empty)[1].tag == tag_definition{ "trip" });
  }

  // a path can be used again after its photograph was removed
  check (missing_originals (reader).empty ());
  fs::remove (other / "IMG_0001.JPG");
  auto missing = missing_originals (reader);
  check (missing.size () == 1 && missing[0].path == other / "IMG_0001.JPG"
         && missing[0].folder);
  _jpeg (other / "IMG_0001.JPG", 60);
  const auto replaced = prepare_import (other / "IMG_0001.JPG");
  check (cases::rejected (
      [&] { import_photos (store, events, { &replaced, 1 }); }));
  const auto gone = remove_versions (store, events, std::array{ ids[5] });
  check (import_photos (store, events, { &replaced, 1 }).front () != ids[5]);
  check (undo_facts (store, events, gone));
  fs::remove_all (other);
  missing = missing_originals (reader);
  check (missing.size () == 2 && !missing[0].folder && !missing[1].folder);

  // automatic saving leaves the first edit and the last one
  for (int i = 0; i < 50; ++i)
    save (raw);
  const auto last = *find_version (reader, raw)->head;
  return { raw, start, last,
           remove_versions (store, events, std::array{ ids[0], merged }) };
}

static void
_maintenance (const cases::profile &paths, edit_events &events,
              const leftovers &work)
{
  const auto &[raw, start, last, dropped] = work;
  retained_work live;
  live.keep (dropped);
  auto freed = collect_unreachable (paths.database, live);
  check (freed.revisions == 50 && freed.versions == 0);
  {
    catalog_store store (paths.database);
    check (find_version (store, raw)->head == last
           && load_revision (store, start).root->source
                  == find_version (store, raw)->source
           && read_activity (store, raw).edited);
    check (undo_facts (store, events, dropped));
    check (undo_facts (store, events, inverse (dropped)));
  }
  // a session that crashed while delivering one of the removed photographs
  {
    catalog_store store (paths.database);
    catalog_write tx (store);
    statement (
        tx,
        "INSERT INTO handoffs SELECT 'crashed','printer',x'00',head,'pending' "
        "FROM versions WHERE id=?",
        dropped.places.begin ()->first.value)
        .run ();
    tx.commit ();
  }
  const auto originals = [&]
    {
      auto store = catalog_store::read_only (paths.database);
      statement counts (store, "SELECT (SELECT count(*) FROM sources)||' "
                               "'||(SELECT count(*) FROM locations)");
      counts.step ();
      return counts.text (0);
    };
  const auto known = originals ();
  freed = collect_unreachable (paths.database, {});
  check (freed.revisions == 1 && freed.versions == 2 && originals () == known);
  {
    catalog_store store (paths.database);
    check (statement (store, "SELECT 1 FROM handoffs JOIN revisions ON "
                             "revision=id WHERE key='crashed'")
               .step ());
    catalog_write tx (store);
    statement (tx, "DELETE FROM handoffs WHERE key='crashed'").run ();
    tx.commit ();
  }
  freed = collect_unreachable (paths.database, {});
  check (freed.revisions == 1 && freed.versions == 0);
  // the usual start has nothing to do and does not write
  const auto settled = pinned_source::read (paths.database)->id ();
  freed = collect_unreachable (paths.database, {});
  check (freed.revisions == 0 && freed.versions == 0
         && pinned_source::read (paths.database)->id () == settled);
  check (fs::exists (paths.home / "roll" / "IMG_0001.JPG")
         && fs::exists (paths.home / "camera.jpg"));
  catalog_store store (paths.database);
  check (!undo_facts (store, events, dropped)
         && load_revision (store, last).root->source
                == find_version (store, raw)->source);
  cases::check_groups (store);
}

int
main ()
{
  const cases::profile paths;
  edit_events events;
  _camera_facts (paths.home / "camera.jpg");
  _rules ();
  _maintenance (paths, events, _library (paths, events));
}
