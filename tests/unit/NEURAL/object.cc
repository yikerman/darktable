/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ops/exposure/settings.h"
#include "tests/unit/DESK/steps.h"
#include "tests/unit/INPUT/fixtures.h"
#include "tests/unit/support/edits.h"
#include "tests/unit/support/profile.h"
#include "ui/gui/preferences_ai.hpp"
#include "ui/masks/options.hpp"

#include <fstream>

using namespace dt;
using namespace dt::cases;
namespace fs = std::filesystem;

int
main ()
{
  cases::profile paths;
  if (!ai::inference_available ())
    return 0;
  g_set_application_name ("darktable");
  g_autoptr (GtkApplication) app = gtk_application_new (
      "org.darktable.test.object", G_APPLICATION_NON_UNIQUE);
  check (g_application_register (G_APPLICATION (app), nullptr, nullptr));
  auto image = paths.output / "chart.tif";
  write_chart (image);
  version_id id{};
  constexpr instance_id target{ 42 };
  {
    catalog_store store (paths.database);
    edit_events events;
    id = import_source (store, events, image);
    auto doc = document_session::open (store, id);
    auto original = *doc.editor.current ();
    original.stack = { { { 19 }, exposure_settings{ 0 } },
                       { target, exposure_settings{ 1 } } };
    doc.editor.apply (cases::valid (original));
    check (doc.save (store, events));
  }
  auto model = paths.home / "model";
  fs::create_directory (model);
  std::ofstream (model / "config.json")
      << R"({"id":"objects","task":"mask","arch":"segnext","attributes":{"input_size":32}})";
  for (auto graph : { "encoder.onnx", "decoder.onnx" })
    fs::copy_file (fs::path (DT_NETWORKS) / graph, model / graph);
  cases::desktop d (app, paths.database, paths.config / "prefs",
                    [] (settings_store &s) { s.set (neural::enabled, true); });
  auto installed
      = ai::install (neural::preferences (d.settings ()).folder, model);
  wait ([&] { return !d.busy (); });
  check (d.open (id));
  wait ([&] { return d.editor () && d.editor ()->current () && !d.busy (); });
  auto &room = *d.editor ();
  auto &doc = room.current ()->document;
  auto original = doc.editor.current ();
  check (room.panels ()->focus (target));
  room.panels ()->show (panel_page::masks);
  auto *root = GTK_WIDGET (d.window ());
  auto object = [&]
    {
      return find (root,
                   [] (GtkWidget *w)
                     {
                       return !g_strcmp0 (gtk_widget_get_name (w),
                                          "mask-object")
                              && gtk_widget_get_mapped (w);
                     });
    };
  wait ([&] { return object (); });
  auto *canvas = room.canvas ();
  auto pointer = [&] (std::string keys)
    {
      auto pt = canvas_mapping (canvas).value ().forward ({ 1.6, 1.3 });
      graphene_point_t a{ float (pt.x), float (pt.y) }, b;
      check (gtk_widget_compute_point (canvas, root, &a, &b));
      const auto scale = gtk_widget_get_scale_factor (canvas);
      send (std::format ("mousemove --window %1 {} {} {}",
                         std::lround (b.x * scale), std::lround (b.y * scale),
                         keys));
    };
  auto begin = [&]
    {
      g_signal_emit_by_name (object (), "clicked");
      run_for (.1);
      pointer ("click 1");
      wait (
          [&]
            {
              return doc.editor.dragging ()
                     && doc.editor.current () != original && !room.busy ();
            });
    };
  begin ();
  pointer ("key Escape");
  wait ([&] { return !doc.editor.dragging () && object (); });
  check (doc.editor.current () == original && doc.resources.assets.empty ());
  begin ();
  pointer ("keydown ctrl keydown shift click 1 keyup shift keyup ctrl");
  wait ([&] { return !doc.editor.dragging () && !room.busy (); });
  check (doc.editor.current () == original && doc.resources.assets.empty ());
  pointer ("click 1");
  wait ([&] { return doc.editor.dragging () && !room.busy (); });
  pointer ("keydown shift click 1 keyup shift");
  wait ([&] { return doc.editor.dragging () && !room.busy (); });
  pointer ("click 3");
  wait ([&] { return !doc.editor.dragging () && !room.busy (); });
  check (doc.editor.revisions ().size () == 2
         && doc.resources.assets.size () == 1);
  const auto &masks = doc.editor.current ()->masks;
  auto found = std::ranges::find_if (
      masks, [] (auto &entry)
        { return std::holds_alternative<asset_id> (entry.second.value); });
  check (found != masks.end () && found->second.producer == target);
  auto coverage = std::get<asset_id> (found->second.value);
  ai::remove (installed);
  check (room.save ());
  wait ([&] { return !room.busy () && !doc.dirty (); });
  auto saved = read_document (d.store (), id);
  check (saved.resources.assets.contains (coverage));
  auto raster = decode_raster (saved.resources.assets.at (coverage));
  check (raster.bounds ().width == 5 && raster.bounds ().height == 3);
}
