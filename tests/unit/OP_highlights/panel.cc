/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ops/highlights/settings.h"
#include "session/prepare_import.h"
#include "tests/unit/RAW_INPUT_CONTROLS/fixture.h"
#include "tests/unit/support/profile.h"
#include "ui/gtk_ffi.hpp"
#include "ui/views/darkroom.hpp"

#include <algorithm>
#include <fstream>
#include <source_location>

using namespace dt;
using namespace dt::ops;

static void
_check (bool ok, std::source_location at = std::source_location::current ())
{
  if (!ok)
    g_error ("failed line %u", at.line ());
}

int
main ()
{
  cases::profile paths;
  auto *app = gtk_application_new ("org.darktable.test.highlights",
                                   G_APPLICATION_NON_UNIQUE);
  _check (g_application_register (G_APPLICATION (app), nullptr, nullptr));
  {
    catalog_store store (paths.database);
    edit_events events;
    work_queue workers{ 2 };
    const auto raw = paths.home / "raw.dng", xtrans = paths.home / "fuji.dng",
               rgb = paths.home / "rgb.ppm",
               linear = paths.home / "linear.dng",
               four = paths.home / "four.dng";
    cases::write_mosaic (raw, false);
    cases::write_mosaic (xtrans, true);
    cases::write_linear (linear);
    cases::write_sensor (four, { input_kind::four_color });
    std::ofstream (rgb, std::ios::binary) << "P6\n2 2\n255\nabcdefghijkl";
    const auto versions = import_photos (
        store, events,
        std::array{ prepare_import (raw), prepare_import (xtrans),
                    prepare_import (rgb), prepare_import (linear),
                    prepare_import (four) });
    darkroom room (app, store, events, workers);
    const auto wait = [&]
      {
        while (room.busy ())
          g_main_context_iteration (nullptr, true);
        _check (room.error ().empty ());
      };
    const auto current
        = [&] { return room.current ()->document.editor.current (); };
    const auto id = [&]
      {
        const auto image = current ();
        const auto it = std::ranges::find_if (
            image->stack, [] (const instance &i)
              { return i.params.is<highlights_settings> (); });
        _check (it != image->stack.end ());
        return it->id;
      };
    const auto settings = [&]
      {
        return find_instance (*current (), id ())
            ->params.as<highlights_settings> ();
      };
    const auto field = [&] (const char *name)
      {
        auto *widget = room.panels ()->field (id (), name);
        _check (widget);
        return widget;
      };
    const auto mode = [&] { return GTK_DROP_DOWN (field ("mode")); };
    constexpr std::array bayer{ "inpaint opposed", "reconstruct in LCh",
                                "clip highlights", "segmentation based",
                                "guided laplacians" };
    constexpr std::array linear_raw{ "inpaint opposed", "clip highlights" };
    constexpr std::array only_clip{ "clip highlights" };
    const auto open
        = [&] (int i, std::span<const char *const> names, guint selected)
      {
        _check (room.open (versions[i]));
        wait ();
        if (i == 2)
          {
            _check (room.add_operation ("highlights"));
            wait ();
          }
        _check (room.panels ()->focus (id ()));
        auto *model = gtk_drop_down_get_model (mode ());
        _check (g_list_model_get_n_items (model) == names.size ());
        _check (gtk_drop_down_get_selected (mode ()) == selected);
        _check (bauhaus::visible_limits (field ("clip")).digits == 3);
        for (guint j = 0; j < names.size (); ++j)
          _check (std::string_view (
                      gtk_string_list_get_string (GTK_STRING_LIST (model), j))
                  == names[j]);
      };
    open (0, bayer, 0);
    _check (settings ().mode == highlight_method::opposed);
    for (guint m : { 1u, 2u, 4u, 3u })
      {
        gtk_drop_down_set_selected (mode (), m);
        wait ();
        _check (gtk_widget_get_visible (field ("combine")) == (m == 3));
        _check (gtk_widget_get_visible (field ("scales")) == (m == 4));
        _check (gtk_widget_get_visible (field ("iterations")) == (m == 4));
        _check (gtk_widget_get_visible (field ("solid_color")) == (m == 4));
      }
    _check (!gtk_widget_get_visible (field ("strength")));
    auto *recovery = GTK_DROP_DOWN (field ("recovery"));
    gtk_drop_down_set_selected (recovery, 1);
    wait ();
    _check (gtk_widget_get_visible (field ("noise_level"))
            && gtk_widget_get_visible (field ("strength")));
    const auto toggle = [&] (const char *name)
      { return GTK_TOGGLE_BUTTON (gtk_widget_get_last_child (field (name))); };
    const auto check_view = [&] (const char *name)
      {
        const auto saved = current ();
        auto *button = toggle (name);
        for (bool active : { true, false })
          {
            gtk_toggle_button_set_active (button, active);
            wait ();
            const auto &frame = *room.view ()->accepted ()->frame;
            _check (current () == saved && frame.mask_displayed == active
                    && frame.monitor_codes.has_value () == active);
          }
      };
    for (const auto *name : { "clip", "combine", "candidating", "strength" })
      check_view (name);
    auto *clip = toggle ("clip"), *strength = toggle ("strength");
    const auto before = current ();
    gtk_toggle_button_set_active (clip, true);
    _check (gtk_toggle_button_get_active (clip));
    gtk_toggle_button_set_active (strength, true);
    _check (gtk_toggle_button_get_active (strength)
            && !gtk_toggle_button_get_active (clip));
    _check (*current () == *before);
    gtk_drop_down_set_selected (recovery, 0);
    wait ();
    _check (!gtk_toggle_button_get_active (strength)
            && !room.view ()->accepted ()->frame->mask_displayed);

    const highlights_settings kept{ .mode = highlight_method::laplacian,
                                    .clip = .625f,
                                    .iterations = 2 };
    save_preset (store, "check", { kept, { "mode", "clip", "iterations" } });
    _check (room.panels ()->preset (id (), "check"));
    wait ();
    _check (settings () == kept && gtk_drop_down_get_selected (mode ()) == 4);
    _check (room.panels ()->reset (id ()));
    wait ();
    _check (settings ()
            == highlights_settings{ .mode = highlight_method::opposed });
    gtk_toggle_button_set_active (clip, true);
    room.history (false);
    wait ();
    _check (settings () == kept && room.save ());
    _check (!gtk_toggle_button_get_active (clip)
            && !room.view ()->accepted ()->frame->mask_displayed);
    auto old = gtk::hold (mode ());
    auto old_clip = gtk::hold (clip);
    open (1, std::span (bayer).first (4), 0);
    gtk_drop_down_set_selected (old.get (), 1);
    gtk_toggle_button_set_active (old_clip.get (), true);
    _check (settings ().mode == highlight_method::opposed);
    gtk_drop_down_set_selected (mode (), 3);
    wait ();
    _check (settings ().mode == highlight_method::segments && room.save ());
    check_view ("clip");
    open (2, only_clip, 0);
    check_view ("clip");
    _check (settings ().mode == highlight_method::clip);
    open (4, only_clip, 0);
    check_view ("clip");
    _check (settings ().mode == highlight_method::clip);
    open (3, linear_raw, 0);
    _check (settings ().mode == highlight_method::opposed
            && find_instance (*current (), id ())->enabled);
    _check (
        !room.view ()->accepted ()->frame->readings.at (id ()).as<bool> ());
    for (auto *key : { "iterations", "scales", "solid_color", "combine",
                       "candidating", "recovery", "strength", "noise_level" })
      _check (!gtk_widget_get_visible (field (key)));
    auto *mark = toggle ("clip");
    const auto original = current ();
    gtk_toggle_button_set_active (mark, true);
    wait ();
    _check (gtk_toggle_button_get_active (mark) && current () == original);
    _check (room.view ()->accepted ()->frame->mask_displayed);
    gtk_drop_down_set_selected (mode (), 1);
    wait ();
    _check (!gtk_toggle_button_get_active (mark)
            && settings ().mode == highlight_method::clip && room.save ());
    open (0, bayer, 4);
    _check (settings () == kept);
    open (1, std::span (bayer).first (4), 3);
    _check (settings ().mode == highlight_method::segments);
    open (3, linear_raw, 1);
    _check (settings ().mode == highlight_method::clip);
    _check (room.panels ()->preset (id (), "check"));
    wait ();
    _check (settings () == kept && gtk_drop_down_get_selected (mode ()) == 0
            && !gtk_widget_get_visible (field ("iterations")));
    _check (room.panels ()->reset (id ()));
    wait ();
    _check (settings ().mode == highlight_method::opposed
            && gtk_drop_down_get_selected (mode ()) == 0);
  }
  g_object_unref (app);
}
