/*
    This file is part of darktable,
    Copyright (C) 2027 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "tests/unit/INPUT/fixtures.h"
#include "tests/unit/PICKER_CONTROLS/widgets.h"
#include "tests/unit/support/edits.h"
#include "tests/unit/support/gtk_x11.h"
#include "tests/unit/support/profile.h"
#include "ui/panels/operation_gui.hpp"
#include "ui/views/darkroom.hpp"

#include <cmath>
#include <format>
#include <semaphore>

using namespace dt;
using cases::check;
using cases::wait;

namespace
{
constexpr int width = 640, height = 480;
constexpr instance_id tint{ 1 }, exposure{ 2 };

version_id
_photo (catalog_store &store, edit_events &events,
        const std::filesystem::path &file, const char *operation)
{
  {
    const auto output = cases::create_tiff (file);
    auto *tiff = output.get ();
    TIFFSetField (tiff, TIFFTAG_IMAGEWIDTH, width);
    TIFFSetField (tiff, TIFFTAG_IMAGELENGTH, height);
    TIFFSetField (tiff, TIFFTAG_PHOTOMETRIC, PHOTOMETRIC_RGB);
    TIFFSetField (tiff, TIFFTAG_BITSPERSAMPLE, 8);
    TIFFSetField (tiff, TIFFTAG_SAMPLESPERPIXEL, 3);
    TIFFSetField (tiff, TIFFTAG_PLANARCONFIG, PLANARCONFIG_CONTIG);
    constexpr std::array<unsigned char, 3> blue{ 56, 80, 104 },
        warm{ 208, 184, 160 };
    std::array<unsigned char, width * 3> row;
    for (int x = 0; x < width; ++x)
      std::ranges::copy (x < width / 2 ? blue : warm, row.begin () + x * 3);
    for (int y = 0; y < height; ++y)
      check (TIFFWriteScanline (tiff, row.data (), y) >= 0);
  }
  const auto id = import_source (store, events, file);
  auto doc = document_session::open (store, id);
  auto root = *doc.editor.current ();
  root.working = DT_COLORSPACE_LIN_REC709;
  root.stack = { { tint, defaults (operation) },
                 { exposure, defaults ("exposure") } };
  doc.editor.apply (cases::valid (root));
  check (doc.save (store, events));
  return id;
}

void
_click (GtkWidget *widget, double x, double y)
{
  check (gtk_widget_get_mapped (widget));
  const graphene_point_t local{ float (x), float (y) };
  graphene_point_t root;
  check (gtk_widget_compute_point (
      widget, GTK_WIDGET (gtk_widget_get_root (widget)), &local, &root));
  const int scale = gtk_widget_get_scale_factor (widget);
  cases::send (std::format ("mousemove --window %1 {} {} click 1",
                            std::lround (root.x * scale),
                            std::lround (root.y * scale)));
}

void
_click (GtkWidget *button)
{
  check (gtk_widget_is_sensitive (button));
  _click (button, gtk_widget_get_width (button) / 2.,
          gtk_widget_get_height (button) / 2.);
}

bool
_checked (GtkWidget *button)
{
  return gtk_widget_get_state_flags (button) & GTK_STATE_FLAG_CHECKED;
}

struct hsl
{
  float hue, saturation;
};

// HSL of the encoded TIFF triples and their independently decoded Rec.709
// values
constexpr hsl blue_code{ 7.f / 12, .3f }, warm_code{ 1.f / 12, 24.f / 71 };
constexpr hsl blue_linear{ .59811325f, .55560498f },
    warm_linear{ .07627528f, .28425884f };

void
_verify (const operation_values &params, const char *hue, const char *sat,
         hsl expected)
{
  const auto h = params.get (hue);
  const auto s = params.get (sat);
  g_print ("%s %s %.7f %s %.7f\n", params.name.c_str (), hue, h, sat, s);
  check (std::abs (h - expected.hue) < 1e-5f);
  check (std::abs (s - expected.saturation) < 1e-5f);
}

void
_run (darkroom &room, work_queue &queue, edit_events &events, version_id photo,
      version_id other, const char *operation)
{
  const auto settle = [&]
    {
      gtk_test_widget_wait_for_draw (room.canvas ());
      wait ([&] { return !room.busy (); });
      check (room.error ().empty ());
    };
  check (room.open (photo));
  wait ([&] { return room.current () && !room.busy (); });
  check (room.panels ()->focus (tint));
  settle ();
  const bool split = std::string_view (operation) == "splittoning";
  const bool colorize = std::string_view (operation) == "colorize";
  const char *hue = split ? "shadow_hue" : "hue";
  const char *sat = split ? "shadow_saturation" : "saturation";
  const auto source = colorize ? blue_code : blue_linear;
  const auto target = colorize ? warm_code : warm_linear;
  auto *hue_slider = room.panels ()->field (tint, hue);
  auto *sat_slider = room.panels ()->field (tint, sat);
  check (hue_slider && sat_slider);
  auto *button = gtk_widget_get_last_child (hue_slider);
  auto *picker = room.color_picker ();
  auto *add = cases::picker_widget (picker, "add sample");
  auto *global = cases::picker_widget (picker, "pick color from image");
  const auto image = room.current ();
  auto &editor = image->document.editor;
  int changes = 0;
  const auto observed = events.subscribe (
      [&] (const edit_event &event)
        {
          if (const auto *live = std::get_if<live_edit> (&event);
              live && live->session == editor.id ())
            ++changes;
        });
  const auto values
      = [&] { return find_instance (*editor.current (), tint)->params; };
  const auto pick = [&] (double x)
    {
      const auto map = present (canvas_mapping (room.canvas ()));
      const auto here = map.forward ({ x, height / 2. });
      _click (room.canvas (), here.x, here.y);
    };
  const auto receive = [&] (double x, hsl expected)
    {
      const int before = changes;
      pick (x);
      wait ([&] { return changes > before; });
      settle ();
      _verify (values (), hue, sat, expected);
      check (changes == before + 1);
      check (std::abs (gtk_spin_button_get_value (bauhaus::entry (hue_slider))
                       - expected.hue * 360)
             < .01);
      check (std::abs (gtk_spin_button_get_value (bauhaus::entry (sat_slider))
                       - expected.saturation * (split ? 1 : 100))
             < .01);
    };

  _click (button);
  settle ();
  receive (width / 4., source);
  receive (width * 3 / 4., target);
  const auto right = editor.current ();
  check (_checked (button) && find_instance (*right, tint)->enabled);
  const auto readout = [] (GtkWidget *row_button)
    {
      return std::string (gtk_label_get_text (
          GTK_LABEL (gtk_widget_get_prev_sibling (row_button))));
    };
  check (gtk_widget_is_sensitive (add));
  const auto primary = readout (add);
  check (!primary.empty ());
  _click (add);
  settle ();
  auto *saved = cases::picker_widget (picker, "lock sample");
  check (readout (saved) == primary);
  check (editor.current () == right && _checked (button));
  g_print ("%s mirrored and added %s\n", operation, primary.c_str ());

  receive (width / 4., source);
  const auto left = editor.current ();
  _click (button);
  settle ();
  check (!_checked (button) && !gtk_widget_is_sensitive (add));
  pick (width * 3 / 4.);
  settle ();
  check (editor.current () == left);
  _click (button);
  settle ();
  check (editor.current () == left && _checked (button));

  image->actions.send (editor.id (), undo{});
  settle ();
  check (editor.current () == right && !_checked (button));
  image->actions.send (editor.id (), redo{});
  settle ();
  check (editor.current () == left);
  _click (button);
  settle ();
  check (_checked (button));

  check (image->actions.send (
             editor.id (), set_exposure{ exposure, exposure_field::ev, .25f })
         == action_result::changed);
  settle ();
  check (!_checked (button)
         && values () == find_instance (*left, tint)->params);
  _click (button);
  settle ();
  receive (width * 3 / 4., target);

  GtkWidget *highlight = nullptr;
  if (split)
    {
      highlight = gtk_widget_get_last_child (
          room.panels ()->field (tint, "highlight_hue"));
      _click (highlight);
      settle ();
      check (!_checked (button) && _checked (highlight));
      for (const auto &[x, expected] :
           { std::pair{ width / 4., blue_linear },
             std::pair{ width * 3 / 4., warm_linear } })
        {
          const auto before = changes;
          pick (x);
          wait ([&] { return changes > before; });
          settle ();
          check (changes == before + 1 && _checked (highlight));
          _verify (values (), "highlight_hue", "highlight_saturation",
                   expected);
        }
      _verify (values (), hue, sat, warm_linear);
      auto *swatch = GTK_COLOR_DIALOG_BUTTON (
          gtk_widget_get_next_sibling (gtk_widget_get_parent (hue_slider)));
      const auto rgba = *gtk_color_dialog_button_get_rgba (swatch);
      check (std::abs (rgba.red - (.5f + .5f * warm_linear.saturation))
             < 1e-5f);
      check (std::abs (rgba.blue - (.5f - .5f * warm_linear.saturation))
             < 1e-5f);
    }

  _click (global);
  settle ();
  check (!_checked (button) && (!highlight || !_checked (highlight)));
  const auto before_global = editor.current ();
  pick (width * 3 / 4.);
  settle ();
  check (editor.current () == before_global && gtk_widget_is_sensitive (add));

  const auto while_pending = [&] (auto retire)
    {
      std::binary_semaphore entered (0), release (0);
      (void)queue.submit (
          [&] (std::stop_token)
            {
              entered.release ();
              release.acquire ();
            });
      entered.acquire ();
      _click (button);
      wait ([&] { return _checked (button) && room.busy (); });
      pick (width * 3 / 4.);
      // let the X events reach the mapped canvas while rendering is held
      cases::run_for (.1);
      retire ();
      release.release ();
      settle ();
      check (editor.current () == before_global);
    };
  while_pending ([&] { gtk_widget_set_visible (button, false); });
  check (!_checked (button));
  gtk_widget_set_visible (button, true);
  settle ();
  while_pending ([&] { check (room.open (other)); });
  check (room.current () != image
         && room.current ()->document.version ().id == other);
  g_print ("%s checked repeated picks, takeover and retirement\n", operation);
}
}

int
main ()
{
  cases::profile paths;
  g_autoptr (GtkApplication) app = gtk_application_new (
      "org.darktable.test.tint", G_APPLICATION_NON_UNIQUE);
  check (g_application_register (G_APPLICATION (app), nullptr, nullptr));
  g_log_set_writer_func (cases::popup_log, nullptr, nullptr);
  catalog_store store (paths.database);
  edit_events events;
  work_queue queue;
  const auto colorize
      = _photo (store, events, paths.output / "colorize.tif", "colorize");
  const auto graduated
      = _photo (store, events, paths.output / "graduated.tif", "graduatednd");
  const auto split
      = _photo (store, events, paths.output / "split.tif", "splittoning");
  darkroom room (app, store, events, queue);
  gtk_window_set_default_size (room.window (), 1200, 850);
  auto *picker = room.color_picker ();
  gtk_box_append (GTK_BOX (room.scopes ()), picker);
  _run (room, queue, events, colorize, graduated, "colorize");
  _run (room, queue, events, graduated, split, "graduatednd");
  _run (room, queue, events, split, colorize, "splittoning");
}
