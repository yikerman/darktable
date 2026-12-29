/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ops/agx/settings.h"
#include "ops/channelmixerrgb/settings.h"
#include "ops/colorbalancergb/settings.h"
#include "ops/filmicrgb/settings.h"
#include "ops/negadoctor/settings.h"
#include "ops/spektrafilm/settings.h"
#include "ops/toneequal/settings.h"
#include "session/prepare_import.h"
#include "tests/unit/DESK/steps.h"
#include "tests/unit/INPUT/fixtures.h"
#include "tests/unit/OP_spektrafilm/fixture.h"
#include "tests/unit/RAW_INPUT_CONTROLS/fixture.h"
#include "tests/unit/support/gtk_x11.h"
#include "tests/unit/support/profile.h"
#include "ui/gui/shortcuts.hpp"
#include "ui/libs/utility.hpp"

#include <format>

using namespace dt;
using namespace dt::cases;
using namespace dt::ops;

namespace
{
using effect = shortcut_effect;
using site = std::source_location;

void
_markers ()
{
  int changes = 0;
  auto *s = bauhaus::slider ("gain", { .max = 1, .digits = 5 }, 0,
                             [&] (drag_phase, double) { ++changes; });
  const auto slider = gtk::hold (s);
  bauhaus::set_value (s, .001);
  check (!bauhaus::changed (s));
  bauhaus::set_value (s, .0011);
  check (bauhaus::changed (s));
  bauhaus::set_value (s, .0011, { .max = 1, .reset = .0011, .digits = 5 });
  check (!bauhaus::changed (s));
  bauhaus::set_value (s, .0001,
                      { .max = 1, .digits = 5, .logarithmic = true });
  check (bauhaus::changed (s));
  bauhaus::set_value (s, .5, { .max = 3, .soft_min = .5, .soft_max = 2.5 });
  check (bauhaus::changed (s));
  auto *c = bauhaus::chooser (
      "mode", { { 21, "first" }, { 14, "second" } }, 21,
      [&] (int) { ++changes; }, 14);
  const auto choice = gtk::hold (c);
  check (bauhaus::changed (c));
  bauhaus::set_choices (c, { { 14, "second" }, { 21, "first" } }, 14, 14);
  check (!bauhaus::changed (c) && !changes);
}

struct panel_test
{
  desk &d;
  const char *name;
  panel_stack &panels = *d.editor ()->panels ();
  edit_session &editor = d.editor ()->current ()->document.editor;
  edit_actions &actions = d.editor ()->current ()->actions;
  instance_id id = present (panels.prepare (name));

  GtkWidget *
  field (const char *key, site at = site::current ()) const
  {
    auto *w = panels.field (id, key);
    check (w, at);
    return w;
  }

  GtkNotebook *
  book (const char *key) const
  {
    return GTK_NOTEBOOK (
        gtk_widget_get_ancestor (field (key), GTK_TYPE_NOTEBOOK));
  }

  void
  press (const char *target, effect how = effect::activate, int which = 0,
         site at = site::current ()) const
  {
    constexpr inputs::control key{ inputs::kind::key, GDK_KEY_F8 };
    shortcuts::store (d, { { key, { target, name, how, which } } });
    const auto keys = shortcuts::service (d);
    check (keys->dispatch ({ key, inputs::phase::press })
               && keys->dispatch ({ key, inputs::phase::release })
               && !editor.dragging (),
           at);
  }

  void
  inactive (const char *target, effect how = effect::activate,
            site at = site::current ()) const
  {
    constexpr inputs::control key{ inputs::kind::key, GDK_KEY_F8 };
    shortcuts::store (d, { { key, { target, name, how } } });
    check (!shortcuts::service (d)->dispatch ({ key, inputs::phase::press }),
           at);
  }

