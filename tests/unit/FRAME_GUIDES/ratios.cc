/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ops/crop/settings.h"
#include "session/prepare_import.h"
#include "tests/unit/DESK/steps.h"
#include "tests/unit/support/gtk_x11.h"
#include "tests/unit/support/profile.h"

#include <fstream>

using namespace dt;
using namespace dt::cases;

namespace
{
constexpr auto group = "plugins/darkroom/crop";
constexpr auto extra = "plugins/darkroom/clipping/extra_aspect_ratios";

photo_import
_photo (const std::filesystem::path &path, int width, int height)
{
  std::ofstream (path, std::ios::binary)
      << "P6\n"
      << width << ' ' << height << "\n255\n"
      << std::string (width * height * 3, 'x');
  return prepare_import (path);
}

GtkWidget *
_open (desktop &d, version_id photo)
{
  check (d.open (photo));
  wait (
      [&]
        {
          return !d.busy () && d.editor ()->current ()
                 && d.editor ()->current ()->document.version ().id == photo;
        });
  auto &panels = *d.editor ()->panels ();
  const auto id = panels.prepare ("crop");
  check (id && panels.focus (*id));
  auto *choice = panels.control (*id);
  wait ([&] { return !d.busy () && gtk_widget_get_mapped (choice); });
  return choice;
}

crop_settings
_crop (desktop &d)
{
  const auto id = d.editor ()->panels ()->focused ().value ();
  return present (d.editor ()->current ()->document.editor.control (id))
      .params.as<crop_settings> ();
}

std::string_view
_caption (GtkWidget *choice)
{
  auto *item = gtk_drop_down_get_selected_item (GTK_DROP_DOWN (choice));
  return gtk_string_object_get_string (GTK_STRING_OBJECT (item));
}

void
_close (desktop &d)
{
  d.close ();
  wait ([&] { return !d.window (); });
}

void
_configure (settings_store &s)
{
  s.set_text (group, "ratio_d", "5");
  s.set_text (group, "ratio_n", "3");
  s.set_text (extra, "almost square", "11:10");
  s.set_text (extra, "user", "7:3");
  s.override ("plugins/darkroom/clipping/extra_aspect_ratios/user= 3 / 5 ");
  s.set_text (extra, "same", "1:1");
  s.set_text (extra, "alternate", "10:6");
  s.override ("plugins/darkroom/clipping/extra_aspect_ratios/cinema=7:3");
  for (const auto *text : { "0:1", "-5:2", "3/4tail", "1.5:1", "3:4:5", "13",
                            "4:", "1000000001:3" })
    s.set_text (extra, std::string ("invalid ") + text, text);
}
}

