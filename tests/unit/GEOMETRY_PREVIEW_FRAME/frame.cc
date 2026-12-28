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
  operation_frame reduced{ .bounds = { 0, 0, 4, 4 },
                           .scale = .25,
                           .native = native };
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
  check (
      check_frame (valid (image), imported_geometry (turned, image.input.kind))
          .has_value ());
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
