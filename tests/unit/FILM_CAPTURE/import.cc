/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ops/watermark/settings.h"
#include "runtime/photo.h"
#include "session/jobs/film_jobs.hpp"
#include "session/thumbnail.h"
#include "tests/unit/AUTOMATE/fixture.h"
#include "tests/unit/OP_spektrafilm/fixture.h"
#include "tests/unit/support/edits.h"
#include "tests/unit/support/operations.h"

#include <bit>

using namespace dt;
using namespace dt::cases;
using film = ops::spektrafilm_settings;
namespace fs = std::filesystem;

static const instance &
_film (const valid_edit &root)
{
  const auto &item = step<film> (*root);
  check (item.enabled);
  return item;
}

// compare the imported pipeline to applying the chosen pack explicitly to
// the result of the camera steps, before any desktop panel can run
static void
_output (const document_data &doc, const std::optional<pinned_asset> &pack)
{
  const auto &step = _film (doc.root);
  const auto photo = decode_original (*doc.root, doc.resources);
  const auto bounds = photo_bounds (*doc.root, photo);
  const auto evaluate = [&] (const valid_edit &root)
    {
      auto request = capture_request (root, doc.resources, { bounds });
      return evaluate_photo (request, photo).pixels;
    };
  const auto input = evaluate (checked (remove_instance (*doc.root, step.id)));
  const auto result = evaluate (doc.root);
  auto expected = input;
  if (pack)
    {
      check (step.params == operation_values (film{ .pack = pack->id () }));
      check (doc.resources.assets.at (pack->id ()) == *pack);
      const std::map assets{ std::pair{ pack->id (), *pack } };
      auto context = cases::context_of (input, bounds, doc.root->working);
      context.source = doc.root->source;
      context.assets = &assets;
      expected
          = run_operation (
                input, present (bind_operation (film{ .pack = pack->id () })),
                context, backend::cpu, memory_budget (128u << 20))
                .pixels;
    }
  else
    check (!step.params.as<film> ().pack && doc.resources.assets.empty ());
  bool changed = false;
  for (int y = bounds.y; y < bounds.y + bounds.height; ++y)
    for (int x = bounds.x; x < bounds.x + bounds.width; ++x)
      for (int c = 0; c < 4; ++c)
        {
          check (std::abs (result (x, y, c) - expected (x, y, c)) < 1e-6f);
          changed |= std::abs (result (x, y, c) - input (x, y, c)) > .01f;
        }
  check (changed == pack.has_value ());
}

static void
_activation (catalog_store &store, edit_events &events, const fs::path &source,
             const pinned_asset &pack)
{
  const auto directory = source.parent_path ();
  std::vector<fs::path> copies;
  for (const auto *base : { "live.tif", "closed.tif", "concurrent.tif" })
    fs::copy_file (source, copies.emplace_back (directory / base));
  const auto prepared = prepare_imports (copies, {}, {}, {}, &store);
  const auto ids = import_photos (store, events, prepared.photos);
  check (ids.size () == 3);
  auto live = document_session::open (store, ids[0]);
  edit_actions actions (live.editor, events);
  live.own (pack);
  actions.film_pack = ops::film::installation{ pack, true };
  work_queue workers;
  automation::command_service commands (
      store, events, workers,
      { .live = [&] (version_id id) -> std::optional<automation::live_document>
          {
            if (id == ids[0])
              return automation::live_document{ live, actions };
            return {};
          } });
  const auto request = [] (version_id id)
    {
      return record{
        { "image", id.value },
        { "changes",
          list{ record{ { "operation", film::name },
                        { "fields", record{ { "exposure_ev", 1 } } } } } }
      };
    };
  done (commands.run ("change_edit", request (ids[0])));
  done (commands.run ("change_edit", request (ids[1])));
  const auto closed = read_document (store, ids[1]);
  check (live.editor.revisions ().size () == 2
         && *live.editor.current () == *closed.root);
  check (_film (closed.root).params
             == operation_values (film{ .pack = pack.id (), .exposure_ev = 1 })
         && closed.resources.assets.at (pack.id ()) == pack);

  std::optional<reply> result;
  commands.submit ("change_edit", request (ids[2]),
                   [&] (const reply &r) { result = r; });
  check (!result);
  auto newer = document_session::open (store, ids[2]);
  newer.editor.apply (checked (insert_default (
      *newer.editor.current (), { { 5 }, exposure_settings{ 1 } })));
  check (newer.save (store, events));
  while (!result)
    commands.poll ();
  check (result->status == outcome::conflict
         && *read_document (store, ids[2]).root == *newer.editor.current ());
}