int
main ()
{
  profile paths;
  g_set_prgname ("darktable");
  g_set_application_name ("darktable");
  g_autoptr (GtkApplication) app = gtk_application_new (
      "org.darktable.test.frameguides.ratios", G_APPLICATION_NON_UNIQUE);
  check (g_application_register (G_APPLICATION (app), nullptr, nullptr));
  g_log_set_writer_func (popup_log, nullptr, nullptr);
  g_object_set (gtk_settings_get_default (), "gtk-enable-animations", false,
                nullptr);
  const auto config = paths.config / "crop.ini";
  std::vector<version_id> photos;
  {
    desktop d (app, paths.database, config, _configure);
    photos = import_photos (
        d.store (), d.events (),
        std::array{ _photo (paths.output / "wide.ppm", 160, 96),
                    _photo (paths.output / "tall.ppm", 96, 160) });
    wait ([&] { return !d.busy () && d.browse ().size () == 2; });
    auto *choice = _open (d, photos.front ());
    auto &s = d.settings ();
    auto &editor = d.editor ()->current ()->document.editor;
    check (editor.untouched () && _caption (choice) == "user  1.67");
    auto *model = gtk_drop_down_get_model (GTK_DROP_DOWN (choice));
    check (g_list_model_get_n_items (model) == 27);
    const auto label = [model] (unsigned i)
      {
        return std::string_view (
            gtk_string_list_get_string (GTK_STRING_LIST (model), i));
      };
    check (label (2).starts_with ("square")
           && label (3) == "almost square  1.10"
           && label (4).starts_with ("10:8") && label (15) == "user  1.67"
           && label (16) == "alternate  1.67"
           && label (17).starts_with ("16:9") && label (21) == "cinema  2.33"
           && label (22).starts_with ("CinemaScope"));
    for (const auto *text : { "0:1", "-5:2", "3/4tail", "1.5:1", "3:4:5", "13",
                              "4:", "1000000001:3" })
      check (posted (d, std::string ("invalid ") + text));

    const auto type = [choice] (const char *key)
      {
        bauhaus::open_chooser (choice);
        wait (
            [&]
              {
                return find (choice,
                             [] (GtkWidget *w)
                               {
                                 return GTK_IS_SEARCH_ENTRY (w)
                                        && gtk_widget_get_mapped (w);
                               });
              });
        send ("windowfocus --sync type --delay 25 13:7");
        send (std::string ("key ") + key);
        wait (
            [&]
              {
                return !find (choice,
                              [] (GtkWidget *w)
                                {
                                  return GTK_IS_POPOVER (w)
                                         && gtk_widget_get_mapped (w);
                                });
              });
      };
    type ("Escape");
    check (editor.untouched () && s.text (group, "ratio_d") == "5");
    type ("Return");
    check (_crop (d).ratio == proportion{ 13, 7 }
           && _caption (choice).starts_with ("13:7"));
    g_signal_emit_by_name (gtk_widget_get_next_sibling (choice), "clicked");
    check (_crop (d).ratio == proportion{ 7, 13 });
    check (d.run ("undo") && _crop (d).ratio == proportion{ 13, 7 });
    check (d.run ("redo") && _crop (d).ratio == proportion{ 7, 13 });
    check (s.text (group, "ratio_d") == "13"
           && s.text (group, "ratio_n") == "7");
    _close (d);
  }
  {
    desktop d (app, paths.database, config);
    auto &s = d.settings ();
    check (s.text (group, "ratio_d") == "13"
           && s.text (group, "ratio_n") == "7");
    auto *choice = _open (d, photos.back ());
    check (d.editor ()->current ()->document.editor.untouched ());
    check (_crop (d).ratio == proportion{ 7, 13 }
           && _crop (d).area ({ 0, 0, 96, 160 })
                  == pixel_rect{ 6, 2, 84, 156 });
    auto &panels = *d.editor ()->panels ();
    const auto id = panels.focused ().value ();
    gtk_drop_down_set_selected (GTK_DROP_DOWN (choice), 1);
    check (_crop (d).aspect == crop_aspect::original
           && s.text (group, "ratio_d") == "1"
           && s.text (group, "ratio_n") == "0");
    check (panels.reset (id));
    check (_crop (d).aspect == crop_aspect::free
           && s.text (group, "ratio_d") == "0"
           && s.text (group, "ratio_n") == "0");
    choice = _open (d, photos.front ());
    check (_crop (d).ratio == proportion{ 7, 13 }
           && _caption (choice).starts_with ("13:7"));
    _close (d);
  }
  {
    desktop d (app, paths.database, paths.config / "separate.ini",
               [] (settings_store &s)
                 {
                   s.set_text (group, "ratio_d", "13");
                   s.set_text (group, "ratio_n", "1x");
                 });
    const auto photo
        = import_photos (
              d.store (), d.events (),
              std::array{ _photo (paths.output / "new.ppm", 162, 98) })
              .front ();
    auto *choice = _open (d, photo);
    check (g_list_model_get_n_items (
               gtk_drop_down_get_model (GTK_DROP_DOWN (choice)))
           == 23);
    check (_caption (choice) == "freehand" && _crop (d) == crop_settings{});
    _close (d);
  }
}
