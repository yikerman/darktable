/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ops/ashift/settings.h"
#include "ops/borders/settings.h"
#include "ops/crop/settings.h"
#include "ops/flip/settings.h"
#include "runtime/delivery.h"
#include "session/prepare_import.h"
#include "tests/unit/DESK/steps.h"
#include "tests/unit/RECIPES/menu.h"
#include "tests/unit/support/edits.h"
#include "tests/unit/support/gtk_x11.h"
#include "tests/unit/support/profile.h"
#include "ui/gui/guides.hpp"

#include <cmath>
#include <cstring>
#include <fstream>
#include <utility>

using namespace dt;
using namespace dt::cases;

namespace
{
GtkCheckButton *
_guide (panel_stack &panels, instance_id id)
{
  auto *parent = panels.control (id);
  while (!gtk_widget_has_css_class (parent, "module"))
    parent = gtk_widget_get_parent (parent);
  auto *toggle = find (parent,
                       [] (GtkWidget *w)
                         {
                           return GTK_IS_CHECK_BUTTON (w)
                                  && !g_strcmp0 (gtk_check_button_get_label (
                                                     GTK_CHECK_BUTTON (w)),
                                                 "show guides");
                         });
  check (toggle);
  return GTK_CHECK_BUTTON (toggle);
}

std::vector<unsigned char>
_snapshot (GtkWidget *canvas)
{
  gtk_test_widget_wait_for_draw (canvas);
  const int width = gtk_widget_get_width (canvas),
            height = gtk_widget_get_height (canvas);
  g_autoptr (GdkPaintable) image = gtk_widget_paintable_new (canvas);
  auto *snapshot = gtk_snapshot_new ();
  gdk_paintable_snapshot (image, GDK_SNAPSHOT (snapshot), width, height);
  g_autoptr (GskRenderNode) node = gtk_snapshot_free_to_node (snapshot);
  check (node);
  std::vector<unsigned char> data (4 * width * height);
  auto *surface = cairo_image_surface_create_for_data (
      data.data (), CAIRO_FORMAT_ARGB32, width, height, width * 4);
  auto *cr = cairo_create (surface);
  gsk_render_node_draw (node, cr);
  cairo_destroy (cr);
  cairo_surface_destroy (surface);
  return data;
}

std::vector<float>
_export (darkroom &room)
{
  const auto &document = room.current ()->document;
  const auto root = document.editor.accepted ();
  const auto original = room.displayed_original ();
  const auto area = photo_bounds (*root, *original);
  const auto request = capture_request (
      root, document.resources,
      { .region = area, .purpose = render_purpose::export_file });
  const auto result
      = deliver_pixels (*request, evaluate_photo (request, *original));
  const auto &pixels = std::get<image_buffer> (result.pixels);
  std::vector<float> codes;
  for (int y = area.y; y < area.y + area.height; ++y)
    for (int x = area.x; x < area.x + area.width; ++x)
      for (int c = 0; c < pixels.channels (); ++c)
        codes.push_back (pixels (x, y, c));
  return codes;
}

// the configured grid has just one vertical line, halfway across the visible
// crop
void
_line (desk &d, instance_id id, pixel_rect frame, pixel_rect area)
{
  auto &room = *d.editor ();
  auto &panels = *room.panels ();
  auto &editor = room.current ()->document.editor;
  const auto accepted = editor.current ();
  const auto count = editor.revisions ().size ();
  check (panels.focus (id));
  auto *canvas = room.canvas ();
  wait (
      [&]
        {
          return !d.busy () && canvas_mapping (canvas)
                 && canvas_mapping (canvas)->bounds == frame;
        });
  auto *toggle = _guide (panels, id);
  check (toggle && !gtk_check_button_get_active (toggle));
  // let transient tool hints fade before comparing individual guide pixels
  auto plain = _snapshot (canvas);
  if (editor.control (id)->params.name == crop_settings::name)
    wait (
        [&]
          {
            run_for (.08);
            const auto previous = std::exchange (plain, _snapshot (canvas));
            return previous == plain;
          });
  const auto codes = _export (room);
  gtk_check_button_set_active (toggle, true);
  const auto local = _snapshot (canvas);
  const auto map = *canvas_mapping (canvas);
  const auto a = map.forward ({ area.x - .5 + area.width * .5, area.y - .5 });
  const auto b = map.forward (
      { area.x - .5 + area.width * .5, area.y + area.height - .5 });
  const int width = gtk_widget_get_width (canvas);
  int changed = 0;
  for (std::size_t i = 0; i < plain.size (); i += 4)
    if (std::memcmp (plain.data () + i, local.data () + i, 4))
      {
        const auto x = int (i / 4) % width, y = int (i / 4) / width;
        check (std::abs (x + .5 - a.x) <= 1 && y >= a.y - 1 && y <= b.y);
        ++changed;
      }
  check (changed >= (b.y - a.y) / 2);
  check (d.run ("guides"));
  check (local == _snapshot (canvas));
  check (_export (room) == codes);
  gtk_check_button_set_active (toggle, false);
  check (local == _snapshot (canvas));
  check (d.run ("guides"));
  check (plain == _snapshot (canvas));
  check (editor.current () == accepted
         && editor.revisions ().size () == count);
}

void
_modules (desk &d)
{
  auto &room = *d.editor ();
  auto &panels = *room.panels ();
  auto &editor = room.current ()->document.editor;
  const auto accepted = editor.current ();
  const auto count = editor.revisions ().size ();
  auto &settings = d.settings ();
  settings.set (guide_type, int (guide_kind::grid));
  settings.set (guide_color, 1);
  settings.set (guide_vertical, 1);
  settings.set (guide_horizontal, 0);
  settings.set (guide_subdivisions, 0);
  constexpr pixel_rect frame{ 0, 0, 160, 96 };
  for (const auto *name : { "flip", "lens", "borders", "crop", "ashift" })
    {
      const auto id = panels.prepare (name);
      check (id && panels.focus (*id));
      _line (d, *id, frame, frame);
      if (std::string_view (name) == "crop")
        {
          set_magnification (room.canvas (), { zoom_mode::fixed, .5 });
          _line (d, *id, { 0, 0, 80, 48 }, { 0, 0, 80, 48 });
          set_magnification (room.canvas (), { zoom_mode::fixed, 2 });
        }
      auto *toggle = _guide (panels, *id);
      auto *row = gtk_widget_get_parent (GTK_WIDGET (toggle));
      settings.set (show_guide_controls, false);
      room.configure_inspection ();
      check (!gtk_widget_get_visible (row));
      auto *menu = panels.menu (*id);
      check (menu && activate_preset (menu, "show guides"));
      settings.set (show_guide_controls, true);
      room.configure_inspection ();
      check (gtk_widget_get_visible (row));
      check (gtk_check_button_get_active (toggle));
      check (
          settings.text (std::string ("guides/darkroom/") + name, "autoshow")
          == "1");
      check (!settings.get (show_guides));
      check (panels.toggle (name, *id));
      check (!panels.focused ());
      check (!panels.frame_guides ());
      check (panels.focus (*id) && gtk_check_button_get_active (toggle));
      settings.save ();
      check (settings_store (settings.file ())
                 .text (std::string ("guides/darkroom/") + name, "autoshow")
             == "1");
      gtk_check_button_set_active (toggle, false);
      check (editor.current () == accepted
             && editor.revisions ().size () == count);
    }
}

void
_lens (desk &d)
{
  auto &room = *d.editor ();
  auto &panels = *room.panels ();
  const auto id = panels.prepare ("lens").value ();
  check (panels.focus (id));
  auto *toggle = _guide (panels, id);
  gtk_check_button_set_active (toggle, true);
  check (canvas_free (room.canvas ()));
  auto *strength = panels.field (id, "v_strength");
  gtk_spin_button_set_value (bauhaus::entry (strength), 50);
  auto *mask = GTK_TOGGLE_BUTTON (gtk_widget_get_last_child (strength));
  gtk_toggle_button_set_active (mask, true);
  check (!canvas_free (room.canvas ()));
  check (panels.reset (id) && !gtk_toggle_button_get_active (mask)
         && gtk_check_button_get_active (toggle));
  check (canvas_free (room.canvas ()));
}

void
_frames (desk &d)
{
  auto &room = *d.editor ();
  auto &editor = room.current ()->document.editor;
  auto image = *editor.current ();
  constexpr instance_id flip{ 101 }, crop{ 102 }, turn{ 103 };
  image.stack = { { flip, ops::flip_settings{ ops::orientation::upright } },
                  { crop, crop_settings{ .left = .125f,
                                         .top = .125f,
                                         .right = .775f,
                                         .bottom = .75f } } };
  check (room.panels ()->apply_recipe (valid (image), {}));
  _line (d, crop, { 0, 0, 160, 96 }, { 20, 12, 104, 60 });
  set_magnification (room.canvas (), { zoom_mode::fixed, .5 });
  _line (d, crop, { 0, 0, 80, 48 }, { 10, 6, 52, 30 });
  set_magnification (room.canvas (), { zoom_mode::fixed, 2 });
  check (room.current ()->actions.send (
             editor.id (), orient_photo{ flip, ops::orientation::right, 1 })
         == action_result::changed);
  _line (d, crop, { 0, 0, 96, 160 }, { 24, 20, 60, 104 });
  check (d.run ("undo"));
  _line (d, crop, { 0, 0, 160, 96 }, { 20, 12, 104, 60 });

  std::swap (image.stack[0], image.stack[1]);
  image.stack.back ().params = ops::flip_settings{ ops::orientation::right };
  check (room.panels ()->apply_recipe (valid (image), {}));
  _line (d, crop, { 0, 0, 160, 96 }, { 20, 12, 104, 60 });

  image.stack
      = { { turn,
            ops::ashift_settings{ .rotation = 90, .cl = .25f, .cr = .875f } },
          { crop, crop_settings{ .right = .5f } } };
  check (room.panels ()->apply_recipe (valid (image), {}));
  _line (d, turn, { 0, 0, 96, 160 }, { 24, 0, 60, 160 });
  room.set_proof (
      bind_target ({ DT_COLORSPACE_SRGB, "", DT_INTENT_PERCEPTUAL, 0, 203 }));
  _line (d, turn, { 0, 0, 30, 160 }, { 0, 0, 30, 160 });
  room.set_proof ({});
  _line (d, turn, { 0, 0, 96, 160 }, { 24, 0, 60, 160 });
}

void
_before_framing (desk &d)
{
  auto &room = *d.editor ();
  auto &panels = *room.panels ();
  auto &editor = room.current ()->document.editor;
  auto image = *editor.current ();
  d.settings ().set_text ("plugins/darkroom/crop", "ratio_d", "13");
  d.settings ().set_text ("plugins/darkroom/crop", "ratio_n", "7");
  image.stack = { { { 104 },
                    ops::borders_settings{
                        .aspect = 2,
                        .orientation = ops::border_orientation::portrait } } };
  check (panels.apply_recipe (valid (image), {}));
  const auto id = panels.prepare ("crop").value ();
  const auto &crop = present (editor.control (id)).params.as<crop_settings> ();
  check (crop.ratio == proportion{ 13, 7 });
  _line (d, id, { 0, 0, 160, 96 }, { 2, 6, 156, 84 });
}
}

