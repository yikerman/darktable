/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ops/cacorrect/settings.h"
#include "ops/demosaic/settings.h"
#include "ops/highlights/settings.h"
#include "ops/hotpixels/settings.h"
#include "ops/rawdenoise/settings.h"
#include "ops/rawprepare/settings.h"
#include "session/prepare_import.h"
#include "tests/unit/DESK/steps.h"
#include "tests/unit/RAW_INPUT_CONTROLS/fixture.h"
#include "tests/unit/support/edits.h"
#include "tests/unit/support/gtk_x11.h"
#include "tests/unit/support/profile.h"
#include "ui/gui/shortcuts.hpp"

#include <array>
#include <cmath>
#include <format>

using namespace dt;
using namespace dt::cases;
using namespace dt::ops;

namespace
{
using effect = shortcut_effect;
using inputs::kind;
using inputs::phase;
constexpr inputs::control key{ kind::key, GDK_KEY_F8 }, axis{ kind::axis, 1 };
using site = std::source_location;

struct panel
{
  desk &d;
  const char *operation;
  darkroom &room = *d.editor ();
  panel_stack &panels = *room.panels ();
  edit_session &editor = room.current ()->document.editor;
  instance_id id = present (panels.prepare (operation));

  GtkWidget *
  field (const char *name, effect expected = effect::edit,
         site at = site::current ()) const
  {
    auto *widget = panels.field (id, name, field_lookup::active);
    check (widget, at);
    auto *hit = bauhaus::is_slider (widget) ? bauhaus::track (widget) : widget;
    check (shortcuts::pointed (d, hit)
               == shortcut_target{ name, operation, expected },
           at);
    return widget;
  }

  void
  press (const char *name, effect action, double value = 1, int instance = 0,
         site at = site::current ()) const
  {
    shortcuts::store (
        d, { { key, { name, operation, action, instance, value } } });
    auto ctl = shortcuts::service (d);
    check (ctl->dispatch ({ key, phase::press })
               && ctl->dispatch ({ key, phase::release })
               && !editor.dragging (),
           at);
  }

  void
  inactive (const char *name, effect action, site at = site::current ()) const
  {
    auto *widget = panels.field (id, name);
    check (!shortcuts::pointed (d, widget), at);
    const auto before = editor.current ();
    shortcuts::store (d, { { key, { name, operation, action } } });
    check (!shortcuts::service (d)->dispatch ({ key, phase::press })
               && editor.current () == before && !editor.dragging (),
           at);
  }