  void
  pointer (const char *key, const char *action,
           site at = site::current ()) const
  {
    auto *w = field (key);
    check (gtk_widget_get_mapped (w), at);
    gtk_test_widget_wait_for_draw (w);
    auto *root = GTK_WIDGET (d.window ());
    graphene_rect_t rect;
    auto *view = gtk_widget_get_ancestor (w, GTK_TYPE_SCROLLED_WINDOW);
    auto *position
        = gtk_scrolled_window_get_vadjustment (GTK_SCROLLED_WINDOW (view));
    check (gtk_widget_compute_bounds (w, view, &rect), at);
    const auto top = gtk_adjustment_get_value (position) + rect.origin.y;
    gtk_adjustment_clamp_page (position, top, top + rect.size.height);
    gtk_test_widget_wait_for_draw (w);
    check (gtk_widget_compute_bounds (w, root, &rect), at);
    const float x = rect.origin.x + .5f * rect.size.width,
                y = rect.origin.y + .5f * rect.size.height;
    auto *hit = gtk_widget_pick (root, x, y, GTK_PICK_DEFAULT);
    check (hit && (hit == w || gtk_widget_is_ancestor (hit, w)), at);
    const int scale = gtk_widget_get_scale_factor (w);
    send (std::format ("windowfocus --sync mousemove --window %1 {} {} {}",
                       int (scale * x), int (scale * y), action));
    run_for (.08);
  }

  settings
  current () const
  {
    return present (editor.control (id)).params;
  }