int
main ()
{
  profile paths;
  g_set_prgname ("darktable");
  g_set_application_name ("darktable");
  g_autoptr (GtkApplication) app = gtk_application_new (
      "org.darktable.test.frameguides", G_APPLICATION_NON_UNIQUE);
  check (g_application_register (G_APPLICATION (app), nullptr, nullptr));
  g_log_set_writer_func (popup_log, nullptr, nullptr);
  g_object_set (gtk_settings_get_default (), "gtk-enable-animations", false,
                nullptr);
  const auto file = paths.output / "landscape.ppm";
  std::ofstream (file, std::ios::binary) << "P6\n160 96\n255\n"
                                         << std::string (160 * 96 * 3, 'z');
  desktop d (app, paths.database);
  const auto photo = import_source (d.store (), d.events (), file);
  wait ([&] { return !d.busy () && d.browse ().size () == 1; });
  check (d.open (photo));
  wait ([&] { return !d.busy () && d.editor ()->current (); });
  set_magnification (d.editor ()->canvas (), { zoom_mode::fixed, 2 });
  _modules (d);
  _lens (d);
  _frames (d);
  const auto stale = gtk::hold (_guide (*d.editor ()->panels (), { 103 }));
  _before_framing (d);
  d.close ();
  wait ([&] { return !d.window (); });
  gtk_check_button_set_active (stale.get (), true);
  check (d.settings ().text ("guides/darkroom/ashift", "autoshow") == "0");
}
