/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "catalog/activity.h"
#include "catalog/edit_presets.h"
#include "catalog/style_file.h"
#include "ops/exposure/settings.h"
#include "runtime/photo.h"
#include "session/jobs/film_jobs.hpp"
#include "tests/unit/AUTOMATE/fixture.h"
#include "tests/unit/RAW_LAYOUT/fixtures.h"
#include "tests/unit/support/edits.h"

#include <exiv2/exiv2.hpp>
#include <fstream>

using namespace dt;
using namespace dt::cases;
namespace fs = std::filesystem;

namespace
{
constexpr auto input = input_color_panel, output = output_color_panel;
const color_preset narrow{ { .working = DT_COLORSPACE_LIN_REC709 } };
const color_preset wide{ { .working = DT_COLORSPACE_PROPHOTO_RGB } };
const recipe_options automatic{ .automatic = true };

void
_selection (const profile &paths)
{
  catalog_store store (paths.output / "selection");
  auto rule
      = recipe_options{ "scanner", true, true, 7, { { "model", "A*" } } };
  save_color_preset (store, input, "old", narrow, rule);
  save_color_preset (store, input, "new", wide, rule);
  const metadata_fields facts{ { "model", "B" }, { "exif_model", "Alpha" } };
  check (matching_presets (store, input, { { "model", "B" } }).empty ());
  check (!apply_defaults (store, valid (), { { "model", "B" } }).automatic);
  check (automatic_color_preset (store, input, facts)->first == "new");
  ++rule.rank;
  save_color_preset (store, input, "winner", narrow, rule, "old");
  check (recipe_settings (store, input, "winner") == rule);
  save_color_preset (store, input, "later", wide, automatic);
  bool refused = false;
  try
    {
      save_color_preset (store, input, "new", narrow, rule, "winner");
    }
  catch (const catalog_error &)
    {
      refused = true;
    }
  check (refused
         && automatic_color_preset (store, input, facts)->first == "winner");
  save_preset (store, "winner", { exposure_settings{ 2 }, { "ev" } }, {},
               automatic);
  edit base;
  base.color.gamut = color_gamut::srgb;
  base.output.type = DT_COLORSPACE_DISPLAY_P3;
  const auto selected = apply_defaults (store, valid (base), facts);
  check (selected.automatic && selected.root->color == base.color
         && selected.root->output == base.output
         && selected.root->working == DT_COLORSPACE_LIN_REC709
         && selected.root->stack.size () == 1
         && selected.root->stack.front ().params.get ("ev") == 2);
  check (apply_defaults (store, valid (base), {}).root->working
         == DT_COLORSPACE_PROPHOTO_RGB);
}

void
_transport (const profile &paths)
{
  catalog_store source (paths.output / "source"),
      store (paths.output / "target");
  const auto installed = paths.output / "printer.icc";
  const auto scanner = builtin_icc (DT_COLORSPACE_DISPLAY_P3);
  const auto linear = linear_icc (DT_COLORSPACE_LIN_REC709);
  const auto write = [&] (const pinned_asset &file)
    {
      std::ofstream out (installed, std::ios::binary);
      for (auto b : file.bytes ())
        out.put (char (b));
    };
  write (linear);
  const auto printer = pinned_asset::read (installed).value ();
  const color_preset in{ { .input = input_color{ DT_COLORSPACE_FILE,
                                                 scanner.id () } },
                         { { scanner.id (), scanner } } };
  const color_preset out{
    { .output = output_color{ { DT_COLORSPACE_FILE, "",
                                DT_INTENT_RELATIVE_COLORIMETRIC, 1, 406 },
                              printer.id () } },
    { { printer.id (), printer } }
  };
  const recipe_options rule{ "proof", true, true, 3, { { "kind", "hdr" } } };
  const auto transfer
      = [&] (const char *panel, const color_preset &value, bool replace)
    {
      save_color_preset (source, panel, "local", value, rule,
                         replace ? "local" : "");
      const auto file
          = paths.output
            / (std::string (panel) + (replace ? "-reset" : "-value"));
      export_recipe (file, source, { panel, "local" });
      import_recipe (file, store, panel,
                     replace ? std::optional<std::string_view> ("local")
                             : std::nullopt);
      check (recipe_settings (store, panel, "local") == rule);
      const auto loaded = load_color_preset (store, panel, "local");
      check (loaded.colors == value.colors
             && loaded.profiles == value.profiles);
    };
  transfer (input, in, false);
  transfer (output, out, false);
  write (scanner);
  check (fs::remove (installed));
  const auto path = paths.output / "embedded.tif";
  write_chart (path, 1, true, linear.bytes ());
  auto captured = prepare_imports ({ path }, {}, {}, {}, &store);
  check (captured.failures.empty () && captured.photos.size () == 1);
  transfer (input, {}, true);
  transfer (output, {}, true);
  edit_events events;
  const auto id = import_photos (store, events, captured.photos).front ();
  const auto old = read_document (store, id);
  check (old.root->color.icc == scanner.id ()
         && old.root->working == default_working);
  check (old.root->output_profile == printer.id ()
         && old.root->output.peak == 406);
  check (old.resources.assets.size () == 2
         && old.resources.assets.at (printer.id ()) == linear);
  const auto decoded = decode_original (*old.root, old.resources);
  check (decoded.facts.embedded_profile == linear
         && decoded.facts.assigned.icc == scanner);
  check (!read_activity (store, id).edited
         && count_values (store, {}, collection_property::history)
                    .at ("auto applied")
                == 1);
  auto fresh = prepare_import (path);
  set_output (fresh, DT_COLORSPACE_DISPLAY_P3);
  const auto reset = reset_edits (
      store, events,
      std::array{ reset_target{ old.version, fresh.defaults } });
  check (reset && reset->updates.size () == 1);
  const auto now = read_document (store, id);
  check (now.root->output == edit{}.output && !now.root->output_profile
         && now.root->color == input_color{} && now.resources.assets.empty ());
  check (undo_style (store, events, *reset));
  auto reopened = catalog_store::read_only (store.file ());
  const auto prior = read_document (reopened, id);
  check (*prior.root == *old.root
         && prior.resources.assets == old.resources.assets);
}

void
_commands (const profile &paths, const fs::path &raw)
{
  const auto jpg = paths.output / "photo.jpg";
  Exiv2::ImageFactory::create (Exiv2::ImageType::jpeg, jpg.string ())
      ->writeMetadata ();
  catalog_store store (paths.database);
  edit_events events;
  work_queue workers (1);
  automation::command_service commands (store, events, workers);
  const auto add = [&]
    {
      return commands.run (
          "import_images",
          { { "paths", list{ raw.string (), jpg.string () } } });
    };
  const recipe_options only_raw{ .automatic = true,
                                 .conditions = { { "kind", "raw" } } };
  const color_preset missing{ { .input
                                = input_color{ DT_COLORSPACE_DNG_LOOK } } };
  save_color_preset (store, input, "camera", missing, only_raw);
  save_color_preset (
      store, output, "camera",
      { { .output = output_color{ { DT_COLORSPACE_DISPLAY_P3, "",
                                    DT_INTENT_PERCEPTUAL, 0, 203 } } } },
      automatic);
  const auto deferred = prepare_import (raw);
  bool rejected = false;
  try
    {
      import_photos (store, events, std::array{ deferred });
    }
  catch (const std::invalid_argument &)
    {
      rejected = true;
    }
  check (rejected
         && source_versions (store, deferred.defaults->source).empty ());
  const auto broken = add ();
  check (broken.status == outcome::failed
         && at (broken.body, "images").as<list> ()->size () == 1);
  check (text (at (at (broken.body, "failures"), 0)).contains (raw.string ()));
  const version_id photo{ integer (at (at (broken.body, "images"), 0)) };
  const auto first = read_document (store, photo);
  check (first.root->input.kind == input_kind::rgb
         && first.root->output.type == DT_COLORSPACE_DISPLAY_P3);
  save_color_preset (store, input, "camera", narrow, only_raw, "camera");
  const auto both = done (add ()).body;
  check (find_version (store, photo)->head == first.version.head);
  const version_id camera{ integer (at (at (both, "images"), 0)) };
  const auto initial = read_document (store, camera);
  check (initial.root->input.kind != input_kind::rgb
         && initial.root->working == DT_COLORSPACE_LIN_REC709);
  const auto reset = [&]
    {
      return commands.run (
          "reset_history",
          { { "images", list{ photo.value, camera.value } } });
    };
  save_color_preset (store, input, "camera", missing, only_raw, "camera");
  check (reset ().status != outcome::completed);
  check (find_version (store, camera)->head == initial.version.head
         && find_version (store, photo)->head == first.version.head);
  save_color_preset (store, input, "camera", {}, only_raw, "camera");
  save_color_preset (store, output, "camera", {}, automatic, "camera");
  done (reset ());
  for (auto id : { camera, photo })
    {
      const auto doc = read_document (store, id);
      check (doc.root->working == default_working
             && doc.root->output == edit{}.output);
      if (id == camera)
        check (doc.root->color == deferred.defaults->color);
    }
}
}

int
main (int argc, char **argv)
{
  headless ();
  profile paths;
  _selection (paths);
  _transport (paths);
  const auto fallback = paths.output / "matrixless.dng";
  write_sensor (fallback, { .kind = input_kind::bayer, .matrix = false });
  _commands (paths, argc > 1 ? fs::path (argv[1]) : fallback);
}