  void
  set (settings p, site at = site::current ()) const
  {
    check (actions.send (editor.id (), replace_settings{ id, std::move (p) })
               == action_result::changed,
           at);
  }
};

bool
_marked (GtkNotebook *book, int index)
{
  auto *page = gtk_notebook_get_nth_page (book, index);
  return gtk_widget_has_css_class (gtk_notebook_get_tab_label (book, page),
                                   "changed");
}

void
_tone (desk &d)
{
  panel_test tone{ d, "toneequal" };
  check (tone.panels.toggle (tone.name, tone.id));
  run_for (.4);
  auto *book = tone.book ("page/simple");
  check (book && !gtk_widget_get_focusable (GTK_WIDGET (book)));
  const auto page = [&] { return gtk_notebook_get_current_page (book); };
  const auto before = tone.editor.current ();
  auto *view = GTK_SCROLLED_WINDOW (
      gtk_widget_get_ancestor (GTK_WIDGET (book), GTK_TYPE_SCROLLED_WINDOW));
  auto *scroll = gtk_scrolled_window_get_vadjustment (view);
  const auto position = gtk_adjustment_get_value (scroll);
  auto *focus = d.editor ()->canvas ();
  check (gtk_widget_grab_focus (focus));
  tone.pointer ("page/simple", "click 5");
  check (page () == 1 && gtk_adjustment_get_value (scroll) == position
         && gtk_window_get_focus (GTK_WINDOW (d.window ())) == focus);
  tone.pointer ("page/advanced",
                "keydown ctrl keydown alt click 5 keyup alt keyup ctrl");
  check (page () == 1 && gtk_adjustment_get_value (scroll) > position);
  tone.pointer ("page/advanced", "keydown Shift click 5 keyup Shift");
  check (page () == 2);
  tone.pointer ("page/masking", "click 5");
  check (page () == 2);
  tone.pointer ("page/masking", "keydown ctrl click 4 keyup ctrl");
  check (page () == 1);
  shortcuts::store (d, { { { inputs::kind::key, GDK_KEY_F8 },
                           { "page/masking", tone.name, effect::down } } });
  send ("windowfocus --sync key F8");
  wait ([&] { return page () == 0; });
  d.settings ().set_text ("darkroom/ui", "sidebar_scroll_default", "true");
  d.panels ().configure ();
  const auto advanced = gtk_adjustment_get_value (scroll);
  tone.pointer ("page/simple", "click 5");
  check (page () == 0 && gtk_adjustment_get_value (scroll) > advanced);
  tone.pointer ("page/simple",
                "keydown ctrl keydown alt click 5 keyup alt keyup ctrl");
  check (page () == 1);
  tone.pointer ("page/advanced", "keydown ctrl keydown alt keydown shift "
                                 "click 4 keyup shift keyup alt keyup ctrl");
  check (page () == 0);
  d.settings ().set_text ("darkroom/ui", "sidebar_scroll_default", "false");
  d.panels ().configure ();
  check (gtk_widget_grab_focus (focus));
  tone.pointer ("page/advanced", "click 1");
  check (page () == 1
         && gtk_window_get_focus (GTK_WINDOW (d.window ())) == focus);
  tone.press ("page/advanced", effect::down);
  check (page () == 0 && tone.editor.current () == before);
  run_for (.5); // let the preceding single click finish
  toneequal_settings p;
  p.bands[0] = -.45f;
  p.bands[1] = 1.25f;
  p.smoothing = -.42f;
  p.feathering = 1.5f;
  tone.set (p);
  check (_marked (book, 0) && !_marked (book, 1) && _marked (book, 2));
  const auto edited = tone.editor.current ();
  tone.pointer ("page/simple", "click --repeat 2 --delay 50 1");
  p.bands = {};
  check (tone.current () == settings (p) && !_marked (book, 0)
         && page () == 0);
  check (d.run ("undo") && tone.editor.current () == edited
         && _marked (book, 0));
  tone.press ("page/advanced", effect::reset);
  p.bands[0] = -.45f;
  p.bands[1] = 1.25f;
  p.smoothing = 0;
  check (tone.current () == settings (p) && page () == 0);
  for (const auto action :
       { "click --repeat 2 --delay 50 2", "click --repeat 2 --delay 50 3",
         "keydown Shift click --repeat 2 --delay 50 1 keyup Shift" })
    {
      p.bands[0] -= .1f;
      tone.set (p);
      tone.pointer ("page/simple", action);
      p.bands = {};
      check (tone.current () == settings (p));
    }

  p.contrast_boost = 1;
  tone.set (p);
  check (_marked (book, 1));
  p.details = toneequal_filter::none;
  tone.set (p);
  check (!_marked (book, 1));
  tone.press ("page/advanced", effect::reset);
  p.contrast_boost = 0;
  check (tone.current () == settings (p));
}

void
_mixer (desk &d)
{
  panel_test m{ d, "channelmixerrgb" };
  check (m.panels.toggle (m.name, m.id));
  run_for (.4);
  auto *book = m.book ("page/G");
  auto initial = m.current ();
  auto p = initial;
  p.fields.at ("red_r") = -.1f;
  m.set (p);
  constexpr mask_id plane{ 23 };
  check (
      m.actions.send (m.editor.id (),
                      set_masks{ m.id, plane, { { plane, { m.id, .5f } } } })
      == action_result::changed);
  const auto blank = m.editor.current ();
  m.press ("page/G");
  const auto token = m.actions.begin (m.editor.id (), m.id);
  check (bool (token));
  p.fields.at ("green_r") = -1.294f;
  p.fields.at ("green_g") = -.462f;
  p.fields.at ("normalize_green") = true;
  check (m.actions.send (m.editor.id (), replace_settings{ m.id, p, token })
         == action_result::changed);
  check (m.actions.send (m.editor.id (), end_drag{ *token, false })
         == action_result::changed);
  const auto drag = m.editor.current ();
  check (_marked (book, 1) && _marked (book, 2));
  m.press ("page/R");
  m.press ("page/G", effect::reset);
  check (gtk_notebook_get_current_page (book) == 1 && !_marked (book, 2)
         && _marked (book, 1) && *m.editor.current () == *blank);
  check (d.run ("undo") && m.editor.current () == drag && _marked (book, 2));
  check (d.run ("redo") && *m.editor.current () == *blank);
  check (d.run ("undo") && m.editor.current () == drag);
  m.pointer ("page/G", "click --repeat 2 --delay 50 1");
  check (gtk_notebook_get_current_page (book) == 2
         && *m.editor.current () == *blank);
  check (d.run ("undo") && m.editor.current () == drag && d.run ("undo")
         && m.editor.current () == blank);
  const auto unchanged = m.editor.current ();
  m.press ("page/G", effect::reset);
  check (m.editor.current () == unchanged);
  check (d.editor ()->add_operation ("channelmixerrgb"));
  const auto other = present (
      shortcuts::resolve (d, { "page/G", m.name, effect::activate, -1 }));
  check (other != m.id && m.panels.focus (other));
  const auto held = gtk::hold (m.panels.field (other, "page/R"));
  m.press ("page/gray", effect::activate, 1);
  check (gtk_notebook_get_current_page (book) == 6);
  check (d.run ("undo") && m.editor.current () == unchanged);
  check (!gtk::attached<tab_address> (held.get ())
         && !shortcuts::pointed (d, held.get ()));
}

void
_illuminant (desk &d)
{
  panel_test mixer{ d, "channelmixerrgb" };
  const auto temperature = [&]
    { return mixer.current ().as<channelmixerrgb_settings> ().temperature; };
  auto *source = GTK_DROP_DOWN (mixer.field ("illuminant"));
  auto *slider = bauhaus::entry (mixer.field ("temperature"));
  gtk_drop_down_set_selected (source, int (scene_illuminant::black_body));
  gtk_spin_button_set_value (slider, 3900);
  gtk_drop_down_set_selected (source, int (scene_illuminant::daylight));
  gtk_spin_button_set_value (slider, 7600);
  check (temperature () == 7600);
  mixer.press ("page/CAT", effect::reset);
  check (temperature () == 5003);
  gtk_drop_down_set_selected (source, int (scene_illuminant::black_body));
  check (temperature () == 3900);
  gtk_drop_down_set_selected (source, int (scene_illuminant::daylight));
  check (temperature () == 5003);
}

void
_reconstruct (desk &d)
{
  panel_test film{ d, "filmicrgb" };
  check (film.panels.toggle (film.name, film.id));
  run_for (.4);
  const auto pristine = film.editor.current ();
  auto *white = film.field ("white_point_source");
  const auto initial_track = bauhaus::visible_limits (white);
  check (initial_track.soft_min == 2 && initial_track.soft_max == 8);
  film.pointer ("white_point_source", "click 2");
  check (bauhaus::visible_limits (white).soft_max == 16);
  film.press ("page/scene", effect::reset);
  check (bauhaus::visible_limits (white) == initial_track
         && film.editor.current () == pristine);
  auto p = film.current ().as<filmicrgb_settings> ();
  const auto initial = p;
  p.reconstruct_feather = 1.25f;
  p.reconstruct_threshold = -1;
  p.reconstruct_structure_vs_texture = 50;
  p.contrast = 1.2f;
  film.set (p);
  const auto before = film.editor.current ();
  film.press ("page/reconstruct", effect::reset);
  auto expected = initial;
  expected.contrast = p.contrast;
  check (film.current () == settings (expected));
  check (d.run ("undo") && before == film.editor.current ());
}
void
_channels (desk &d)
{
  for (const auto &[name, key] : { std::pair{ "rgbcurve", "curve_autoscale" },
                                   { "rgblevels", "mode" },
                                   { "tonecurve", "space" } })
    {
      const bool lab = std::string_view (name) == "tonecurve";
      const auto *last = lab ? "channel/b" : "channel/blue";
      panel_test m{ d, name };
      const auto before = m.editor.current ();
      auto *target = m.field (last);
      const auto selected = [&]
        {
          if (GTK_IS_TOGGLE_BUTTON (target))
            return gtk_toggle_button_get_active (GTK_TOGGLE_BUTTON (target))
                       ? 2
                       : 0;
          return gtk_notebook_get_current_page (m.book (last));
        };
      check (!gtk_widget_is_visible (target));
      m.press (last);
      check (selected () == 2 && m.editor.current () == before);
      gtk_drop_down_set_selected (GTK_DROP_DOWN (m.field (key)), 1);
      check (selected () == 0);
      const auto after = m.editor.current ();
      m.press (last);
      m.press (last, effect::reset);
      check (selected () == 2 && m.editor.current () == after);
    }

  for (const auto &[name, key] : { std::pair{ "atrous", "channel/edges" },
                                   { "colorzones", "channel/hue" },
                                   { "colorequal", "page/brightness" },
                                   { "satcurvergb", "page/brilliance" },
                                   { "rawdenoise", "channel/blue" },
                                   { "denoiseprofile", "channel/blue" } })
    {
      panel_test m{ d, name };
      if (std::string_view (name) == "denoiseprofile")
        {
          auto *rgb = m.book (key);
          auto *mode = GTK_DROP_DOWN (m.field ("wavelet_color_mode"));
          gtk_drop_down_set_selected (mode, 1);
          check (!gtk_widget_get_visible (GTK_WIDGET (rgb)));
          m.inactive (key);
          check (gtk_notebook_get_current_page (rgb) == 0);
          gtk_drop_down_set_selected (mode, 0);
        }
      const auto before = m.editor.current ();
      auto *book = m.book (key);
      const bool channels = std::string_view (key) == "channel/blue";
      check (bool (gtk_widget_get_focusable (GTK_WIDGET (book))) == channels);
      if (channels)
        {
          m.press ("channel/red");
          check (gtk_notebook_get_current_page (book) == 1);
          m.press ("channel/green");
          check (gtk_notebook_get_current_page (book) == 2);
          m.press ("channel/all");
          check (gtk_notebook_get_current_page (book) == 0);
        }
      m.press (key);
      const int last = gtk_notebook_get_n_pages (book) - 1;
      check (gtk_notebook_get_current_page (book) == last);
      m.press (key, effect::up);
      check (gtk_notebook_get_current_page (book) == last);
      m.press (key, effect::down);
      m.press (key, effect::reset);
      check (gtk_notebook_get_current_page (book) == last - 1
             && m.editor.current () == before);
    }
}

void
_sections (desk &d)
{
  constexpr auto group = "plugins/darkroom/colorbalancergb";
  d.settings ().set_text (group, "checker/size", "15");
  panel_test grading{ d, "colorbalancergb" };
  auto grade = grading.current ().as<colorbalancergb_settings> ();
  grade.contrast = .15f;
  grade.global_H = 169.f;
  grade.gray_fulcrum = .4f;
  grading.set (grade);
  grading.press ("page/masks", effect::reset);
  grade.gray_fulcrum = colorbalancergb_settings{}.gray_fulcrum;
  check (grading.current () == settings (grade)
         && d.settings ().text (group, "checker/size") == "8");
  grading.press ("page/4 ways", effect::reset);
  grade.global_H = 0;
  check (grading.current () == settings (grade));
  grading.press ("page/master", effect::reset);
  check (grading.current () == settings (colorbalancergb_settings{}));
  d.settings ().set_text ("plugins/darkroom/agx", "enable_curve_tab", "true");
  panel_test agx{ d, "agx" };
  auto a = agx.current ().as<agx_settings> ();
  a.slope = .85f;
  a.black_ev = -8;
  a.primaries.disabled = true;
  a.primaries.boost = .8f;
  agx.set (a);
  const auto modified = agx.editor.current ();
  agx.press ("page/curve", effect::reset);
  check (agx.editor.current () == modified);
  agx.press ("page/primaries", effect::reset);
  a.primaries.disabled = false;
  check (agx.current () == settings (a));
  a.set_range (agx_settings{}.black_ev, a.white_ev);
  agx.press ("page/settings", effect::reset);
  check (agx.current () == settings (a));

  panel_test film{ d, "negadoctor" };
  auto p = film.current ().as<negadoctor_settings> ();
  p.stock = film_stock::monochrome;
  p.base.fill (.6f);
  p.dmax = 3;
  p.shadows[0] = 1.1f;
  film.set (p);
  const auto before = film.editor.current ();
  film.press ("page/film properties", effect::reset);
  const auto reset = film.current ().as<negadoctor_settings> ();
  check (reset.stock == p.stock && reset.dmax == negadoctor_settings{}.dmax
         && reset.substrate () == negadoctor_settings::rgb{ 1, 1, 1 }
         && reset.shadows == p.shadows);
  check (d.run ("undo") && film.editor.current () == before);
}

void
_spectral (desk &d)
{
  panel_test spectral{ d, "spektrafilm" };
  spectral.inactive ("page/grain");
  spectral.inactive ("page/grain", effect::reset);
  check (gtk_notebook_get_current_page (spectral.book ("page/grain")) == 0);
  check (spectral.panels.toggle (spectral.name, spectral.id));
  wait ([&] { return gtk_widget_get_mapped (spectral.field ("page/grain")); });
  auto *focus = d.editor ()->canvas ();
  check (gtk_widget_grab_focus (focus));
  const auto print = spectral.editor.current ();
  spectral.pointer ("page/print", "click --repeat 2 --delay 50 1");
  check (gtk_notebook_get_current_page (spectral.book ("page/print")) == 1
         && gtk_window_get_focus (GTK_WINDOW (d.window ())) == focus
         && print == spectral.editor.current ());
  auto q = spectral.current ().as<spektrafilm_settings> ();
  q.grain_on = false;
  q.grain_granularity = 1.25f;
  q.halation_on = false;
  q.scatter_scale = 1.5f;
  spectral.set (q);
  const auto disabled = spectral.editor.current ();
  spectral.press ("page/film", effect::reset);
  check (spectral.editor.current () == disabled);
  spectral.press ("page/grain", effect::reset);
  q.grain_on = true;
  check (spectral.current () == settings (q));
  spectral.press ("page/halation", effect::reset);
  q.halation_on = true;
  check (spectral.current () == settings (q));
  auto *button = spectral.field ("print_auto_exposure");
  check (gtk_widget_grab_focus (button)
         && gtk_window_get_focus (GTK_WINDOW (d.window ())) == button);
}

}

