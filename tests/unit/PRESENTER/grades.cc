/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "codecs/input.h"
#include "ops/colorbalancergb/settings.h"
#include "tests/unit/GTK_NATIVE/screen.h"
#include "tests/unit/INPUT/fixtures.h"
#include "tests/unit/support/profile.h"
#include "ui/bauhaus/controls.h"
#include "ui/views/darkroom.hpp"

#include <algorithm>
#include <bit>
#include <cmath>

using namespace dt;
using cases::check, cases::wait;

using strip = std::vector<std::uint32_t>;

static strip
_colors (GtkWidget *slider)
{
  auto *track = bauhaus::track (slider);
  wait (
      [&]
        {
          return gtk_widget_get_mapped (track)
                 && gtk_widget_get_width (track) > 64;
        });
  gtk_test_widget_wait_for_draw (track);
  const auto w = gtk_widget_get_width (track),
             h = gtk_widget_get_height (track);
  g_autoptr (GdkPaintable) image = gtk_widget_paintable_new (track);
  auto *snapshot = gtk_snapshot_new ();
  gdk_paintable_snapshot (image, snapshot, w, h);
  g_autoptr (GskRenderNode) node = gtk_snapshot_free_to_node (snapshot);
  check (node);
  strip pixels (w);
  auto *surface = cairo_image_surface_create_for_data (
      std::bit_cast<unsigned char *> (pixels.data ()), CAIRO_FORMAT_ARGB32, w,
      1, 4 * w);
  auto *cr = cairo_create (surface);
  cairo_translate (cr, 0, -h / 2);
  gsk_render_node_draw (node, cr);
  cairo_destroy (cr);
  cairo_surface_flush (surface);
  cairo_surface_destroy (surface);
  return pixels;
}

static int
_channel (std::uint32_t pixel, int c)
{
  return (pixel >> (16 - 8 * c)) & 255;
}

static void
_rotated (const strip &rgb, const strip &brg,
          std::source_location site = std::source_location::current ())
{
  check (rgb.size () == brg.size ());
  std::size_t colored = 0;
  for (std::size_t i = 0; i < rgb.size (); ++i)
    {
      const auto p = rgb[i];
      // the slider marker is drawn over the gradient
      const auto [low, high] = std::minmax (
          { _channel (p, 0), _channel (p, 1), _channel (p, 2) });
      if ((p >> 24) != 102 || high - low < 5)
        continue;
      ++colored;
      for (int c = 0; c < 3; ++c)
        check (std::abs (_channel (p, c) - _channel (brg[i], (c + 1) % 3))
               <= 2);
    }
  check (colored > 10, site);
}

int
main ()
{
  cases::profile paths;
  g_autoptr (GtkApplication) app = gtk_application_new (
      "org.darktable.test.gradients", G_APPLICATION_NON_UNIQUE);
  check (g_application_register (G_APPLICATION (app), nullptr, nullptr));
  catalog_store store (paths.database);
  edit_events events;
  work_queue workers{ 2 };
  const auto file = paths.output / "chart.tif";
  cases::write_chart (file);
  const auto photo = import_source (store, events, file);
  darkroom room (app, store, events, workers);
  room.set_panels (editor_panels ());
  check (room.open (photo));
  const auto settle = [&]
    {
      wait ([&] { return !room.busy (); });
      check (room.error ().empty ());
    };
  settle ();
  const auto monitor = [&] (dt_colorspaces_color_profile_type_t type)
    {
      room.set_monitor (bind_target (
          { DT_COLORSPACE_FILE, "", DT_INTENT_RELATIVE_COLORIMETRIC, 0, 203 },
          builtin_icc (type)));
      settle ();
    };
  const auto image = room.current ();
  auto &editor = image->document.editor;
  const auto show = [&] (std::string_view name)
    {
      check (room.add_operation (name));
      settle ();
      const auto &stack = editor.current ()->stack;
      const auto item = std::ranges::find_if (
          stack, [=] (const instance &i) { return i.params.name == name; });
      check (item != stack.end () && room.panels ()->focus (item->id));
      settle ();
      return item->id;
    };
  monitor (DT_COLORSPACE_SRGB);
  const auto primary = show ("primaries");
  auto *green = room.panels ()->field (primary, "green_purity");
  auto *hue = room.panels ()->field (primary, "red_hue");
  const auto before = editor.current ();
  const auto purity = _colors (green), colors = _colors (hue);
  monitor (DT_COLORSPACE_BRG);
  _rotated (purity, _colors (green));
  _rotated (colors, _colors (hue));
  check (editor.current () == before);
  monitor (DT_COLORSPACE_LIN_REC709);
  const auto linear = _colors (hue);
  check (linear.size () == colors.size ());
  for (std::size_t i = 0; i < linear.size (); ++i)
    {
      if ((colors[i] >> 24) != 102)
        continue;
      // sRGB and linear Rec.709 have identical colorants. undo the
      // gradient opacity before decoding the transfer function
      for (int c = 0; c < 3; ++c)
        {
          const double v = _channel (colors[i], c) / 102.;
          const double expected
              = v <= .04045 ? v / 12.92 : std::pow ((v + .055) / 1.055, 2.4);
          check (std::abs (_channel (linear[i], c) - 102 * expected) < 3.);
        }
    }
  monitor (DT_COLORSPACE_SRGB);
  const auto next = before->working == DT_COLORSPACE_LIN_REC709
                        ? DT_COLORSPACE_LIN_REC2020
                        : DT_COLORSPACE_LIN_REC709;
  check (image->actions.send (editor.id (), set_colors{ { .working = next } })
         == action_result::changed);
  settle ();
  check (_colors (green) != purity);
  const auto balance = show ("colorbalancergb");
  auto *angle = room.panels ()->field (balance, "global_H");
  auto *book = gtk_widget_get_ancestor (angle, GTK_TYPE_NOTEBOOK);
  gtk_notebook_set_current_page (GTK_NOTEBOOK (book), 1);
  auto *chroma = room.panels ()->field (balance, "shadows_C");
  const auto hues = _colors (angle), saturation = _colors (chroma);
  const auto saved = editor.current ();
  monitor (DT_COLORSPACE_BRG);
  _rotated (hues, _colors (angle));
  _rotated (saturation, _colors (chroma));
  check (editor.current () == saved);

  gtk_notebook_set_current_page (GTK_NOTEBOOK (book), 2);
  auto *pivot = room.panels ()->field (balance, "mask_gray_fulcrum");
  auto *mask = GTK_TOGGLE_BUTTON (gtk_widget_get_last_child (pivot));
  gtk_toggle_button_set_active (mask, true);
  const auto &spec = operation ("colorbalancergb");
  auto *canvas = room.canvas ();
  const auto density = gtk_widget_get_scale_factor (canvas);
  for (const auto zoom : { .5, 1., 1.5, 2., 4. })
    {
      set_magnification (canvas, { zoom_mode::fixed, zoom });
      settle ();
      const auto frame = room.view ()->accepted ();
      const auto &view = present (frame->request->options.view);
      const auto settings = present (spec.view->parse (view.fields))
                                .as<ops::colorbalancergb_view> ();
      check (settings.mask == 2 && settings.size == 8);
      const double pitch = zoom * settings.size / settings.scale;
      check (
          std::abs (pitch - 8 * std::max (1., zoom >= 2 ? zoom / density : 1.))
          < 1e-6);
      check (editor.current () == saved);
    }
}