  auto
  current (site at = site::current ()) const
  {
    return present (editor.control (id), at).params;
  }
};

double
_value (GtkWidget *widget)
{
  return gtk_spin_button_get_value (bauhaus::entry (widget));
}

void
_levels (desk &d)
{
  const panel raw{ d, "rawprepare" };
  const auto read = [&] { return raw.current ().as<rawprepare_settings> (); };
  const auto initial = raw.editor.current ();
  constexpr std::array black{ "black/0", "black/1", "black/2", "black/3" };
  constexpr std::array crop{ "left", "top", "right", "bottom" };
  constexpr std::array values{ 256, 192, 128, 64 };
  constexpr std::array margins{ 3, 1, 1, 1 };
  for (int i = 0; i < 4; ++i)
    {
      auto *slider = raw.field (black[i]);
      check (_value (slider) == values[i]);
      raw.press (black[i], effect::up, 2, 1);
      check (read ().levels->black[i] == values[i] + 2
             && _value (slider) == values[i] + 2);
      raw.press (black[i], effect::reset);
      check (_value (slider) == values[i]);
      auto *margin = raw.field (crop[i]);
      check (_value (margin) == margins[i]);
      raw.press (crop[i], effect::up, i + 1);
      check ((*read ().borders)[i] == margins[i] + i + 1);
      raw.press (crop[i], effect::reset);
      check (_value (margin) == margins[i]);
    }
  check (read ().levels == raw_levels{ { 256, 192, 128, 64 }, 4160 }
         && read ().borders == margins);
  auto *white = raw.field ("white");
  raw.press ("white", effect::down);
  check (_value (white) == 4159 && read ().levels->white == 4159);
  raw.press ("white", effect::reset);
  check (_value (white) == 4160);

  auto *first = raw.field ("black/0");
  check (bauhaus::visible_limits (first).max == 65534);
  const auto before = raw.editor.current ();
  for (double v : { -1., 32767.5, 65535. })
    raw.press ("black/0", effect::set, v);
  raw.press ("white", effect::set, 65536);
  raw.press ("left", effect::set, 90);
  gtk_spin_button_set_value (bauhaus::entry (first), 32767.5);
  check (raw.editor.current () == before && _value (first) == 256);

  auto legacy = read ();
  legacy.levels->black[0] = 65534.5f;
  check (raw.room.current ()->actions.send (raw.editor.id (),
                                            replace_settings{ raw.id, legacy })
         == action_result::changed);
  check (_value (first) == 65534.5 && read () == legacy);
  check (d.run ("undo") && raw.editor.current () == before);
  raw.press ("white", effect::set, 0);
  check (read ().levels->white == 0
         && gtk_widget_get_visible (gtk_widget_get_next_sibling (white)));
  check (d.run ("undo") && raw.editor.current () == before);
  shortcuts::store (d, { { key, { "black/0", "rawprepare", effect::edit } } });
  const auto typing
      = [&] { return GTK_IS_EDITABLE (gtk_window_get_focus (d.window ())); };
  const auto enter = [&] (const char *keys)
    {
      send ("windowfocus --sync key F8");
      wait (typing);
      send (std::format ("key {} Return", keys));
      wait ([&] { return !typing () && !raw.editor.dragging (); });
    };
  enter ("3 2 7 6 7 period 5");
  enter ("6 5 5 3 5");
  check (raw.editor.current () == before && _value (first) == 256);
  enter ("4 0 9 5");
  check (_value (first) == 4095 && d.run ("undo")
         && raw.editor.current () == before);

  for (const auto *key : { "gain/red", "gain/green", "gain/blue" })
    {
      auto *gain = raw.field (key);
      const auto reference = _value (gain);
      raw.press (key, effect::set, 1.75);
      check (_value (gain) == 1.75);
      raw.press (key, effect::reset);
      check (_value (gain) == reference);
    }
  raw.inactive ("gain/fourth", effect::up);
  raw.press ("gain/blue", effect::set, 2);
  raw.field ("reset_gains", effect::activate);
  raw.press ("reset_gains", effect::activate);
  check (!read ().reference_gains);
  check (d.run ("undo") && (*read ().reference_gains)[2] == 2);
  raw.field ("flat_field");
  raw.press ("flat_field", effect::down);
  check (!read ().flat_field);
  raw.press ("flat_field", effect::reset);
  check (read ().flat_field);

  const auto prior = raw.editor.current ();
  const auto ctl = shortcuts::service (d);
  shortcuts::store (d,
                    { { axis, { "black/2", "rawprepare", effect::edit } } });
  check (ctl->dispatch ({ axis, phase::move, 7 })
         && ctl->dispatch ({ axis, phase::move, 4 })
         && raw.editor.accepted () == prior
         && read ().levels->black[2] == 139);
  check (ctl->dispatch ({ axis, phase::release }) && d.run ("undo")
         && raw.editor.current () == prior && d.run ("redo")
         && read ().levels->black[2] == 139);
  raw.press ("bottom", effect::up, 2);
  check ((*read ().borders)[3] == 3 && raw.editor.current () != initial);
}

void
_switches (desk &d)
{
  for (const auto &[op, name] : { std::pair{ "cacorrect", "avoidshift" },
                                  std::pair{ "hotpixels", "permissive" },
                                  std::pair{ "hotpixels", "markfixed" } })
    {
      const panel p{ d, op };
      auto *button = GTK_CHECK_BUTTON (p.field (name, effect::toggle));
      const auto before = p.editor.current ();
      p.press (name, effect::toggle);
      check (p.current ().get<bool> (name)
             && gtk_check_button_get_active (button));
      const auto edited = p.editor.current ();
      p.press (name, effect::on);
      check (p.editor.current () == edited && d.run ("undo")
             && p.editor.current () == before);
      check (d.run ("redo") && p.editor.current () == edited);
      button = GTK_CHECK_BUTTON (p.field (name, effect::toggle));
      p.press (name, effect::reset);
      check (!p.current ().get<bool> (name)
             && !gtk_check_button_get_active (button));
      p.press (name, effect::on);
    }
  const panel ca{ d, "cacorrect" };
  auto *passes = GTK_DROP_DOWN (ca.field ("iterations"));
  ca.press ("iterations", effect::up);
  check (ca.current ().as<cacorrect_settings> ().iterations
             == cacorrect_settings::passes::three
         && gtk_drop_down_get_selected (passes) == 2);
  ca.press ("iterations", effect::reset);
  check (gtk_drop_down_get_selected (passes) == 1);
}

void
_channels (desk &d)
{
  const panel noise{ d, "rawdenoise" };
  const auto before = noise.editor.current ();
  auto *graph = noise.field ("graph", effect::activate);
  auto *tabs = GTK_NOTEBOOK (gtk_widget_get_prev_sibling (graph));
  constexpr std::array names{ "channel/all", "channel/red", "channel/green",
                              "channel/blue" };
  for (int i : { 1, 3, 0, 2 })
    {
      noise.field (names[i], effect::activate);
      noise.press (names[i], effect::activate);
      check (gtk_notebook_get_current_page (tabs) == i);
    }
  noise.press ("channel/all", effect::up);
  check (gtk_notebook_get_current_page (tabs) == 3);
  noise.press ("channel/blue", effect::down);
  check (shortcut_feedback (d, "raw denoise / channel : G"));
  noise.press ("channel/blue", effect::reset);
  check (shortcut_feedback (d, "raw denoise / channel : B reset"));
  noise.press ("graph", effect::activate);
  check (gtk_notebook_get_current_page (tabs) == 2
         && d.settings ().text ("plugins/darkroom/rawdenoise", "gui_channel")
                == "2"
         && noise.editor.current () == before
         && shortcut_feedback (d, "raw denoise / graph : not active"));
  auto *threshold = noise.field ("threshold");
  noise.press ("threshold", effect::up);
  check (noise.current ().as<rawdenoise_settings> ().threshold == .011f
         && std::abs (_value (threshold) - .011) < 1e-7);
  const auto single = noise.editor.current ();
  check (noise.room.add_operation ("rawdenoise"));
  const shortcut_target first{ "channel/red", "rawdenoise", effect::activate,
                               1 };
  const auto one = present (shortcuts::resolve (d, first));
  const auto two = present (shortcuts::resolve (
      d, { "channel/red", "rawdenoise", effect::activate, -1 }));
  check (one != two && noise.panels.focus (two));
  d.settings ().set_text ("accel", "assign_instance", "1");
  auto *red = noise.panels.field (one, first.name);
  check (shortcuts::pointed (d, red) == first);
  const auto selected = [&] (instance_id id)
    {
      auto *target = noise.panels.field (id, "graph");
      return gtk_notebook_get_current_page (
          GTK_NOTEBOOK (gtk_widget_get_prev_sibling (target)));
    };
  noise.press ("channel/red", effect::activate, 1, 1);
  check (selected (one) == 1 && selected (two) == 2);
  noise.press ("channel/green", effect::activate, 1, 1);
  d.settings ().set_text ("accel", "assign_instance", "0");
  check (d.run ("undo") && noise.editor.current () == single);
}

GtkToggleButton *
_mask (const panel &p, const char *name, const operation_view &expected,
       site at = site::current ())
{
  auto *slider = p.field (name, effect::edit, at);
  const auto key = std::string (name) + "/button";
  auto *button = p.field (key.c_str (), effect::toggle, at);
  check (button == gtk_widget_get_last_child (slider), at);
  const auto before = p.editor.current ();
  p.press (key.c_str (), effect::on);
  check (shortcut_feedback (p.d, "button on"), at);
  wait ([&] { return !p.room.busy (); }, 20, at);
  auto *active = GTK_TOGGLE_BUTTON (button);
  check (p.editor.current () == before && gtk_toggle_button_get_active (active)
             && p.room.view ()->accepted ()->request->options.view == expected,
         at);
  return active;
}

void
_demosaic (desk &d)
{
  const panel p{ d, "demosaic" };
  check (p.panels.focus (p.id));
  p.inactive ("dual_threshold/button", effect::toggle);
  p.inactive ("radius/button", effect::activate);
  p.inactive ("iterations", effect::up);
  p.field ("method");
  p.press ("method", effect::set, int (reconstruction::rcd_dual));
  const auto show = [&] (const char *key, demosaic_mask mask)
    {
      return _mask (p, key,
                    view_of<demosaic_settings> (p.id, demosaic_view{ mask }));
    };
  auto *dual = show ("dual_threshold", demosaic_mask::dual);
  auto *sharpen = p.field ("sharpen", effect::toggle);
  auto *window = GTK_WIDGET (d.window ());
  const int scale = gtk_widget_get_scale_factor (window);
  send (std::format ("windowsize %1 {} {}", 1240 * scale, 930 * scale));
  wait ([&] { return gtk_widget_get_height (window) >= 900; });
  graphene_rect_t bounds;
  wait (
      [&]
        {
          if (!gtk_widget_compute_bounds (sharpen, window, &bounds))
            return false;
          auto *hit = gtk_widget_pick (
              window, bounds.origin.x + bounds.size.width / 2,
              bounds.origin.y + bounds.size.height / 2, GTK_PICK_DEFAULT);
          return shortcuts::pointed (d, hit)
                 == shortcut_target{ "sharpen", "demosaic", effect::toggle };
        });
  const auto pointer
      = std::format ("mousemove --window %1 {} {} ",
                     int ((bounds.origin.x + bounds.size.width / 2) * scale),
                     int ((bounds.origin.y + bounds.size.height / 2) * scale));
  send (pointer + "click 1");
  wait (
      [&]
        { return gtk_check_button_get_active (GTK_CHECK_BUTTON (sharpen)); });
  run_for (.5);
  send (pointer + "click --repeat 2 --delay 80 1");
  wait (
      [&]
        {
          return !p.room.busy ()
                 && !gtk_check_button_get_active (GTK_CHECK_BUTTON (sharpen));
        });
  check (gtk_widget_grab_focus (p.room.canvas ()));
  p.press ("sharpen", effect::on);
  check (!gtk_toggle_button_get_active (dual));
  auto *contrast = show ("sensitivity", demosaic_mask::contrast);
  auto *radius = show ("boost", demosaic_mask::radius);
  check (!gtk_toggle_button_get_active (contrast));
  p.press ("boost/button", effect::off);
  check (!gtk_toggle_button_get_active (radius));
  p.press ("radius", effect::set, .9);
  const auto before = p.editor.current ();
  p.field ("radius/button", effect::activate);
  p.press ("radius/button", effect::activate);
  wait ([&] { return !p.room.busy () && p.editor.current () != before; }, 20);
  check (p.current ().as<demosaic_settings> ().radius != .9f && d.run ("undo")
         && p.editor.current () == before);
  p.press ("method", effect::up, 2);
  check (p.current ().as<demosaic_settings> ().method
             == reconstruction::monochrome
         && !p.panels.available ("cacorrect")
         && !p.panels.available ("highlights"));
  p.inactive ("sharpen", effect::on);
  const panel raw{ d, "rawprepare" };
  raw.inactive ("black/1", effect::up);
  auto *black = raw.field ("black/0");
  raw.press ("black/0", effect::set, 77);
  check (raw.current ().as<rawprepare_settings> ().levels->black
         == std::array{ 77.f, 77.f, 77.f, 77.f });
  raw.press ("black/0", effect::reset);
  check (_value (black) == 160
         && raw.current ().as<rawprepare_settings> ().levels->black
                == std::array{ 160.f, 160.f, 160.f, 160.f });
  p.press ("method", effect::reset);
  check (p.current ().as<demosaic_settings> ().method == reconstruction::rcd
         && p.panels.available ("cacorrect")
         && p.panels.available ("highlights"));
  raw.press ("black/0", effect::reset);
  check (_value (black) == 256);
}

void
_highlights (desk &d)
{
  const panel p{ d, "highlights" };
  check (p.panels.focus (p.id));
  p.field ("mode");
  p.press ("mode", effect::set, int (highlight_method::segments));
  p.inactive ("strength/button", effect::toggle);
  const auto show = [&] (const char *key, highlight_mask mask)
    {
      return _mask (
          p, key,
          view_of<highlights_settings> (p.id, highlights_view{ mask }));
    };
  auto *last = show ("clip", highlight_mask::clipped);
  check (p.panels.focus (step<rawprepare_settings> (*p.editor.current ()).id)
         && !gtk_toggle_button_get_active (last));
  check (p.panels.focus (p.id));
  for (const auto &[name, mask] :
       { std::pair{ "combine", highlight_mask::combine },
         std::pair{ "candidating", highlight_mask::candidating } })
    {
      auto *active = show (name, mask);
      check (!gtk_toggle_button_get_active (last));
      last = active;
    }
  p.press ("recovery", effect::up);
  auto *strength = show ("strength", highlight_mask::strength);
  p.press ("recovery", effect::reset);
  check (!gtk_toggle_button_get_active (strength));
  p.press ("mode", effect::reset);
  auto *clipped = show ("clip", highlight_mask::clipped);
  p.panels.reset (p.id);
  check (!gtk_toggle_button_get_active (clipped));
  check (p.current ().as<highlights_settings> ().mode
         == highlight_method::opposed);
  p.inactive ("combine/button", effect::toggle);
  p.inactive ("recovery", effect::up);
  p.press ("clip", effect::down);
}

void
_unavailable (desk &d, shortcut_target target, site at = site::current ())
{
  auto &room = *d.editor ();
  auto &editor = room.current ()->document.editor;
  const auto initial = editor.current ();
  check (!room.panels ()->available (target.operation), at);
  shortcuts::store (d, { { key, target } });
  auto ctl = shortcuts::service (d);
  check (ctl->dispatch ({ key, phase::press })
             && ctl->dispatch ({ key, phase::release })
             && editor.current () == initial && !editor.dragging (),
         at);
}
}