int
main ()
{
  profile paths;
  write_film (paths.home / "data" / "darktable" / "spektrafilm");
  g_set_prgname ("darktable");
  g_set_application_name ("darktable");
  g_autoptr (GtkApplication) app = gtk_application_new (
      "org.darktable.test.tabgestures", G_APPLICATION_NON_UNIQUE);
  check (g_application_register (G_APPLICATION (app), nullptr, nullptr));
  g_log_set_writer_func (popup_log, nullptr, nullptr);
  g_object_set (gtk_settings_get_default (), "gtk-enable-animations", false,
                nullptr);
  _markers ();
  check (shortcuts::name ({ "page/simple", "toneequal" })
         == "tone equalizer / page / simple");
  check (shortcuts::name ({ "channel/red", "rawdenoise" })
         == "raw denoise / channel / red");
  desktop d (app, paths.database);
  const auto file = paths.output / "bayer.dng";
  write_sensor (file, { input_kind::bayer });
  const auto version = import_photos (d.store (), d.events (),
                                      std::array{ prepare_import (file) })
                           .front ();
  wait ([&] { return !d.busy () && d.browse ().size () == 1; });
  check (d.open (version));
  wait ([&] { return d.editor () && d.editor ()->current () && !d.busy (); },
        15);
  auto *window = GTK_WIDGET (d.window ());
  const int scale = gtk_widget_get_scale_factor (window);
  send (std::format ("windowsize %1 {} {}", 1440 * scale, 960 * scale));
  wait (
      [&]
        {
          return gtk_widget_get_width (window) == 1440
                 && gtk_widget_get_height (window) == 960;
        });
  _tone (d);
  _mixer (d);
  _reconstruct (d);
  _channels (d);
  _sections (d);
  const auto image = d.editor ()->current ();
  const auto saved = image->document.editor.accepted ();
  auto *panels = d.editor ()->panels ();
  const auto id = present (panels->prepare ("toneequal"));
  const auto old = gtk::hold (panels->field (id, "page/simple"));
  const auto other = paths.output / "other.tif";
  write_chart (other);
  const auto second = import_photos (d.store (), d.events (),
                                     std::array{ prepare_import (other) })
                          .front ();
  const auto reopen = [&] (version_id target)
    {
      check (d.open (target));
      wait (
          [&]
            {
              return d.editor () && d.editor ()->current ()
                     && d.editor ()->current ()->document.version ().id
                            == target
                     && !d.busy ();
            },
          15);
    };
  reopen (second);
  _illuminant (d);
  check (!gtk::attached<tab_address> (old.get ())
         && !shortcuts::pointed (d, old.get ()));
  reopen (version);
  check (*d.editor ()->current ()->document.editor.accepted () == *saved);
  _spectral (d);
  d.close ();
  wait ([&] { return !d.window (); }, 15);
}
