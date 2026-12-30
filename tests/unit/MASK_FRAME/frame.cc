/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "tests/unit/FRAME_PROJECTION/frame.h"
#include "ops/crop/settings.h"
#include "ops/exposure/settings.h"
#include "ops/flip/settings.h"
#include "ops/liquify/settings.h"
#include "tests/unit/DESK/steps.h"
#include "tests/unit/support/edits.h"
#include "tests/unit/support/profile.h"
#include "tests/unit/support/render.h"
#include "ui/gui/preferences_ai.hpp"
#include "ui/masks/editor.hpp"

#include <algorithm>
#include <cmath>
#include <print>

using namespace dt;
using namespace dt::ops;
using cases::check;

namespace
{
void
_sample (GtkWidget *canvas, const char *signal, pixel_point at)
{
  g_autoptr (GListModel) controllers = gtk_widget_observe_controllers (canvas);
  for (guint i = 0; i < g_list_model_get_n_items (controllers); ++i)
    {
      g_autoptr (GObject) c
          = G_OBJECT (g_list_model_get_item (controllers, i));
      if (GTK_IS_GESTURE_STYLUS (c))
        {
          g_signal_emit_by_name (c, signal, at.x, at.y);
          return;
        }
    }
  g_error ("missing canvas stylus");
}

int
_brightness (GtkWidget *canvas, pixel_point p)
{
  auto *snapshot = gtk_snapshot_new ();
  GTK_WIDGET_GET_CLASS (canvas)->snapshot (canvas, snapshot);
  g_autoptr (GskRenderNode) node = gtk_snapshot_free_to_node (snapshot);
  check (node);
  auto *surface = cairo_image_surface_create (CAIRO_FORMAT_RGB24, 1, 1);
  auto *cr = cairo_create (surface);
  cairo_translate (cr, .5 - p.x, .5 - p.y);
  gsk_render_node_draw (node, cr);
  cairo_surface_flush (surface);
  const int value = *cairo_image_surface_get_data (surface);
  cairo_destroy (cr);
  cairo_surface_destroy (surface);
  return value;
}

const mask &
_last (const edit &image, instance_id target)
{
  const auto root = *find_instance (image, target)->coverage;
  const auto &group = std::get<mask_group> (image.masks.at (root).value);
  return image.masks.at (group.members.back ().child);
}
}

