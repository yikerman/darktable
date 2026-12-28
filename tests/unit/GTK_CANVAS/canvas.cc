/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "runtime/frame_output.h"
#include "tests/unit/support/cases.h"
#include "tests/unit/support/edits.h"
#include "tests/unit/support/render.h"
#include "ui/gui/presenter.hpp"

#include <cmath>
#include <semaphore>

using namespace dt;

static GtkWindow *
_window (GtkWidget *canvas)
{
  auto *window = GTK_WINDOW (gtk_window_new ());
  gtk_window_set_decorated (window, false);
  gtk_window_set_default_size (window, 250, 180);
  gtk_window_set_child (window, canvas);
  gtk_window_present (window);
  gtk_test_widget_wait_for_draw (canvas);
  return window;
}

static GdkTexture *
_snapshot (GtkWidget *canvas, GdkColorState *color)
{
  auto *snapshot = gtk_snapshot_new ();
  GTK_WIDGET_GET_CLASS (canvas)->snapshot (canvas, snapshot);
  auto *node = gtk_snapshot_free_to_node (snapshot);
  g_assert_nonnull (node);
  g_assert_cmpint (gsk_render_node_get_node_type (node), ==, GSK_TEXTURE_NODE);
  auto *texture = gsk_texture_node_get_texture (node);
  g_assert_true (
      gdk_color_state_equal (gdk_texture_get_color_state (texture), color));
  gdk_color_state_unref (color);
  g_object_ref (texture);
  gsk_render_node_unref (node);
  return texture;
}

static bool
_same (pixel_point a, pixel_point b)
{
  return std::abs (a.x - b.x) < 1e-6 && std::abs (a.y - b.y) < 1e-6;
}

