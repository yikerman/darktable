/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "catalog/catalog_facts.h"
#include "codecs/render_assets.h"
#include "ops/exposure/settings.h"
#include "tests/unit/DESK/steps.h"
#include "tests/unit/INPUT/fixtures.h"
#include "tests/unit/support/edits.h"
#include "tests/unit/support/gtk_x11.h"
#include "tests/unit/support/profile.h"
#include "ui/masks/layouts.h"
#include <cmath>

using namespace dt;
using namespace dt::cases;

int
main ()
{
  cases::profile paths;
  g_log_set_writer_func (cases::popup_log, nullptr, nullptr);
  g_set_prgname ("darktable");
  g_set_application_name ("darktable");
  g_autoptr (GtkApplication) app = gtk_application_new (
      "org.darktable.test.mask.presets", G_APPLICATION_NON_UNIQUE);
  check (g_application_register (G_APPLICATION (app), nullptr, nullptr));
  const auto config = paths.home / "settings.ini";
  const auto photo = paths.output / "test.tif";
  write_chart (photo);
  const auto raster = paths.output / "coverage.tif";
  {
    const auto t = create_tiff (raster);
    TIFFSetField (t.get (), TIFFTAG_IMAGEWIDTH, chart_region.width);
    TIFFSetField (t.get (), TIFFTAG_IMAGELENGTH, chart_region.height);
    TIFFSetField (t.get (), TIFFTAG_PHOTOMETRIC, PHOTOMETRIC_RGB);
    TIFFSetField (t.get (), TIFFTAG_SAMPLEFORMAT, SAMPLEFORMAT_IEEEFP);
    TIFFSetField (t.get (), TIFFTAG_BITSPERSAMPLE, 32);
    TIFFSetField (t.get (), TIFFTAG_SAMPLESPERPIXEL, 3);
    TIFFSetField (t.get (), TIFFTAG_PLANARCONFIG, PLANARCONFIG_CONTIG);
    std::array<float, 3 * chart_region.width> row;
    for (int y = 0; y < chart_region.height; y++)
      {
        row.fill (y * .25f);
        check (TIFFWriteScanline (t.get (), row.data (), y) >= 0);
      }
  }
  constexpr instance_id op{ 5 };
  version_id id;
  {
    catalog_store store (paths.database);
    edit_events events;
    id = import_source (store, events, photo);
    auto saved = document_session::open (store, id);
    auto image = *saved.editor.current ();
    image.stack = { { op, exposure_settings{ 1 } } };
    saved.editor.apply (cases::valid (image));
    check (saved.save (store, events));
  }
  for (bool restart : { false, true })
    {
      desktop d (app, paths.database, config);
      wait ([&] { return !d.busy (); });
      check (d.open (id));
      wait (
          [&]
            { return d.editor () && d.editor ()->current () && !d.busy (); });
      auto &room = *d.editor ();
      auto &editor = room.current ()->document.editor;
      auto *w = GTK_WIDGET (d.window ());
      auto get = [&] (const char *name)
        {
          return find (
              w,
              [&] (GtkWidget *element)
                {
                  return gtk_widget_get_mapped (element)
                         && ((GTK_IS_BUTTON (element)
                              && !g_strcmp0 (
                                  gtk_button_get_label (GTK_BUTTON (element)),
                                  name))
                             || g_strcmp0 (gtk_widget_get_name (element), name)
                                    == 0
                             || g_strcmp0 (
                                    gtk_widget_get_tooltip_text (element),
                                    name)
                                    == 0);
                });
        };
      auto press = [&] (const char *name, std::source_location at
                                          = std::source_location::current ())
        {
          wait ([&] { return get (name); }, 5, at);
          g_signal_emit_by_name (get (name), "clicked");
          while (g_main_context_iteration (nullptr, false))
            {
            }
        };
      check (room.panels ()->focus (op));
      if (!restart)
        press ("blending and masks");
      wait ([&] { return get ("mask layouts"); });
      const auto menu = [&] (const char *choice)
        {
          press ("mask layouts");
          press (choice);
        };
      auto group = [&] () -> const mask_group &
        {
          const auto &e = *editor.current ();
          return std::get<mask_group> (
              e.masks.at (*e.stack.front ().coverage).value);
        };
      if (!restart)
        {
          menu ("replace-drawn_parametric");
          wait ([&] { return get ("preset-note"); });
          check (group ().note == "drawn_parametric/mask"
                 && group ().members.size () == 2);
          const auto after = editor.current ();
          press ("next note");
          check (editor.current () == after);
          press ("whole mask");
          menu ("save-layout");
          auto *entry = get ("layout-name");
          check (entry);
          gtk_editable_set_text (GTK_EDITABLE (entry), "layers");
          g_signal_emit_by_name (entry, "activate");
          wait (
              [&]
                {
                  return saved_settings (d.store (), "mask layouts")
                      .contains ("layers");
                });
          wait ([&] { return !get ("layout-name"); });
          menu ("add-user:layers");
          wait ([&] { return group ().members.size () == 3; });
          auto &copy
              = editor.current ()->masks.at (group ().members.back ().child);
          check (copy.name == "layers"
                 && std::get<mask_group> (copy.value).note.empty ());
          press ("whole mask");
          menu ("merge-drawn_parametric");
          wait ([&] { return group ().members.size () == 5; });
          menu ("default-user:layers");
          d.settings ().save ();
          wait (
              [&]
                { return !d.busy () && !room.current ()->document.dirty (); });
        }
      else
        {
          check (group ().members.size () == 5
                 && group ().note == "drawn_parametric/mask");
          menu ("reset-layout");
          wait ([&] { return group ().members.size () == 2; });
          check (group ().note.empty ()
                 && group ().combine == DT_MASKS_COMBINE_PRODUCT);
          menu ("remove-user:layers");
          auto *question = window ("delete this preset?");
          check (question
                 && gtk_widget_activate_action (GTK_WIDGET (question),
                                                "prompt.activate", "u", 0));
          wait (
              [&]
                {
                  return saved_settings (d.store (), "mask layouts").empty ();
                });
          wait ([&] { return get ("import mask"); });
          auto *source = get ("import mask");
          press ("import mask");
          auto *popup = find (
              source, [] (auto *w)
                { return GTK_IS_POPOVER (w) && gtk_widget_get_mapped (w); });
          check (popup
                 && gtk_widget_activate_action (popup, "prompt.activate", "u",
                                                0));
          wait ([] { return window ("external raster mask"); });
          auto *dialog = window ("external raster mask");
          gtk_test_widget_wait_for_draw (GTK_WIDGET (dialog));
          int status;
          check (g_spawn_command_line_sync (
                     "xdotool mousemove 0 0 search --onlyvisible --name "
                     "'^external raster mask$' windowfocus --sync key ctrl+l",
                     nullptr, nullptr, &status, nullptr)
                 && !status);
          wait ([&]
                  { return GTK_IS_EDITABLE (gtk_window_get_focus (dialog)); });
          gtk_editable_set_text (GTK_EDITABLE (gtk_window_get_focus (dialog)),
                                 raster.c_str ());
          check (g_spawn_command_line_sync ("xdotool key Return", nullptr,
                                            nullptr, &status, nullptr)
                 && !status);
          wait (
              [&]
                {
                  return !window ("external raster mask")
                         && std::ranges::any_of (
                             editor.current ()->masks,
                             [] (const auto &v)
                               {
                                 return std::holds_alternative<asset_id> (
                                     v.second.value);
                               });
                });
          for (const auto &[key, part] : editor.current ()->masks)
            if (const auto *asset = std::get_if<asset_id> (&part.value))
              {
                const auto plane = decode_raster (
                    room.current ()->document.resources.assets.at (*asset));
                for (int y = 0; y < 3; ++y)
                  check (std::abs (plane (1, y) - .25f * y) < .001f);
              }
        }
      wait ([&] { return !d.busy () && !room.current ()->document.dirty (); });
    }
}