int
main ()
{
  cases::profile files;
  gtk_init ();
  catalog_store store (files.database);
  work_queue workers{ 1 };
  edit_events events;
  constexpr instance_id trim{ 1 }, warp{ 2 }, flip{ 4 }, producer{ 5 };
  const instance mirror{ flip, flip_settings{ orientation::horizontal } };
  const pinned_source source (std::array<std::uint8_t, 1>{ 7 });
  auto pixels = image_buffer::allocate (
      { 0, 0, 128, 96 }, { color_model::rgb, channel_role::alpha });
  for (int y = 0; y < 96; ++y)
    for (int x = 0; x < 128; ++x)
      for (int c = 0; c < 4; ++c)
        pixels (x, y, c) = c == 3 ? 1 : 0;
  const auto original = std::make_shared<decoded_image> (
      cases::rgb_original (source.id (), pixels));
  edit image{};
  image.source = source.id ();
  image.stack = { { warp, liquify_settings{} },
                  { trim, crop_settings{ .125f, .125f, .875f, .875f } } };
  auto bound = std::make_shared<bound_image> (
      document_data{ {}, cases::valid (image), {} }, events, exposure_facts{});
  bound->document.resources.originals.emplace (source.id (), source);
  auto &editor = bound->document.editor;
  const auto target = editor.prepare (exposure_settings{}).value ();
  auto view = std::make_shared<render_view> (editor.id (), view_id{ 1 });
  auto *window = GTK_WINDOW (gtk_window_new ());
  auto *row = GTK_BOX (gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 0));
  gtk_window_set_child (window, GTK_WIDGET (row));
  auto *canvas = image_canvas ("image", view, original);
  gtk_widget_set_size_request (canvas, 320, 240);
  gtk_box_append (row, canvas);
  auto *panel = GTK_BOX (gtk_box_new (GTK_ORIENTATION_VERTICAL, 0));
  gtk_box_append (row, GTK_WIDGET (panel));
  {
    settings_store preferences (files.config / "settings");
    preferences.set (neural::enabled, true);
    preferences.set (neural::provider, std::string ("CPU"));
    mask_editor masks (
        canvas, bound, events, store, workers, original, view,
        std::make_shared<render_dispatch> (), [] {}, &preferences);
    masks.attach (panel, panel, target);
    masks.place (panel);
    gtk_window_present (window);
    const auto settle = [&]
      {
        while (g_main_context_iteration (nullptr, false))
          {
          }
        gtk_test_widget_wait_for_draw (canvas);
      };
    const auto click = [&] (std::string_view name)
      {
        settle ();
        auto *w = cases::find (
            GTK_WIDGET (panel),
            [&] (GtkWidget *w)
              {
                const char *tip = gtk_widget_get_tooltip_text (w);
                return name == gtk_widget_get_name (w) || (tip && name == tip);
              });
        check (w && gtk_widget_is_sensitive (w));
        g_signal_emit_by_name (w, "clicked");
        settle ();
      };
    const auto show = [&] (render_options options = {})
      {
        const auto live = editor.current ();
        options.region = photo_bounds (*live, *original, options);
        auto request
            = capture_request (live, bound->document.resources, options);
        auto frame = cases::preview_frame (
            *request, *original, evaluate_photo (request, *original));
        check (view->accept (view->request (request), frame)
               && present_canvas (canvas));
        settle ();
      };
    const auto at = [&] (double x, double y)
      {
        const auto map = canvas_mapping (canvas).value ();
        return map.forward (
            { x * map.grid.scale - .5, y * map.grid.scale - .5 });
      };
    const auto send = [&] (edit_command command)
      {
        check (bound->actions.send (editor.id (), std::move (command))
               == action_result::changed);
        settle ();
      };
    click ("blending and masks");
    click ("mask-circle");
    show ({ .region = {}, .unframed = { trim } });
    _sample (canvas, "down", at (32.5, 48.5));
    check (editor.dragging () && editor.control (target)->enabled
           && !find_instance (*editor.accepted (), target));
    _sample (canvas, "motion", at (32.5, 56.5));
    // the first frame with the new producer crops 16 columns and 12 rows
    show ();
    _sample (canvas, "up", at (16.5, 52.5));
    const auto &circle
        = std::get<ellipse> (_last (*editor.current (), target).value);
    std::println (stderr, "first circle radius {}", 96 * circle.rx);
    check (circle.center == mask_point{ 32.5f / 128, 48.5f / 96 }
           && std::abs (96 * circle.rx - 16) < .001 && circle.rx == circle.ry);

    image.stack = { { target, exposure_settings{ 1 } },
                    { warp, liquify_settings{} },
                    mirror };
    send (apply_revision{ editor.accepted (), cases::valid (image) });
    const auto prior = editor.current ();
    const auto count = editor.revisions ().size ();
    click ("mask-brush");
    show ({ .region = {}, .unframed = { flip } });
    _sample (canvas, "down", at (32.5, 48.5));
    check (editor.dragging () && editor.accepted () == prior);
    show ();
    const auto old = _brightness (canvas, at (32.5, 48.5));
    const auto tip = _brightness (canvas, at (95.5, 48.5));
    std::println (stderr, "before motion, old {} reflected {}", old, tip);
    check (old == 0 && tip > 200);
    _sample (canvas, "motion", at (95.5, 48.5));
    set_magnification (canvas, { zoom_mode::fixed, 3 });
    show ({ .region = {}, .grid = { .5 } });
    _sample (canvas, "motion", at (95.5, 64.5));
    const auto &live
        = std::get<stroke> (_last (*editor.current (), target).value);
    check (live.knots.size () == 3
           && live.knots[0].point == live.knots[1].point);
    _sample (canvas, "up", at (95.5, 64.5));
    const auto saved = editor.accepted ();
    const auto &line = std::get<stroke> (_last (*saved, target).value);
    check (
        editor.revisions ().size () == count + 1 && line.linear_falloff
        && line.knots.front ().point == mask_point{ 32.5f / 128, 48.5f / 96 }
        && line.knots.back ().point == mask_point{ 32.5f / 128, 64.5f / 96 });
    send (undo{});
    check (editor.current () == prior);
    send (redo{});
    check (editor.current () == saved);

    image.stack = { mirror, { target, exposure_settings{} } };
    send (apply_revision{ saved, cases::valid (image) });
    const auto base = editor.accepted ();
    const auto rows = editor.revisions ().size ();
    click ("mask-brush");
    // a prefix ending before the producer has no input for it. omitting
    // the preceding mirror gives a different input of the same size
    for (const auto &invalid :
         { render_options{ .region = {}, .through = flip },
           render_options{ .region = {}, .unframed = { flip } } })
      {
        show (invalid);
        _sample (canvas, "down", at (32.5, 48.5));
        check (!editor.dragging ());
        _sample (canvas, "up", at (32.5, 48.5));
        for (bool release : { true, false })
          {
            show ();
            _sample (canvas, "down", at (32.5, 48.5));
            check (editor.dragging () && editor.current () != base);
            show (invalid);
            check (_brightness (canvas, at (32.5, 48.5)) == 0);
            if (!release)
              {
                _sample (canvas, "motion", at (32.5, 56.5));
                check (!editor.dragging () && editor.current () == base);
                show ();
              }
            _sample (canvas, "up", at (32.5, 64.5));
            check (!editor.dragging () && editor.current () == base
                   && editor.revisions ().size () == rows);
          }
      }

    const auto vertex = [&] (double x, double y)
      {
        _sample (canvas, "down", at (x, y));
        _sample (canvas, "up", at (x, y));
      };
    const auto close = [&]
      {
        check (canvas_key (canvas, GDK_KEY_Return, {}));
        settle ();
      };
    click ("mask-path");
    show ({ .region = {}, .unframed = { flip } });
    vertex (32.5, 32.5);
    show ();
    vertex (95.5, 64.5);
    vertex (79.5, 64.5);
    vertex (79.5, 32.5);
    close ();
    const auto &path
        = std::get<stroke> (_last (*editor.current (), target).value);
    check (path.closed && path.knots.size () == 3
           && path.knots.front ().point
                  == mask_point{ 95.5f / 128, 64.5f / 96 }
           && editor.revisions ().size () == rows + 1);
    send (undo{});
    click ("mask-path");
    show ();
    vertex (95.5, 64.5);
    vertex (79.5, 64.5);
    vertex (79.5, 32.5);
    std::ranges::reverse (image.stack);
    const auto reordered = cases::valid (image);
    send (apply_revision{ base, reordered });
    show ();
    close ();
    check (editor.current () == reordered);
    send (undo{});

    // a shared drawing belongs to the input before the mirror
    constexpr mask_id group{ 10 }, child{ 11 };
    image.stack = { { producer, exposure_settings{} },
                    mirror,
                    { target, exposure_settings{}, true, group } };
    image.masks = {
      { group, { target, mask_group{ { child, DT_MASKS_COMBINE_MAXIMUM } } } },
      { child,
        { producer, ellipse{ { 32.5f / 128, 48.5f / 96 }, .15f, .15f } } }
    };
    send (apply_revision{ base, cases::valid (image) });
    click ("mask-edit");
    show ({ .region = {}, .unframed = { flip } });
    _sample (canvas, "down", at (32.5, 48.5));
    check (editor.dragging () && editor.dragging ()->instance == target);
    show ();
    _sample (canvas, "motion", at (79.5, 48.5));
    check (std::get<ellipse> (editor.current ()->masks.at (child).value).center
           == mask_point{ 48.5f / 128, 48.5f / 96 });
    _sample (canvas, "up", at (79.5, 64.5));
    const auto &shared = editor.current ()->masks.at (child);
    const auto center = std::get<ellipse> (shared.value).center;
    std::println (stderr, "shared center {} {}", 128 * center.x,
                  96 * center.y);
    check (shared.producer == producer
           && std::abs (128 * center.x - 48.5f) < .001
           && std::abs (96 * center.y - 64.5f) < .001);

    // the prompt marker is independent of model availability and inference
    if (ai::inference_available ())
      {
        image.stack = { { producer, exposure_settings{} },
                        mirror,
                        { target, exposure_settings{} } };
        image.masks.clear ();
        send (apply_revision{ editor.accepted (), cases::valid (image) });
        click ("mask-object");
        const auto before = editor.accepted ();
        const render_options hidden{ .region = {}, .unframed = { flip } };
        const auto marker = [&] (double x)
          { return _brightness (canvas, at (x, 48.5)) != 0; };
        for (bool stale_press : { true, false })
          {
            show (stale_press ? hidden : render_options{});
            _sample (canvas, "down", at (32.5, 48.5));
            show (stale_press ? render_options{} : hidden);
            _sample (canvas, "up", at (32.5, 48.5));
            show ();
            check (!marker (32.5) && editor.current () == before);
          }
        _sample (canvas, "down", at (32.5, 48.5));
        show (hidden);
        _sample (canvas, "motion", at (32.5, 48.5));
        show ();
        _sample (canvas, "up", at (32.5, 48.5));
        check (!marker (32.5) && editor.current () == before);

        _sample (canvas, "down", at (95.5, 48.5));
        send (replace_settings{ producer, exposure_settings{ 1 } });
        _sample (canvas, "motion", at (91.5, 48.5));
        _sample (canvas, "up", at (91.5, 48.5));
        check (marker (95.5) && !marker (91.5) && !marker (32.5));
        send (set_enabled{ flip, false });
        show ();
        check (!marker (95.5) && !marker (32.5) && !editor.dragging ());
      }
  }
  gtk_window_destroy (window);
}
