/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "catalog/keywords.h"
#include "fixture.h"
#include "ir/edit_codec.h"
#include "ops/crop/settings.h"
#include "ops/rawprepare/settings.h"
#include "runtime/photo.h"
#include "session/edit_action.h"
#include "session/prepare_import.h"
#include "session/session_store.h"
#include "tests/unit/support/edits.h"
#include "tests/unit/support/profile.h"

using namespace dt;
using cases::check;
using cases::framed_sensor;

static bool
_has_crop (const edit &root)
{
  return std::ranges::any_of (root.stack, [] (const instance &item)
                                { return item.params.is<crop_settings> (); });
}

static void
_aspects (const std::filesystem::path &path)
{
  constexpr pixel_rect active{ 3, 1, 87, 81 };
  const auto canon = [&] (const char *value, int exif = 1)
    {
      return framed_sensor (path,
                            { { "Exif.Image.Make", "Canon" },
                              { "Exif.Canon.AspectInfo", value } },
                            exif);
    };
  const auto olympus = [&] (const char *value)
    {
      return framed_sensor (path,
                            { { "Exif.Image.Make", "OLYMPUS IMAGING CORP." },
                              { "Exif.OlympusIp.AspectRatio", value } });
    };
  const auto expect
      = [&] (const decoded_image &original, proportion ratio, pixel_rect area)
    {
      const auto root = initial_edit (original);
      check (original.facts.active == active);
      check (original.metadata.at ("exif_crop") == "1");
      const auto &step = cases::step<crop_settings> (*root);
      const auto crop = step.params.as<crop_settings> ();
      check (step.enabled && crop.aspect == crop_aspect::fixed
             && crop.ratio == ratio);
      check (crop.area (photo_frame (original).bounds) == area);
      check (photo_bounds (*root, original)
             == pixel_rect{ 0, 0, area.width, area.height });
      check (!cases::step<rawprepare_settings> (*root)
                  .params.as<rawprepare_settings> ()
                  .borders);
    };

  // the maker note describes the JPEG. fit to the 87 by 81 active samples
  expect (canon ("1 70 70 9 0"), { 1, 1 }, { 3, 0, 81, 81 });
  expect (canon ("2 80 60 0 3"), { 4, 3 }, { 1, 9, 84, 63 });
  expect (canon ("7 80 45 0 10"), { 16, 9 }, { 3, 18, 80, 45 });
  expect (canon ("12 74 40 0 13"), { 185, 100 }, { 0, 17, 87, 47 });
  for (int exif : { 5, 6, 7, 8 })
    expect (canon ("7 80 45 0 10", exif), { 9, 16 }, { 18, 3, 45, 80 });
  expect (olympus ("2 1"), { 3, 2 }, { 0, 11, 87, 58 });
  expect (olympus ("3 1"), { 16, 9 }, { 3, 18, 80, 45 });
  expect (olympus ("4 1"), { 1, 1 }, { 3, 0, 81, 81 });

  for (const auto &image :
       { framed_sensor (path, {}), canon ("1 70 70 0 0"),
         canon ("0 70 70 1 0"), canon ("7 80 45 0"), canon ("3 70 70 1 0"),
         olympus ("3 0"), olympus ("1 1"), olympus ("2") })
    check (!image.metadata.contains ("exif_crop")
           && !_has_crop (*initial_edit (image)));

  auto facts = canon ("1 70 70 9 0").facts;
  const auto &crop = operation ("crop");
  facts.active = { 3, 1, 81, 81 };
  check (!crop.initial (facts));
  facts.full = facts.active = { 0, 0, 1000, 996 };
  check (!crop.initial (facts));
  facts.active.height = 995;
  check (crop.initial (facts).has_value ());
}

static void
_user_crop (const std::filesystem::path &path)
{
  constexpr auto key = "Exif.Image.DefaultUserCrop";
  cases::write_bayer (path, true);
  cases::write_frame (
      path, { { key, "1/8 0/1 7/8 1/1" },
              { "Exif.SubImage1.DefaultUserCrop", "0/1 1/4 1/1 3/4" } });
  const auto with_preview
      = decode_source (present (pinned_source::read (path)));
  check (with_preview.facts.user_crop == crop_box{ .25f, 0, .75f, 1 });
  for (const auto *value :
       { "0/1 0/1 1/1 1/1", "0/1 0/1 1/20 1/1", "0/1 1/2 1/1 1/4",
         "0/1 1/4 1/1 2/1", "0/0 1/4 1/1 1/1", "1/4 1/2 1/1" })
    {
      const auto image = framed_sensor (path, { { key, value } });
      check (!image.metadata.contains ("exif_crop")
             && !_has_crop (*initial_edit (image)));
    }

  const auto image
      = framed_sensor (path,
                       { { "Exif.Image.Make", "Canon" },
                         { "Exif.Canon.AspectInfo", "1 70 70 9 0" },
                         { key, "1/4 1/8 3/4 1/2" } },
                       6);
  check (image.facts.camera_aspect == proportion{ 1, 1 });
  const auto root = initial_edit (image);
  const auto &crop = cases::step<crop_settings> (*root);
  check (!crop.enabled
         && crop.params.as<crop_settings> ()
                == crop_settings{ .125f, .25f, .5f, .75f });
  check (photo_bounds (*root, image) == pixel_rect{ 0, 0, 81, 87 });

  edit_events events;
  edit_session session (root);
  edit_actions actions (session, events);
  check (
      actions.send (session.id (),
                    orient_photo{ { 99 }, ops::orientation::right, 6, true })
      == action_result::changed);
  const auto &turned = cases::step<crop_settings> (*session.current ());
  check (!turned.enabled
         && turned.params.as<crop_settings> ()
                == crop_settings{ .25f, .125f, .75f, .5f });
  check (actions.send (session.id (), set_enabled{ crop.id, true })
         == action_result::changed);
  check (photo_bounds (*session.current (), image)
         == pixel_rect{ 0, 0, 43, 31 });
  check (*decode_edit (encode_edit (session.current ()))
         == *session.current ());
}

