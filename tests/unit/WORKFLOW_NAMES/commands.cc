/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "catalog/edit_presets.h"
#include "ops/exposure/settings.h"
#include "tests/unit/AUTOMATE/fixture.h"
#include "tests/unit/OP_demosaic/fixtures.h"
#include "tests/unit/OP_spektrafilm/fixture.h"

#include <algorithm>
#include <array>
#include <map>

using namespace dt;
using namespace dt::cases;
namespace fs = std::filesystem;

namespace
{
constexpr auto scene_name = "scene-referred default";
constexpr auto display_name = "display-referred default";

auto
names (const edit &root)
{
  std::map<std::string, std::string> result;
  for (const auto &item : root.stack)
    if (!item.name.empty ())
      {
        check (item.enabled && !item.name_edited);
        check (result.emplace (item.params.name, item.name).second);
      }
  return result;
}
}

int
main (int argc, char **argv)
{
  headless ();
  profile paths;
  catalog_store store (paths.database);
  edit_events events;
  work_queue workers (1);
  automation::command_service service (store, events, workers);
  const auto mosaic = paths.output / "sensor.dng";
  write_mosaic (mosaic, false);
  const auto raw = argc >= 2 ? fs::path (argv[1]) : mosaic;
  const auto run = [&] (const char *command, record args)
    { return done (service.run (command, std::move (args))).body; };
  const auto add = [&] (const fs::path &file)
    {
      const auto imported
          = run ("import_images", { { "paths", list{ file.string () } } });
      return version_id{ integer (at (at (imported, "images"), 0)) };
    };
  const auto reset = [&] (version_id id)
    { run ("reset_history", { { "images", list{ id.value } } }); };
  const auto saved = [&] (version_id id)
    {
      return load_owned_revision (store,
                                  find_version (store, id)->head.value ());
    };
  const auto export_photo = [&] (version_id id, const char *name)
    {
      const auto path = paths.output / name;
      run ("export_images", { { "images", list{ id.value } },
                              { "out_path", path.string () },
                              { "width", 32 },
                              { "height", 32 } });
      return path;
    };

  const auto film = ops::film::directory ();
  if (find_operation ("spektrafilm"))
    write_film (film);
  const auto id = add (raw);
  const std::map<std::string, std::string> initial_names{
    { "channelmixerrgb", scene_name },
    { "exposure", scene_name },
    { "sigmoid", scene_name }
  };
  check (names (*saved (id).root) == initial_names);
  set_workflow (store, pixel_workflow::none);
  set_preset_naming (store, false);
  {
    auto reopened = catalog_store::read_only (paths.database);
    check (names (*read_document (reopened, id).root) == initial_names);
  }
  set_workflow (store, pixel_workflow::sigmoid);
  set_preset_naming (store, true);
  const auto jpg
      = add (argc >= 3 ? fs::path (argv[2]) : export_photo (id, "sensor.jpg"));
  check (saved (jpg).root->input.kind == input_kind::rgb
         && names (*saved (jpg).root).empty ());
  const std::array workflows{
    std::pair{ pixel_workflow::sigmoid, "sigmoid" },
    std::pair{ pixel_workflow::filmic, "filmicrgb" },
    std::pair{ pixel_workflow::agx, "agx" },
    std::pair{ pixel_workflow::spektrafilm, "spektrafilm" },
    std::pair{ pixel_workflow::display, "basecurve" },
    std::pair{ pixel_workflow::none, "" }
  };
  for (const auto &[workflow, tone] : workflows)
    {
      if (*tone && !find_operation (tone))
        continue;
      set_workflow (store, workflow);
      set_preset_naming (store, true);
      reset (id);
      reset (jpg);
      const auto named = saved (id);
      check (names (*saved (jpg).root).empty ());
      std::map<std::string, std::string> expected;
      if (workflow < pixel_workflow::display)
        expected = { { "channelmixerrgb", scene_name },
                     { "exposure", scene_name },
                     { tone, scene_name } };
      else if (workflow == pixel_workflow::display)
        expected = { { "basecurve", display_name } };
      check (names (*named.root) == expected, tone);

      const auto history = run ("get_history", { { "image", id.value } });
      for (const auto &value : *at (history, "stack").as<list> ())
        {
          const auto &row = *value.as<record> ();
          const auto label = expected.find (text (row.at ("operation")));
          check (row.contains ("name") == (label != expected.end ()));
          if (label != expected.end ())
            check (text (row.at ("name")) == label->second
                   && row.at ("enabled") == automation::value (true));
        }
      if (workflow == pixel_workflow::sigmoid)
        export_photo (id, "named.pfm");

      set_preset_naming (store, false);
      check (names (*saved (id).root) == expected);
      reset (id);
      const auto unnamed = saved (id);
      auto without_names = *named.root;
      for (auto &item : without_names.stack)
        item.name.clear ();
      check (without_names == *unnamed.root, tone);
      check (named.resources.assets == unnamed.resources.assets);
      if (workflow == pixel_workflow::spektrafilm)
        check (named.resources.assets.size () == 1);
      if (workflow == pixel_workflow::sigmoid)
        {
          const auto a = pinned_source::read (paths.output / "named.pfm");
          const auto b
              = pinned_source::read (export_photo (id, "unnamed.pfm"));
          check (a && b && *a == *b);
        }
    }

  set_workflow (store, pixel_workflow::sigmoid);
  set_preset_naming (store, true);
  partial_settings personal{ exposure_settings{ 2 }, { "ev" }, false };
  const auto verify_exposure
      = [&] (std::string_view label, bool enabled, bool authored)
    {
      reset (id);
      const auto root = saved (id).root;
      const auto found = std::ranges::find_if (
          root->stack, [] (const instance &item)
            { return item.params.name == "exposure"; });
      check (found != root->stack.end ());
      check (found->enabled == enabled && found->name == label
             && found->name_edited == authored);
      if (!enabled)
        check (found->params.get ("ev") == 2);
    };
  save_preset (
      store, "flash", personal, {},
      { .automatic = true, .conditions = { { "model", "no match" } } });
  verify_exposure (scene_name, true, false);
  save_preset (store, "flash", personal, {}, { .automatic = true }, "flash");
  verify_exposure ("flash", false, false);
  const std::string long_title (max_instance_name_bytes + 1, 'x');
  save_preset (store, long_title, personal, {}, { .automatic = true },
               "flash");
  verify_exposure ("", false, false);
  save_preset (store, "flash", personal, {}, { .automatic = true },
               long_title);
  set_preset_naming (store, false);
  verify_exposure ("", false, false);
  personal.edited_name = "sky";
  save_preset (store, "flash", personal, {}, { .automatic = true }, "flash");
  verify_exposure ("sky", false, true);
}
