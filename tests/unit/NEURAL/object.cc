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
#include <future>

using namespace dt;
using namespace dt::cases;
namespace fs = std::filesystem;

int
main ()
{
  cases::profile paths;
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
  fs::copy_file (fs::path (DT_NETWORKS) / "encoder.onnx",
                 model / "encoder.onnx");
  fs::copy_file (fs::path (DT_NETWORKS) / "../SURFACES_OBJECT/feedback.onnx",
                 model / "decoder.onnx");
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
  if (!ai::inference_available ())
    {
      run_for (.1);
      check (!object ());
      return 0;
    }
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
  auto sample = [&] ()
    {
      check (doc.resources.assets.size () == 1);
      return decode_raster (doc.resources.assets.begin ()->second) (1, 1);
    };
  // hold the desk workers so escape precedes publication even on a fast host
  std::promise<void> resume;
  auto gate = resume.get_future ().share ();
  for (int i = 0; i < 3; ++i)
    (void)d.workers ().submit ([gate] (std::stop_token) { gate.wait (); });
  g_signal_emit_by_name (object (), "clicked");
  pointer ("click 1 key Escape");
  run_for (.1);
  resume.set_value ();
  wait ([&] { return !room.busy () && object (); });
  check (!doc.editor.dragging () && doc.resources.assets.empty ()
         && doc.editor.current () == original);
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
  auto *boundary = find (root,
                         [] (GtkWidget *w)
                           {
                             return GTK_IS_CHECK_BUTTON (w)
                                    && gtk_widget_get_mapped (w)
                                    && !g_strcmp0 ("refine mask boundary",
                                                   gtk_check_button_get_label (
                                                       GTK_CHECK_BUTTON (w)));
                           });
  check (boundary
         && gtk_check_button_get_active (GTK_CHECK_BUTTON (boundary)));
  check (sample () > .999f);
  gtk_check_button_set_active (GTK_CHECK_BUTTON (boundary), false);
  check (sample () > .999f);
  pointer ("key Escape");
  wait ([&] { return !doc.editor.dragging () && object (); });
  check (doc.editor.current () == original && doc.resources.assets.empty ());
  begin ();
  check (std::abs (sample () - .8f) < 1e-6f);
  std::ofstream (model / "config.json")
      << R"({"id":"objects","version":"2","task":"mask","arch":"segnext","attributes":{"input_size":32}})";
  installed = ai::install (neural::preferences (d.settings ()).folder, model);
  pointer ("keydown shift click 1 keyup shift");
  wait (
      [&]
        {
          return doc.editor.dragging () && !room.busy ()
                 && std::abs (sample () - .7f) < 1e-6f;
        });
  pointer ("keydown ctrl keydown shift click 1 keyup shift keyup ctrl");
  wait ([&] { return !doc.editor.dragging () && !room.busy (); });
  check (doc.editor.current () == original && doc.resources.assets.empty ());
  pointer ("click 1");
  wait ([&] { return doc.editor.dragging () && !room.busy (); });
  check (std::abs (sample () - .8f) < 1e-6f);
  // the installation record is unchanged. the second point can be decoded
  // from the original encoding without opening the graph again
  const auto encoder = installed.files.at ("encoder.onnx").path;
  fs::rename (encoder, paths.home / "pinned.onnx");
  pointer ("keydown shift click 1 keyup shift");
  wait (
      [&]
        {
          return doc.editor.dragging () && !room.busy ()
                 && std::abs (sample () - .6f) < 1e-6f;
        });
  fs::rename (paths.home / "pinned.onnx", encoder);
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
  // the local decoder returns .6 + .2 * mean(labels) - previous / 8
  check (std::abs (raster (1, 1) - .6f) < 1e-6f);
}