int
main ()
{
  profile paths;
  headless ();
  catalog_store store (paths.database);
  edit_events events;
  const auto raw = paths.output / "first.dng",
             next = paths.output / "second.dng",
             rgb = paths.output / "chart.tif";
  write_bayer (raw);
  write_bayer (next, true);
  write_chart (rgb);
  const auto dir = paths.home / "data" / "darktable" / "spektrafilm";
  write_film (dir);
  const auto manual = ops::film::pin (dir);
  const auto other = dir / "packs" / "feed0022";
  write_film (other);
  {
    std::fstream header (other / "pack.json");
    std::string line;
    std::getline (header, line);
    header.clear ();
    header.seekp (line.find ("feed0001"));
    header << "feed0022";
  }
  std::ofstream (other / ".published") << "feed0022";
  const auto alternate = ops::film::pin (other, true);
  import_assets unused{ &store };
  prepare_import (read_import_file (raw), {}, {}, &unused);
  check (!unused.searched);

  set_workflow (store, pixel_workflow::spektrafilm);
  auto batch = prepare_imports ({ raw, rgb, next }, {}, {}, {}, &store);
  check (batch.failures.empty () && batch.photos.size () == 3);
  const auto assets = [&] (int index) -> const auto &
    {
      return std::get<initial_recipe> (batch.photos[index].prepared)
          .resources.assets;
    };
  check (assets (0).at (manual.id ()) == manual && assets (1).empty ()
         && assets (0).at (manual.id ()).bytes ().data ()
                == assets (2).at (manual.id ()).bytes ().data ());
  const auto listing
      = list_imports (store, paths.output, {}, {}, std::array{ raw });
  const auto thumb
      = import_thumbnail (store, listing.files.at (0), 96,
                          bind_target ({ DT_COLORSPACE_LIN_REC709, "",
                                         DT_INTENT_PERCEPTUAL, 0, 203 }),
                          {}, {});
  check (_film (*thumb->root).params.as<film> ().pack == manual.id ());
  set_output (batch.photos.at (2), DT_COLORSPACE_LIN_REC2020);
  std::ofstream (dir / "pack.json") << "replaced";
  set_workflow (store, pixel_workflow::sigmoid);
  const auto ids = import_photos (store, events, batch.photos);
  const auto imported = read_document (store, ids.at (0));
  check (**thumb->root == *imported.root);
  check (read_document (store, ids.at (1)).root->stack.empty ());
  for (const auto *name : { "exposure", "channelmixerrgb" })
    check (std::ranges::any_of (
        imported.root->stack, [name] (const instance &op)
          { return op.enabled && op.params.name == name; }));
  for (const auto *name : { "sigmoid", "agx", "filmicrgb" })
    check (std::ranges::none_of (
        imported.root->stack, [name] (const instance &op)
          { return op.enabled && op.params.name == name; }));
  _output (imported, manual);
  check (read_document (store, ids[2]).root->output.type
         == DT_COLORSPACE_LIN_REC2020);

  work_queue workers (1);
  automation::command_service service (store, events, workers);
  const auto add = [&] (const char *name)
    {
      const auto path = paths.output / name;
      write_bayer (path);
      const auto imported = done (service.run (
          "import_images", { { "paths", list{ path.string () } } }));
      return version_id{ integer (at (at (imported.body, "images"), 0)) };
    };
  const auto reset = [&] (version_id id)
    {
      done (service.run ("reset_history", { { "images", list{ id.value } } }));
    };
  write_film (dir);
  set_workflow (store, pixel_workflow::spektrafilm, false, "feed0022");
  _activation (store, events, rgb, alternate);
  const auto id = add ("command.dng");
  _output (read_document (store, id), alternate);
  set_workflow (store, pixel_workflow::spektrafilm);
  reset (id);
  _output (read_document (store, id), manual);

  fs::remove_all (dir);
  const auto empty = add ("empty.dng");
  _output (read_document (store, empty), {});
  _output (read_document (store, ids[2]), manual);
  write_film (dir);
  std::ofstream (dir / "profiles" / "paper.json") << "invalid";
  _output (read_document (store, add ("invalid.dng")), {});
  _output (read_document (store, empty), {});

  write_film (dir);
  const auto paper = dir / "profiles" / "paper.json";
  std::ifstream profile (paper);
  std::string line;
  std::getline (profile, line);
  profile.close ();
  const auto start = line.find ('[', line.find ("\"log_exposure\"")) + 1;
  line.erase (start, line.find (',', start) - start + 1);
  std::ofstream (paper) << line;
  _output (read_document (store, add ("incomplete.dng")), {});
  fs::remove (paper);
  const auto scan = add ("scan.dng");
  _output (read_document (store, scan), {});
  const auto stock = ops::film::pin (dir);
  const auto target = _film (read_document (store, scan).root).id;
  done (service.run (
      "change_edit",
      { { "image", scan.value },
        { "changes", list{ record{ { "operation", film::name },
                                   { "instance", target.value },
                                   { "fields", record{ { "scan_film",
                                                         true } } } } } } }));
  const auto scanned = read_document (store, scan);
  check (_film (scanned.root).params
         == operation_values (film{ .pack = stock.id (), .scan_film = true }));
  check (scanned.resources.assets.at (stock.id ()) == stock);
  reset (scan);
  _output (read_document (store, scan), {});

  write_film (dir);
  revision_resources resources;
  resources.assets.emplace (alternate.id (), alternate);
  const film slide{ .pack = alternate.id (),
                    .film = "slide",
                    .scan_film = true };
  save_preset (store, "slide", { slide, { "film", "scan_film", "pack" } },
               resources, { .automatic = true });
  const auto pinned = read_document (store, add ("preset.dng"));
  check (_film (pinned.root).params == operation_values (slide)
         && pinned.resources.assets == resources.assets);
  import_assets chosen{ &store };
  prepare_import (read_import_file (raw), {}, {}, &chosen);
  check (!chosen.searched);

  const auto jpeg = paths.output / "auto.jpg";
  done (service.run ("export_images", { { "images", list{ ids[1].value } },
                                        { "out_path", jpeg.string () } }));
  set_workflow (store, pixel_workflow::sigmoid);
  const recipe_options standard{ .automatic = true,
                                 .rank = 5,
                                 .conditions = { { "kind", "standard" } } };
  save_preset (store, "bright film",
               { .values = film{ .exposure_ev = 1.5f },
                 .keys = { "exposure_ev" },
                 .edited_name = "warm" },
               {}, standard);
  constexpr std::string_view svg
      = R"(<svg xmlns="http://www.w3.org/2000/svg" width="3" height="4"/>)";
  const pinned_asset mark (
      { std::bit_cast<const std::uint8_t *> (svg.data ()), svg.size () });
  revision_resources artwork;
  artwork.assets.emplace (mark.id (), mark);
  save_preset (store, "label",
               { ops::watermark_settings{ .filename = "test.svg",
                                          .artwork = mark.id () },
                 { "filename", "artwork" } },
               artwork, standard);
  const auto copies = paths.output / "copies";
  auto prepared
      = prepare_imports ({ jpeg }, { .copy_to = copies }, {}, {}, &store);
  check (prepared.photos.at (0).location == copies / "auto.jpg");
  const auto &recipe
      = std::get<initial_recipe> (prepared.photos.at (0).prepared);
  const auto &label = step<ops::watermark_settings> (*recipe.root);
  check (_film (recipe.root).name == "warm" && _film (recipe.root).name_edited
         && label.name == "label" && !label.name_edited);
  set_preset_naming (store, false);
  check (remove_style (store, "bright film", film::name));
  check (remove_style (store, "label", ops::watermark_settings::name));
  const auto color = import_photos (store, events, prepared.photos).at (0);
  check (version_location (store, color) == copies / "auto.jpg");
  const auto exposed = read_document (store, color);
  check (*exposed.root == *recipe.root);
  check (
      _film (exposed.root).params
      == operation_values (film{ .pack = manual.id (), .exposure_ev = 1.5f }));
  check (exposed.resources.assets.at (mark.id ()) == mark
         && exposed.resources.assets.at (manual.id ()) == manual);
  save_preset (store, "off", { film{}, { "film" }, false }, {}, standard);
  reset (color);
  const auto disabled = read_document (store, color);
  check (!step<film> (*disabled.root).enabled
         && disabled.resources.assets.empty ());
}
