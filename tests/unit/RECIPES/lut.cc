/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "catalog/edit_presets.h"
#include "catalog/style_file.h"
#include "ops/lut3d/settings.h"
#include "session/edited_export.h"
#include "session/prepare_import.h"
#include "session/session_store.h"
#include "tests/unit/INPUT/fixtures.h"
#include "tests/unit/RECORDS/state.h"

#include <fstream>

using namespace dt;
using cases::check;
using lut = ops::lut3d_settings;

int
main ()
{
  cases::profile paths;
  catalog_store store (paths.database);
  edit_events events;
  const auto a = paths.output / "a.tif", b = paths.output / "b.tif";
  cases::write_chart (a);
  cases::write_chart (b, 2);
  const auto ids = import_photos (
      store, events, std::array{ prepare_import (a), prepare_import (b) });
  const operation_preset constrained{
    "conditional",
    {},
    {},
    { .camera = preset_camera{ "Nikon", "D750" },
      .available =
          [] (const operation_values &p, const revision_resources &resources)
        {
          const auto selected = p.as<lut> ().cube;
          return selected && resources.assets.contains (*selected);
        } }
  };
  const metadata_fields facts{ { "kind", "raw" },
                               { "make", "Nikon" },
                               { "model", "D750" },
                               { "iso", "400" } };
  check (!eligible (constrained, facts, lut{}, {}));
  const auto path = paths.output / "look.cube";
  std::ofstream (path) << "LUT_3D_SIZE 2\n0 0 0\n1 0 0\n0 1 0\n1 1 0\n0 0 "
                          "1\n1 0 1\n0 1 1\n1 1 1\n";
  constexpr instance_id target{ 3 };
  {
    auto document = document_session::open (store, ids[0]);
    const auto table = ops::read_lut3d (path);
    const lut params{ .cube = document.own (table.cube),
                      .level = table.level,
                      .filepath = "look.cube" };
    check (!eligible (constrained, facts, params, {}));
    check (eligible (constrained, facts, params, document.resources));
    check (!eligible (constrained, {}, params, document.resources));
    const auto root = checked (
        insert_default (*document.editor.current (), { target, params }));
    std::vector<std::string> keys;
    for (const auto &field : operation ("lut3d").fields)
      keys.emplace_back (field.key);
    save_preset (store, "full", capture_preset (root, target, keys, true),
                 document.resources);
    save_preset (store, "partial",
                 { lut{ .interpolation = lut::method::trilinear },
                   { "interpolation" } });
  }
  check (std::filesystem::remove (path));
  {
    auto document = document_session::open (store, ids[1]);
    const auto before = checked (
        insert_default (*document.editor.current (), { target, lut{} }));
    revision_resources resources;
    const auto preset = load_preset (store, "lut3d", "full", &resources);
    check (resources.assets.size () == 1);
    document.resources.assets.merge (resources.assets);
    const auto full = checked (apply_preset (*before, target, preset));
    const auto partial = checked (
        apply_preset (*full, target, load_preset (store, "lut3d", "partial")));
    auto expected = full->stack.back ().params.as<lut> ();
    expected.interpolation = lut::method::trilinear;
    check (expected.cube && partial->stack.back ().params == expected);
    check (document.editor.apply (partial) == edit_result::changed
           && document.save (store, events));
  }
  check (remove_style (store, "full", "lut3d"));
  const auto reopened = read_document (store, ids[1]);
  check (reopened.resources.assets.size () == 1);
  const auto result = deliver_file (pin_export (
      reopened.root, reopened.resources,
      { { 0, 0, cases::chart_region.width, cases::chart_region.height } },
      { paths.output / "result.tif" }));
  check (result.status == file_status::delivered);
}