int
main ()
{
  gtk_init ();
  constexpr pixel_rect bounds{ 7, 13, 5, 3 };
  constexpr sample_grid grid{ .5, .25, -.5 };
  const pinned_source source (std::array<std::uint8_t, 1>{ 7 });
  revision_resources resources;
  resources.originals.emplace (source.id (), source);
  const auto narrow
      = bind_target ({ DT_COLORSPACE_SRGB, "", DT_INTENT_PERCEPTUAL, 0, 203 });
  const auto wide = bind_target ({ DT_COLORSPACE_LIN_REC2020, "",
                                   DT_INTENT_RELATIVE_COLORIMETRIC, 1, 406 });
  edit image{};
  image.source = source.id ();
  image.working = DT_COLORSPACE_LIN_REC2020;
  image.output = wide.settings;
  const auto root = cases::valid (image);
  render_options options{ bounds, grid };
  options.display = display_targets{ wide, {} };
  const auto preview = capture_request (root, resources, options);
  options.display = display_targets{ wide, narrow };
  const auto proof = capture_request (root, resources, options);
  options.display->monitor = narrow;
  const auto moved = capture_request (root, resources, options);

  auto pixels = image_buffer::allocate (
      { 5, 13, 7, 3 }, { color_model::rgb, channel_role::alpha }, grid);
  for (int i = 0; i < 15; ++i)
    for (int c = 0; c < 4; ++c)
      pixels (7 + i % 5, 13 + i / 5, c) = cases::chart[i][c];
  const auto original
      = cases::rgb_original (source.id (), pixels, DT_COLORSPACE_LIN_REC2020);
  auto render = [original] (request_ptr request)
    {
      auto out = evaluate_photo (request, original);
      return std::make_shared<const render_frame> (make_frame (*request, out));
    };

  auto editor = std::make_shared<render_view> (session_id{ 1 }, view_id{ 1 });
  auto second = std::make_shared<render_view> (session_id{ 1 }, view_id{ 2 });
  auto *a = image_canvas ("editor", editor);
  auto *b = image_canvas ("proof", second);
  auto *overlay = GTK_OVERLAY (gtk_overlay_new ());
  gtk_overlay_set_child (overlay, a);
  auto *panel = gtk_box_new (GTK_ORIENTATION_VERTICAL, 0);
  gtk_widget_set_size_request (panel, 30, -1);
  gtk_widget_set_halign (panel, GTK_ALIGN_END);
  gtk_overlay_add_overlay (overlay, panel);
  auto *first_window = _window (GTK_WIDGET (overlay));
  auto *proof_window = _window (b);
  if (canvas_mapping (a) || present_canvas (a))
    return 1;
  gtk_test_accessible_assert_role (a, GTK_ACCESSIBLE_ROLE_IMG);
  // an odd-origin crop ending on the last physical row has no trailing padding
  const auto padded = [&]
    {
      auto frame = make_frame (*preview, evaluate_photo (preview, original));
      auto storage = image_buffer::allocate ({ 5, 13, 7, 3 },
                                             frame.pixels.format (), grid);
      for (int y = 13; y < 16; ++y)
        for (int x = 7; x < 12; ++x)
          for (int c = 0; c < 4; ++c)
            storage (x, y, c) = frame.pixels (x, y, c);
      frame.pixels = storage.crop (bounds);
      return std::make_shared<const render_frame> (std::move (frame));
    };
  if (!editor->accept (editor->request (preview), padded ())
      || !present_canvas (a)
      || !second->accept (second->request (proof), render (proof))
      || !present_canvas (b))
    return 2;
  auto *first_texture = _snapshot (a, gdk_color_state_get_rec2100_linear ());
  auto *proof_texture = _snapshot (b, gdk_color_state_get_rec2100_linear ());
  g_object_unref (proof_texture);

  const auto base = canvas_mapping (a).value ();
  if (base.bounds != bounds || base.grid != grid
      || !_same (base.forward ({ 9, 14 }), { 125, 90 }))
    return 3;
  for (auto *canvas : { a, b })
    {
      pan_canvas (canvas, 100, -100);
      g_assert_true (_same (canvas_mapping (canvas)->origin, base.origin));
      zoom_canvas (canvas, { 125, 90 }, 1.1);
      move_canvas (canvas, -1, 1);
      g_assert_true (_same (canvas_mapping (canvas)->origin, { 0, 7.5 }));
      position_canvas (canvas, { 1, 0 });
      g_assert_true (_same (canvas_mapping (canvas)->origin, { -25, 7.5 }));
      zoom_canvas (canvas, { 0, 0 }, 2);
      pan_canvas (canvas, -1000, -1000);
      g_assert_true (_same (canvas_mapping (canvas)->origin, { -300, -150 }));
      pan_canvas (canvas, 1, 1);
      g_assert_true (_same (canvas_mapping (canvas)->origin, { -299, -149 }));
      zoom_canvas (canvas, { 250, 180 }, .25);
      g_assert_true (
          _same (canvas_mapping (canvas)->forward ({ 9, 14 }), { 125, 90 }));
      fit_canvas (canvas);
    }

  canvas_obstruction (a, panel);
  pan_canvas (a, -100, -100);
  g_assert_true (_same (canvas_mapping (a)->origin, { -30, 15 }));
  gtk_widget_set_visible (panel, false);
  pan_canvas (a, 10, 0);
  pan_canvas (a, -10, 0);
  g_assert_true (_same (canvas_mapping (a)->origin, { -20, 15 }));
  fit_canvas (a);

  constexpr point_in<space::shown> sample{ 8, 13 };
  const auto anchor = base.forward (sample);
  zoom_canvas (a, anchor, 2);
  if (!_same (canvas_mapping (a)->reverse (anchor), sample))
    return 4;
  pan_canvas (a, 5, -8);
  const pixel_point shifted{ anchor.x + 5, anchor.y - 8 };
  if (!_same (canvas_mapping (a)->reverse (shifted), sample)
      || !_same (canvas_mapping (b)->forward (sample), anchor))
    return 5;

  int draws = 0;
  pixel_point observed{};
  const auto marks = claim_canvas (
      a, { .overlay = [&] (GtkSnapshot *, const canvas_frame &frame)
             {
               ++draws;
               observed = frame.map.forward (sample);
             } });
  gtk_test_widget_wait_for_draw (a);
  if (!draws || !_same (shifted, observed) || editor->busy ()
      || present_canvas (a))
    return 6;
  fit_canvas (a);

  const auto stale = second->request (proof);
  const auto current = second->request (moved);
  gtk_window_set_default_size (proof_window, 300, 210);
  while (gtk_widget_get_width (b) != 300)
    g_main_context_iteration (nullptr, true);
  if (!_same (canvas_mapping (b)->forward ({ 9, 14 }), { 150, 105 })
      || second->accept (stale, render (proof)) || present_canvas (b))
    return 7;
  if (!second->accept (current, render (moved)) || !present_canvas (b))
    return 8;
  auto *moved_texture = _snapshot (b, gdk_color_state_get_srgb_linear ());
  g_object_unref (moved_texture);
  if (editor->accepted ()->frame->target () != wide
      || second->accepted ()->frame->target () != narrow
      || second->accepted ()->frame->delivery != wide || image != *root)
    return 9;

  work_queue queue;
  std::binary_semaphore entered{ 0 }, release{ 0 };
  const auto closing = second->request (proof);
  second->poll (queue,
                [&] (request_ptr request, std::stop_token)
                  {
                    entered.release ();
                    release.acquire ();
                    return render (request);
                  });
  entered.acquire ();
  gtk_window_destroy (proof_window);
  release.release ();
  queue.drain ();
  if (second->accepted () || second->current (closing)
      || second->accept (closing, render (proof)))
    return 10;

  auto replacement
      = std::make_shared<render_view> (session_id{ 2 }, view_id{ 1 });
  bind_canvas (a, replacement);
  if (marks->active () || editor->accepted () || canvas_mapping (a)
      || present_canvas (a))
    return 11;
  gtk_window_destroy (first_window);

  // download an old snapshot after the original window and view released it
  auto *downloader = gdk_texture_downloader_new (first_texture);
  gdk_texture_downloader_set_color_state (
      downloader, gdk_texture_get_color_state (first_texture));
  gdk_texture_downloader_set_format (downloader,
                                     GDK_MEMORY_R32G32B32A32_FLOAT);
  cases::rgba downloaded[15];
  gdk_texture_downloader_download_into (
      downloader, reinterpret_cast<guchar *> (downloaded),
      sizeof (*downloaded) * 5);
  gdk_texture_downloader_free (downloader);
  g_object_unref (first_texture);
  for (int i = 0; i < 15; ++i)
    if (!cases::matches (downloaded[i], cases::chart[i]))
      return 12;
}