static void
_rgb (const std::filesystem::path &path)
{
  cases::write_chart (path, 6);
  cases::write_frame (path, { { "Exif.Image.Make", "Canon" },
                              { "Exif.Canon.AspectInfo", "1 3 3 1 0" } });
  const auto photo = prepare_import (path);
  const auto source = imported_geometry (photo.metadata, input_kind::rgb);
  check (photo.metadata.at ("width") == "3"
         && photo.metadata.at ("height") == "3");
  check (source.bounds == pixel_rect{ 0, 0, 3, 5 } && source.orientation == 6);
}

static void
_history (const cases::profile &paths)
{
  const auto path = paths.output / "history.dng";
  const auto original
      = framed_sensor (path, { { "Exif.Image.Make", "Canon" },
                               { "Exif.Canon.AspectInfo", "7 80 45 0 10" } });
  catalog_store store (paths.database);
  edit_events events;
  const auto versions
      = import_photos (store, events, std::array{ prepare_import (path) });
  check (internal_tags (store, versions).at ("darktable|mode|exif-crop") == 1);
  check (selected_tags (store, versions).empty ());
  const auto id = versions.front ();
  auto doc = document_session::open (store, id);
  auto &session = doc.editor;
  edit_actions actions (session, events);
  const auto before = session.current ();
  check (actions.send (session.id (),
                       orient_photo{ { 99 }, ops::orientation::left, 1, true })
         == action_result::changed);
  const auto turned = session.current ();
  check (cases::step<crop_settings> (*turned).params.as<crop_settings> ().ratio
         == proportion{ 9, 16 });
  check (photo_bounds (*turned, original) == pixel_rect{ 0, 0, 45, 80 });
  check (actions.send (session.id (), undo{}) == action_result::changed
         && session.current () == before);
  check (actions.send (session.id (), redo{}) == action_result::changed
         && session.current () == turned);
  check (doc.save (store, events)
         && *read_document (store, id).root == *turned);

  // older saves can have an explicit crop or no crop on the same original
  auto saved = *before;
  cases::step<crop_settings> (saved).params
      = crop_settings{ .25f, 0, .75f, 1 };
  for (const auto size : { 43, 87 })
    {
      check (session.apply (cases::valid (saved)) == edit_result::changed);
      check (doc.save (store, events));
      const auto loaded = read_document (store, id);
      const auto decoded = decode_original (*loaded.root, loaded.resources);
      check (*loaded.root == saved
             && photo_bounds (*loaded.root, decoded)
                    == pixel_rect{ 0, 0, size, 81 });
      std::erase_if (saved.stack, [] (const instance &item)
                       { return item.params.is<crop_settings> (); });
    }
}

static void
_camera (const std::filesystem::path &path)
{
  const auto file = present (pinned_source::read (path));
  const auto original = decode_source (file);
  check (!_has_crop (*initial_edit (original)));
  auto bytes = std::vector (file.bytes ().begin (), file.bytes ().end ());
  // mire1.cr2 has a single little-endian Canon AspectInfo of 0 3888 2592 0 0
  constexpr std::array<std::uint8_t, 20> tag{
    0, 0, 0, 0, 48, 15, 0, 0, 32, 10
  };
  const auto found = std::ranges::search (bytes, tag);
  check (!found.empty ());
  constexpr std::array<std::uint8_t, 20> square{ 1, 0,  0,  0, 32, 10,  0,
                                                 0, 32, 10, 0, 0,  136, 2 };
  std::ranges::copy (square, found.begin ());
  const auto image = decode_source (pinned_source (bytes));
  check (image.facts.active == original.facts.active
         && image.facts.full == original.facts.full
         && image.facts.cfa == original.facts.cfa
         && image.facts.black == original.facts.black);
  const auto root = initial_edit (image);
  const auto side = original.facts.active.height;
  check (photo_bounds (*root, image) == pixel_rect{ 0, 0, side, side });
}

int
main (int argc, char **argv)
{
  const cases::profile paths;
  if (argc == 2)
    _camera (argv[1]);
  else
    {
      const auto path = paths.output / "crop.dng";
      _aspects (path);
      _user_crop (path);
      _rgb (paths.output / "portrait.tif");
      _history (paths);
    }
}
