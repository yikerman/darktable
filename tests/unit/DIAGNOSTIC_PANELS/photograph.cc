/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ops/colorzones/settings.h"
#include "ops/highlights/settings.h"
#include "ops/satcurvergb/settings.h"
#include "tests/unit/DESK/steps.h"
#include "tests/unit/INPUT/fixtures.h"
#include "tests/unit/support/profile.h"
#include "ui/libs/file_jobs.hpp"

#include <vector>

using namespace dt;
using namespace dt::cases;
using namespace dt::ops;

namespace
{
auto
pixels (GtkPicture *picture)
{
  auto *texture = GDK_TEXTURE (gtk_picture_get_paintable (picture));
  check (texture);
  const auto stride = 4 * gdk_texture_get_width (texture);
  std::vector<guchar> bytes (stride * gdk_texture_get_height (texture));
  auto *download = gdk_texture_downloader_new (texture);
  gdk_texture_downloader_set_format (download, GDK_MEMORY_R8G8B8A8);
  gdk_texture_downloader_download_into (download, bytes.data (), stride);
  gdk_texture_downloader_free (download);
  return bytes;
}
}

int
main ()
{
  profile paths;
  g_set_application_name ("darktable");
  g_autoptr (GtkApplication) app = gtk_application_new (
      "org.darktable.test.diagnostic-panels", G_APPLICATION_NON_UNIQUE);
  check (g_application_register (G_APPLICATION (app), nullptr, nullptr));
  const auto first = paths.home / "first.tif", next = paths.home / "next.tif";
  write_chart (first);
  write_chart (next, 6);
  desktop d (app, paths.database);
  import_files (d, { first, next });
  wait ([&] { return !d.busy () && d.browse ().size () == 2; });
  const auto ids = d.browse ().page (0, 2);
  check (d.open (ids.cell (0).id));
  auto &room = *d.editor ();
  const auto settle = [&]
    {
      wait ([&] { return !room.busy (); });
      const auto view = room.view ();
      check (room.error ().empty () && view && view->accepted ()
             && view->current (view->accepted ()->id));
      return view->accepted ();
    };
  settle ();
  check (room.add_operation ("highlights"));
  settle ();
  auto &editor = room.current ()->document.editor;
  const auto id = present (room.panels ()->prepare ("highlights"));
  check (room.panels ()->focus (id));
  auto *eye = GTK_TOGGLE_BUTTON (room.panels ()->field (id, "clip/button"));
  check (eye);
  GtkWidget *panel = nullptr;
  wait ([&] { return (panel = d.panels ().widget ("navigation")); });
  auto *picture = GTK_PICTURE (
      find (panel, [] (GtkWidget *w) { return GTK_IS_PICTURE (w); }));
  check (picture);
  const auto normal = settle ();
  const auto full = pixels (picture);
  const auto count = editor.revisions ().size ();
  const auto toggle = [&] (bool active)
    {
      const auto before = editor.current ();
      gtk_toggle_button_set_active (eye, active);
      const auto result = settle ();
      check (editor.current () == before && !editor.dragging ()
             && result->request->options.view.has_value () == active
             && result->frame->mask_displayed == active);
      if (active)
        check (result->frame->monitor_codes && !result->frame->scope);
      return result;
    };
  gtk_toggle_button_set_active (eye, true);
  check (room.view ()->busy ());
  check (toggle (false)->frame == normal->frame);
  toggle (true);
  check (pixels (picture) == full);
  check (room.panel_frame () == normal->frame && room.panel_frame ()->scope);

  const auto threshold = [&] (float value)
    {
      check (room.current ()->actions.send (
                 editor.id (),
                 replace_settings{ id, highlights_settings{ .clip = value } })
             == action_result::changed);
    };
  set_magnification (room.canvas (), { zoom_mode::fixed, 4 });
  threshold (.5f);
  check (!room.panel_frame ());
  check (settle ()->frame->mask_displayed);
  const auto half = pixels (picture);
  const auto measured = room.panel_frame ();
  check (half != full && measured && measured->scope
         && measured != normal->frame);
  check (toggle (false)->frame == measured);
  check (pixels (picture) == half);
  const auto zoom = canvas_magnification (room.canvas ());
  check (zoom.mode == zoom_mode::fixed && zoom.scale == 4);
  fit_canvas (room.canvas ());
  toggle (true);
  threshold (.75f);
  check (settle ()->frame->mask_displayed);
  const auto three = pixels (picture);
  check (three != half && three != full);
  toggle (false);
  check (pixels (picture) == three
         && editor.revisions ().size () == count + 2);
  toggle (true);
  room.history (false);
  settle ();
  check (pixels (picture) == half);
  toggle (true);
  const auto wide = bind_target ({ DT_COLORSPACE_LIN_REC2020, "",
                                   DT_INTENT_RELATIVE_COLORIMETRIC, 0, 1000 });
  room.set_proof (wide);
  check (settle ()->frame->mask_displayed
         && room.panel_frame ()->display->proof == wide
         && !room.panel_frame ()->display->paper);
  room.set_proof ({});
  d.set_monitor (wide);
  check (settle ()->frame->mask_displayed
         && room.panel_frame ()->target () == wide
         && !room.panel_frame ()->display->proof);
  const auto dim = bind_target ({ DT_COLORSPACE_LIN_REC2020, "",
                                  DT_INTENT_RELATIVE_COLORIMETRIC, 0, 406 });
  d.set_monitor (dim);
  check (settle ()->frame->target () == dim
         && room.panel_frame ()->target () == dim);
  const auto before = room.panel_frame ();
  d.set_engine (std::make_shared<render_dispatch> ());
  settle ();
  check (room.panel_frame () != before);
  auto *selector = GTK_DROP_DOWN (gtk_widget_get_first_child (room.scopes ()));
  gtk_drop_down_set_selected (selector, 0);
  settle ();
  check (room.panel_frame () && !room.panel_frame ()->scope);
  gtk_widget_set_visible (panel, false);
  check (settle ()->frame->mask_displayed && !room.panel_frame ());
  gtk_widget_set_visible (panel, true);
  settle ();
  check (room.panel_frame () && !room.panel_frame ()->scope);
  gtk_drop_down_set_selected (selector, 3);
  settle ();
  check (room.panel_frame ()->scope.has_value ());
  gtk_widget_set_visible (panel, false);
  threshold (.75f);
  settle ();
  check (room.panel_frame ()->scope.has_value ());
  gtk_widget_set_visible (panel, true);
  check (gtk_picture_get_paintable (picture));

  // a linear display cannot simulate paper, but the diagnostic still works
  room.set_proof (wide, true);
  wait ([&] { return !room.busy (); });
  check (!room.error ().empty ()
         && room.view ()->accepted ()->frame->mask_displayed
         && !room.panel_frame () && !gtk_picture_get_paintable (picture));
  room.set_proof ({});
  wait ([&] { return !room.busy (); });
  check (room.panel_frame () && room.panel_frame ()->scope);
  threshold (.625f);
  check (d.open (ids.cell (1).id));
  check (settle ()->request->closure.root->source
         != normal->request->closure.root->source);
  check (pixels (picture) != full);
  check (room.add_operation ("satcurvergb"));
  const auto saturation = present (room.panels ()->prepare ("satcurvergb"));
  settle ();
  const auto base = pixels (picture);
  auto tool = claim_canvas (room.canvas (),
                            { .view = [saturation] (render_options &o)
                                {
                                  o.view = view_of<satcurvergb_settings> (
                                      saturation, satcurvergb_view{});
                                } });
  check (settle ()->frame->mask_displayed && room.panel_frame ()->scope
         && pixels (picture) == base);
  tool.reset ();
  check (!settle ()->frame->mask_displayed && pixels (picture) == base);

  check (room.add_operation ("colorzones"));
  const auto zones = present (room.panels ()->prepare ("colorzones"));
  settle ();
  const auto ordinary = pixels (picture);
  auto mask = claim_canvas (room.canvas (),
                            { .view = [zones] (render_options &o)
                                {
                                  o.view = view_of<colorzones_settings> (
                                      zones, colorzones_view{});
                                  o.show_mask = true;
                                } });
  const auto overlay = settle ();
  check (overlay->request->options.mask_view ()
         && overlay->frame->mask_displayed && room.panel_frame ()->scope
         && pixels (picture) == ordinary);
  mask.reset ();
  check (!settle ()->frame->mask_displayed && pixels (picture) == ordinary);
}