int
main ()
{
  profile paths;
  g_set_prgname ("darktable");
  g_set_application_name ("darktable");
  g_autoptr (GtkApplication) app = gtk_application_new (
      "org.darktable.test.sensoractions", G_APPLICATION_NON_UNIQUE);
  check (g_application_register (G_APPLICATION (app), nullptr, nullptr));
  g_log_set_writer_func (popup_log, nullptr, nullptr);
  g_object_set (gtk_settings_get_default (), "gtk-enable-animations", false,
                nullptr);
  desktop d (app, paths.database);
  d.settings ().set (allow_editing_crop, true);
  const auto &out = paths.output;
  write_sensor (out / "bayer.dng", { input_kind::bayer }, sensor_signal,
                [] (TIFF *t) { flat_field (t, { 0 }); });
  write_sensor (out / "mono.dng", { input_kind::monochrome });
  write_sensor (out / "four.dng", { input_kind::four_color });
  write_sensor (out / "float.dng", { input_kind::bayer, 32, true });
  write_linear (out / "linear.dng");
  write_chart (out / "rgb.tif");
  write_mosaic (out / "xtrans.dng", true);
  const auto versions
      = import_photos (d.store (), d.events (),
                       std::array{ prepare_import (out / "bayer.dng"),
                                   prepare_import (out / "mono.dng"),
                                   prepare_import (out / "four.dng"),
                                   prepare_import (out / "float.dng"),
                                   prepare_import (out / "linear.dng"),
                                   prepare_import (out / "rgb.tif"),
                                   prepare_import (out / "xtrans.dng") });
  wait ([&] { return !d.busy () && d.browse ().size () == versions.size (); });
  const auto open = [&] (unsigned index)
    {
      check (d.open (versions[index]));
      wait (
          [&]
            {
              return d.editor () && d.editor ()->current () && !d.busy ()
                     && d.editor ()->current ()->document.version ().id
                            == versions[index];
            },
          20);
      check (gtk_widget_grab_focus (d.editor ()->canvas ()));
    };

  open (0);
  _levels (d);
  _switches (d);
  _channels (d);
  _demosaic (d);
  _highlights (d);
  const auto image = d.editor ()->current ();
  const auto accepted = image->document.editor.accepted ();
  const panel raw{ d, "rawprepare" };
  auto old = gtk::hold (raw.field ("black/0"));
  auto old_eye = gtk::hold (
      panel{ d, "highlights" }.field ("clip/button", effect::toggle));
  auto old_tab = gtk::hold (gtk_widget_get_prev_sibling (
      panel{ d, "rawdenoise" }.field ("graph", effect::activate)));
  shortcuts::store (d,
                    { { axis, { "black/0", "rawprepare", effect::edit } } });
  check (shortcuts::service (d)->dispatch ({ axis, phase::move, 5 })
         && image->document.editor.current () != accepted);
  d.settings ().set (allow_editing_crop, false);
  open (1);
  check (image->document.editor.current () == accepted
         && !image->document.editor.dragging ()
         && !shortcuts::pointed (d, old.get ()));
  const panel mono{ d, "rawprepare" };
  mono.inactive ("left", effect::up);
  mono.inactive ("black/1", effect::up);
  mono.inactive ("gain/red", effect::up);
  auto *linked = mono.field ("black/0");
  check (_value (linked) == 160);
  mono.press ("black/0", effect::up);
  const auto saved = mono.editor.current ();
  gtk_spin_button_set_value (bauhaus::entry (old.get ()), 55);
  gtk_toggle_button_set_active (GTK_TOGGLE_BUTTON (old_eye.get ()), true);
  gtk_notebook_set_current_page (GTK_NOTEBOOK (old_tab.get ()), 1);
  check (mono.editor.current () == saved && _value (linked) == 161
         && d.settings ().text ("plugins/darkroom/rawdenoise", "gui_channel")
                == "2");
  _unavailable (d, { "clip/button", "highlights", effect::toggle });
  _unavailable (d, { "avoidshift", "cacorrect", effect::toggle });
  _unavailable (d, { "channel/red", "rawdenoise", effect::activate });

  open (2);
  const panel four{ d, "rawprepare" };
  four.field ("gain/fourth");
  four.press ("gain/fourth", effect::set, 1.125);
  check (four.current ().as<rawprepare_settings> ().reference_gains->at (3)
         == 1.125f);
  panel{ d, "demosaic" }.inactive ("sharpen", effect::toggle);
  open (3);
  const panel floating{ d, "rawprepare" };
  floating.press ("black/0", effect::set, .0625);
  check (floating.current ().as<rawprepare_settings> ().levels->black[0]
         == .0625f);
  open (4);
  const panel linear{ d, "rawprepare" };
  linear.inactive ("black/3", effect::up);
  linear.press ("black/0", effect::set, 100);
  check (linear.current ().as<rawprepare_settings> ().levels->black
         == std::array{ 100.f, 128.f, 192.f, 140.f });
  _unavailable (d, { "markfixed", "hotpixels", effect::toggle });
  open (5);
  _unavailable (d, { "black/0", "rawprepare", effect::up });
  _unavailable (d, { "radius/button", "demosaic", effect::activate });
  open (6);
  const panel fuji{ d, "demosaic" };
  const auto original = fuji.editor.current ();
  d.settings ().override ("plugins/darkroom/demosaic/fdc_xover_iso=3200");
  fuji.press ("method", effect::set, int (reconstruction::fdc));
  const auto fdc = fuji.current ().as<demosaic_settings> ();
  check (fdc.method == reconstruction::fdc && fdc.fdc_iso == 3200);
  fuji.inactive ("fdc_iso", effect::up);
  check (d.run ("undo") && fuji.editor.current () == original);
  open (0);
  const auto reopened = d.editor ()->current ();
  check (*reopened->document.editor.current () == *accepted);
  gtk_spin_button_set_value (bauhaus::entry (old.get ()), 42);
  gtk_notebook_set_current_page (GTK_NOTEBOOK (old_tab.get ()), 3);
  check (*reopened->document.editor.current () == *accepted
         && d.settings ().text ("plugins/darkroom/rawdenoise", "gui_channel")
                == "2");
  d.close ();
  wait ([&] { return !d.window (); });
  check (*document_session::open (d.store (), versions[0]).editor.current ()
             == *accepted
         && *document_session::open (d.store (), versions[1]).editor.current ()
                == *saved);
}
