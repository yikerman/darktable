/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "catalog/edit_presets.h"
#include "ops/ashift/settings.h"
#include "ops/crop/settings.h"
#include "ops/demosaic/settings.h"
#include "ops/lens/settings.h"
#include "ops/rawprepare/settings.h"
#include "runtime/photo.h"
#include "session/edit_switch.h"
#include "session/jobs/library_jobs.hpp"
#include "session/prepare_import.h"
#include "tests/unit/AUTOMATE/fixture.h"
#include "tests/unit/support/edits.h"

#include <fstream>
#include <thread>

using namespace dt;
using namespace dt::cases;
using namespace dt::ops;

namespace
{
constexpr instance_id crop{ 1 }, warp{ 2 };

ashift_settings
_turn (float shift = 2)
{
  return { .rotation = 90, .lensshift_v = shift, .cl = .1f, .cr = .95f };
}

photo_import
_photo (const std::filesystem::path &path, int width)
{
  std::ofstream file (path, std::ios::binary);
  file << "P6\n"
       << width << " 900\n255\n"
       << std::string (width * 900 * 3, 'X');
  file.close ();
  return prepare_import (path);
}

decoded_image
_open (edit_switch &images, version_id version)
{
  images.request (version);
  for (;;)
    {
      if (auto opened = images.poll_open ())
        return std::move (*opened);
      std::this_thread::sleep_for (std::chrono::milliseconds (1));
    }
}

void
_limits ()
{
  const pixel_rect native{ 0, 0, 16, 16 };
  const auto neutral = solve_ashift ({}, { 0, 0, 1, 1 });
  check (neutral && !*neutral);
  const auto exact = ashift_settings{ .cr = .25f, .cb = .25f };
  check (present (resolve_ashift (exact, native)).output
         == output_area{ 0, 0, 4, 4 });
  const input_facts facts{};
  operation_frame reduced{
    .bounds = { 0, 0, 4, 4 }, .scale = .25, .facts = &facts, .native = native
  };
  check (present (sampled_ashift (exact, reduced)).output
         == output_area{ 0, 0, 1, 1 });
  for (const auto &p :
       { ashift_settings{ .cr = .2f }, ashift_settings{ .cb = .2f } })
    {
      const auto solution = solve_ashift (p, native);
      check (!solution
             && std::string_view (solution.error ()).contains ("4 by 4"));
    }
}

void
_sensor ()
{
  const metadata_fields raw{
    { "full_width", "1640" },    { "full_height", "920" },
    { "active_x", "20" },        { "active_y", "10" },
    { "active_width", "1600" },  { "active_height", "900" },
    { "exif_orientation", "1" }, { "fuji_rotation_pos", "0" }
  };
  edit image{};
  image.input.kind = input_kind::bayer;
  image.stack = { { { 1 }, rawprepare_settings{} },
                  { { 2 }, demosaic_settings{} },
                  { { 3 }, _turn () } };
  const auto frame = imported_geometry (raw, image.input.kind);
  check (!check_frame (valid (image), frame));
  image.stack[0].params
      = rawprepare_settings{ .borders = std::array{ 20, 10, 720, 10 } };
  check (check_frame (valid (image), frame).has_value ());
  image.stack[0].params = rawprepare_settings{};
  auto turned = raw;
  turned["exif_orientation"] = "6";
  const auto rotated = imported_geometry (turned, image.input.kind);
  check (!check_frame (valid (image), rotated));
  image.stack.back ().params = _turn (1.1f);
  check (check_frame (valid (image), rotated).has_value ());
  auto prior = _turn ();
  prior.original_axes = false;
  image.stack.back ().params = prior;
  check (check_frame (valid (image), rotated).has_value ());
  image.stack.back ().enabled = false;
  check (check_frame (valid (image), frame).has_value ());
}

void
_lens ()
{
  input_facts facts{ .decoder = image_decoder::tiff,
                     .full = { 0, 0, 65, 49 },
                     .active = { 0, 0, 65, 49 } };
  facts.correction = dng_lens{ .warp = { { 1, 0, 0, 0 } } };
  const operation_frame native{ tag<space::input> (facts.full), 1, &facts };
  const pinned_source source (std::array<std::uint8_t, 1>{ 23 });
  revision_resources available;
  available.originals.emplace (source.id (), source);
  edit image{};
  image.source = source.id ();
  image.stack
      = { { { 1 },
            lens_settings{ .method = lens_method::metadata, .scale_md = 2 } },
          { warp, ashift_settings{ .cl = .25f, .cr = .75f } } };
  const render_options reduced{ .region = { 0, 0, 1, 1 },
                                .grid = { .5 },
                                .purpose = render_purpose::export_file,
                                .resize_early = true };
  const auto request = capture_request (valid (image), available, reduced);
  const auto plan
      = prepare_render (request, [&] (const edit &) { return native; });
  const auto &steps = plan.stages.back ().steps;
  // the half sample corner moves around (16.25, 12.25). the 65 by 49
  // native frame still begins at the same place, even on a 33 by 25 grid
  const auto corner = steps.front ().change.reverse ({ -.5, -.5 });
  check (std::hypot (corner.x - 7.875, corner.y - 5.875) < 1e-6);
  check (steps.back ().frame.native_offset == pixel_point{});
  const auto mapped = [&]
    {
      return edit_projection (image, warp, native, reduced).reverse ({ 2, 2 });
    };
  const auto with = mapped ();
  image.stack.front ().enabled = false;
  check (with == mapped ());
  image.stack.front ().enabled = true;
  image.stack.front ().opacity = .5f;
  check (!validate_order (image));
}

void
_actions (bound_image &photo)
{
  auto &session = photo.document.editor;
  auto &actions = photo.actions;
  const auto send = [&] (edit_command c)
    { return actions.send (session.id (), std::move (c)); };
  using enum action_result;
  // y reaches -350 after rotation, crossing -900/(exp(2)-1).
  // a square input rotates in place and avoids this singularity
  std::string reason;
  session.rejected_frame = [&] (const char *r) { reason = r; };
  const auto start = session.accepted ();
  check (send (add_instance{ { warp, _turn () } }) == rejected,
         "admitted a projective pole");
  check (session.accepted () == start && session.untouched ());
  check (reason.contains ("infinity"));
  session.rejected_frame = {};
  check (
      send (add_instance{ { crop, crop_settings{ .right = 900.f / 1600 } } })
      == changed);
  check (send (add_instance{ { warp, _turn () } }) == changed);
  const auto cropped = session.accepted ();
  check (send (set_enabled{ crop, false }) == rejected);
  check (send (delete_instance{ crop }) == rejected);
  check (send (reorder{ warp, crop }) == rejected);
  check (session.accepted () == cropped && session.revisions ().size () == 3);
  check (send (undo{}) == changed);
  check (send (undo{}) == changed);
  check (send (add_instance{ { warp, _turn () } }) == rejected);
  check (send (redo{}) == changed && send (redo{}) == changed);
  check (session.accepted () == cropped);
  const auto drag = actions.begin (session.id (), crop).value ();
  check (send (replace_settings{ crop, crop_settings{ .right = .58f }, drag })
         == changed);
  const auto current = session.current ();
  check (send (replace_settings{ crop, crop_settings{}, drag }) == rejected);
  check (session.current () == current && session.accepted () == cropped);
  check (send (end_drag{ drag, true }) == changed
         && session.current () == cropped);
  check (send (replace_settings{ warp, _turn (1.1f) }) == changed);
  check (send (delete_instance{ crop }) == changed);
  const auto valid = session.accepted ();
  check (send (replace_settings{ warp, _turn () }) == rejected);
  check (session.current () == valid);
}

void
_rotate (catalog_store &store, edit_events &events, version_id wide)
{
  const auto id = duplicate_version (store, events, wide);
  const auto version = *find_version (store, id);
  const auto base = load_owned_revision (store, *version.head);
  auto image = *base.root;
  image.stack
      = { { { 1 }, flip_settings{ orientation::right } }, { warp, _turn () } };
  const auto saved
      = save_revision (store, events, version, valid (image), base.resources)
            .value ();
  bool refused = false;
  try
    {
      rotate_photos (store, events, std::array{ *find_version (store, id) },
                     orientation::left);
    }
  catch (const std::invalid_argument &e)
    {
      refused = std::string_view (e.what ()).contains ("infinity");
    }
  check (refused && find_version (store, id)->head == saved);
}

void
_prior_sensor (const profile &files)
{
  catalog_store store (files.home / "sensor.db");
  edit_events events;
  work_queue workers{ 1 };
  automation::command_service service (store, events, workers);
  edit_switch images (store, events, workers, [] {});
  // the 4 by 6 sensor has a 3 by 5 active area after orientation.
  // a quarter turn stays too small, but both spans at 45 degrees exceed 4
  const auto raw = files.output / "prior.dng";
  write_bayer (raw);
  auto bayer = prepare_import (raw);
  bayer.metadata.erase ("active_x");
  const auto sensor_id = import_photos (store, events, { &bayer, 1 }).front ();
  const auto rotate = [&] (double angle)
    {
      return service.run (
          "change_edit",
          { { "image", sensor_id.value },
            { "changes",
              list{ record{
                  { "operation", "ashift" },
                  { "fields", record{ { "rotation", angle } } } } } } });
    };
  const auto small = rotate (90);
  check (small.status == outcome::invalid && small.message.contains ("4 by 4"),
         small.message);
  done (rotate (45));
  _open (images, sensor_id);
  check (requires_frame (images.current ()->document.editor.current ()));
}

void
_prior (const profile &files)
{
  catalog_store store (files.home / "prior.db");
  edit_events events;
  work_queue workers{ 1 };
  std::optional<automation::live_document> live;
  automation::command_service service (
      store, events, workers, { .live = [&] (version_id) { return live; } });
  const auto path = files.output / "prior.tif";
  write_flat (path, .5f, 64);
  auto photo = prepare_import (path);
  photo.metadata.erase ("exif_orientation");
  const auto id = import_photos (store, events, { &photo, 1 }).front ();
  const auto saved = [&] { return *find_version (store, id)->head; };
  const auto original = saved ();
  const record turn{
    { "image", id.value },
    { "changes",
      list{ record{ { "operation", "ashift" },
                    { "fields", record{ { "rotation", 90. },
                                        { "lensshift_v", 2. } } } } } }
  };
  const record lift{ { "image", id.value },
                     { "changes",
                       list{ record{ { "operation", "exposure" } } } } };
  done (service.run ("change_edit", turn));
  const auto rotated = saved ();
  check (rotated != original);
  check (read_metadata (store, photo.defaults->source) == photo.metadata);

  const auto offline = files.output / "away.tif";
  std::filesystem::rename (path, offline);
  const auto refused = service.run ("change_edit", lift);
  check (refused.status == outcome::invalid
             && refused.message.contains ("refresh EXIF"),
         refused.message);
  check (saved () == rotated);
  std::filesystem::rename (offline, path);
  done (service.run ("change_edit", lift));
  check (saved () != rotated);
  edit_switch images (store, events, workers, [] {});
  _open (images, id);
  check (images.current ()->document.editor.current ()->stack.size () == 2);
  check (load_owned_revision (store, rotated).root->stack.size () == 1);

  // a photograph can open or be edited elsewhere while the worker decodes
  std::optional<reply> pending;
  const auto before_open = saved ();
  service.submit ("change_edit", lift, [&] (const auto &r) { pending = r; });
  check (!pending);
  live.emplace (images.current ()->document, images.current ()->actions);
  while (service.poll ())
    std::this_thread::yield ();
  check (pending && pending->status == outcome::conflict
         && saved () == before_open);
  live.reset ();
  pending.reset ();
  service.submit ("change_edit", lift, [&] (const auto &r) { pending = r; });
  std::optional<reply> unchanged;
  service.submit ("change_edit",
                  { { "image", id.value }, { "changes", list{} } },
                  [&] (const auto &r) { unchanged = r; });
  check (!pending && !unchanged);
  const auto winner
      = save_revision (store, events, *find_version (store, id),
                       photo.defaults, images.current ()->document.resources)
            .value ();
  while (service.poll ())
    std::this_thread::yield ();
  check (pending && pending->status == outcome::conflict
         && saved () == winner);
  check (unchanged && unchanged->status == outcome::conflict);

  save_style (store, "turn",
              fragment (*load_owned_revision (store, rotated).root));
  auto wide = _photo (files.output / "prior.ppm", 1600);
  wide.metadata.erase ("width");
  const auto other = import_photos (store, events, { &wide, 1 }).front ();
  const auto prior = *find_version (store, other);
  const auto result = done (service.run (
      "apply_style",
      { { "name", "turn" }, { "images", list{ id.value, other.value } } }));
  const auto &refusals = at (result.body, "refused");
  check (refusals.as<list> ()->size () == 1
         && integer (at (at (refusals, 0), "id")) == other.value
         && text (at (at (refusals, 0), "reason")).contains ("infinity"));
  check (saved () != winner
         && find_version (store, other)->head == prior.head);
  auto faulty = *wide.defaults;
  faulty.stack = { { warp, _turn () } };
  const auto old
      = save_revision (store, events, prior, valid (faulty),
                       load_owned_revision (store, *prior.head).resources)
            .value ();
  done (service.run (
      "change_edit",
      { { "image", other.value },
        { "changes", list{ record{ { "instance", warp.value },
                                   { "fields", record{ { "lensshift_v",
                                                         .2 } } } } } } }));
  _open (images, other);
  check (*load_owned_revision (store, old).root == faulty);
  const auto repaired = images.current ()->document.editor.accepted ();
  check (repaired->stack.front ().params.as<ashift_settings> ().lensshift_v
         == .2f);

  save_preset (store, "turn", { _turn (), { "rotation", "lensshift_v" } }, {},
               { .automatic = true });
  done (service.run ("reset_history", { { "images", list{ id.value } } }));
  _open (images, id);
  const auto reset = images.current ()->document.editor.accepted ();
  check (reset->stack.size () == 1
         && reset->stack.front ().params.as<ashift_settings> ().rotation
                == 90);
  check (read_metadata (store, photo.defaults->source) == photo.metadata);
}

void
_catalog (catalog_store &store, edit_events &events, work_queue &workers,
          version_id wide, version_id square,
          const std::filesystem::path &path)
{
  const auto first = *find_version (store, wide);
  const auto second = *find_version (store, square);
  const auto before = load_owned_revision (store, *first.head);
  auto bad = *before.root;
  bad.stack = { { warp, _turn () } };
  const edit_style style{ fragment (bad), {} };
  const std::array targets{ first, second };
  // user metadata may describe an output size instead of the original
  change_facts (store, events, { &wide, 1 },
                { .metadata = { { "width", "900" } } });
  check (effective_metadata (store, wide).at ("width") == "900");
  const auto offline = path.parent_path () / "offline.ppm";
  std::filesystem::rename (path, offline);
  auto changed = apply_style (store, events, targets, style).value ();
  check (changed.updates.size () == 1
         && changed.updates.front ().before.id == square);
  check (changed.refused.size () == 1
         && changed.refused.front ().target.id == wide);
  check (explain (changed.refused.front ().reason).contains ("infinity"));
  check (find_version (store, wide)->head == first.head);
  check (undo_style (store, events, changed));

  automation::command_service service (store, events, workers);
  const auto reply = service.run (
      "change_edit",
      { { "image", wide.value },
        { "changes",
          list{ record{ { "operation", "exposure" } },
                record{ { "operation", "ashift" },
                        { "fields", record{ { "rotation", 90. },
                                            { "lensshift_v", 2. } } } } } } });
  check (reply.status == outcome::invalid
             && reply.message.contains ("infinity"),
         reply.message);
  check (find_version (store, wide)->head == first.head);

  std::filesystem::rename (offline, path);
  save_style (store, "turn", style.fragment);
  const auto overwrite
      = done (service.run ("apply_style", { { "images", list{ wide.value } },
                                            { "name", "turn" },
                                            { "overwrite", true } }));
  check (at (overwrite.body, "refused").as<list> ()->size () == 1);
  check (find_version (store, wide)->head == first.head);

  save_preset (store, "turn", { _turn (), { "rotation", "lensshift_v" } }, {},
               { .automatic = true });
  bool refused = false;
  try
    {
      apply_defaults (store, before.root, read_metadata (store, first.source));
    }
  catch (const std::invalid_argument &e)
    {
      refused = std::string_view (e.what ()).contains ("infinity");
    }
  check (refused);

  // model a saved edit admitted before the original was available
  const auto saved
      = save_revision (store, events, first, valid (bad), before.resources)
            .value ();
  edit_switch images (store, events, workers, [] {});
  const auto source = _open (images, square);
  const auto kept = images.current ();
  bool rejected = false;
  try
    {
      _open (images, wide);
    }
  catch (const std::invalid_argument &error)
    {
      rejected = std::string_view (error.what ()).contains ("infinity");
    }
  check (rejected && images.current () == kept);
  check (find_version (store, wide)->head == saved);
  done (
      service.run ("change_edit",
                   { { "image", wide.value },
                     { "changes", list{ record{ { "instance", warp.value },
                                                { "enabled", false } } } } }));
  check (find_version (store, wide)->head != saved);
  check (*load_owned_revision (store, saved).root == bad);
  _open (images, wide);
  check (images.current ()->document.version ().id == wide);
  bad.stack.front ().enabled = false;
  check (*images.current ()->document.editor.accepted () == bad);
}
}

int
main ()
{
  profile files;
  _limits ();
  _lens ();
  _sensor ();
  _prior_sensor (files);
  _prior (files);
  catalog_store store (files.database);
  edit_events events;
  work_queue workers{ 2 };
  const std::array photos{ _photo (files.output / "wide.ppm", 1600),
                           _photo (files.output / "square.ppm", 900) };
  const auto ids = import_photos (store, events, photos);
  {
    edit_switch images (store, events, workers, [] {});
    const auto original = _open (images, ids[0]);
    _actions (*images.current ());
  }
  _rotate (store, events, ids[0]);
  _catalog (store, events, workers, ids[0], ids[1], photos[0].location);
}
