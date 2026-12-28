/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "session/prepare_import.h"
#include "tests/unit/INPUT/fixtures.h"
#include "tests/unit/support/press.h"
#include "tests/unit/support/profile.h"
#include "ui/gtk_ffi.hpp"
#include "ui/libs/utility.hpp"
#include "ui/views/print.hpp"

#include <atomic>
#include <cmath>
#include <fstream>
#include <semaphore>
#include <source_location>

using namespace dt;

static void
_check (bool ok, std::source_location at = std::source_location::current ())
{
  if (!ok)
    g_error ("print view check failed at line %u", at.line ());
}

static void
_wait (auto test, std::source_location at = std::source_location::current ())
{
  const auto end = g_get_monotonic_time () + 8 * G_TIME_SPAN_SECOND;
  while (!test () && g_get_monotonic_time () < end)
    {
      while (g_main_context_iteration (nullptr, false))
        {
        }
      g_usleep (1000);
    }
  _check (test (), at);
}

static GtkWidget *
_find (GtkWidget *w, std::string_view name)
{
  if (gtk_widget_get_name (w) == name)
    return w;
  if (GTK_IS_EXPANDER (w))
    gtk_expander_set_expanded (GTK_EXPANDER (w), true);
  if (GTK_IS_BUTTON (w))
    if (auto *label = gtk_button_get_label (GTK_BUTTON (w));
        label && label == name)
      return w;
  if (GTK_IS_LABEL (w) && gtk_label_get_text (GTK_LABEL (w)) == name)
    return gtk_label_get_mnemonic_widget (GTK_LABEL (w));
  for (auto *child = gtk_widget_get_first_child (w); child;
       child = gtk_widget_get_next_sibling (child))
    if (auto *match = _find (child, name))
      return match;
  return nullptr;
}

static std::string
_motion (GtkWidget *canvas, GtkWidget *root, double x, double y)
{
  graphene_rect_t area;
  _check (gtk_widget_compute_bounds (canvas, root, &area));
  const int scale = gtk_widget_get_scale_factor (canvas);
  return " mousemove --window %1 "
         + std::to_string (int ((x + area.origin.x) * scale)) + " "
         + std::to_string (int ((y + area.origin.y) * scale));
}

static void
_pointer (const std::string &actions)
{
  const auto command
      = "xdotool search --onlyvisible --name ^dt-print$ windowfocus --sync"
        + actions;
  int status;
  _check (g_spawn_command_line_sync (command.c_str (), nullptr, nullptr,
                                     &status, nullptr)
          && status == 0);
}

static void
_drag (GtkWidget *canvas, GtkWidget *root, double x, double y, double dx,
       double dy, bool cancel)
{
  _pointer (_motion (canvas, root, x, y) + " mousedown 1"
            + _motion (canvas, root, x + dx, y + dy)
            + (cancel ? " key Escape" : "") + " mouseup 1");
}

int
main ()
{
  cases::profile paths;
  gtk_init ();
  catalog_store db (paths.database);
  edit_events events;
  work_queue workers{ 2 };
  browse_session browse;
  auto engine = std::make_shared<render_dispatch> ();
  const auto monitor
      = bind_target ({ DT_COLORSPACE_LIN_REC709, "",
                       DT_INTENT_RELATIVE_COLORIMETRIC, 0, 203 });
  const auto source = paths.home / "chart.tif";
  cases::write_chart (source);
  const auto id
      = import_photos (db, events, std::array{ prepare_import (source) })
            .front ();
  const auto other = duplicate_version (db, events, id);
  browse.refresh (db);
  const auto page = browse.page (0, 2);
  _check (browse.select (page.cell (0)));

  const auto icc = paths.home / "ink.icc";
  const auto ink = cases::press (true);
  const auto write_icc = [&]
    {
      std::ofstream (icc, std::ios::binary)
          .write (reinterpret_cast<const char *> (ink.bytes ().data ()),
                  ink.bytes ().size ());
    };
  write_icc ();
  auto *window = GTK_WINDOW (gtk_window_new ());
  gtk_window_set_title (window, "dt-print");
  gtk_window_set_default_size (window, 1000, 720);
  std::atomic_int searches = 0, prints = 0;
  std::binary_semaphore release{ 0 }, done{ 0 };
  std::atomic_bool detached = false;
  printing::service fake{
    [&] (std::stop_token)
      {
        ++searches;
        return std::vector<printing::printer>{
          { "fake", { { "small", 76.2, 101.6 } }, { { "glossy" } }, 75, true }
        };
      },
    [&] (const printing::ticket &ticket, const pinned_asset &pdf,
         std::stop_token stop) -> handoff_status
      {
        _check (ticket.queue == "fake"
                && ticket.options.at ("cm-calibration") == "true");
        const auto text = std::string_view (
            reinterpret_cast<const char *> (pdf.bytes ().data ()),
            pdf.bytes ().size ());
        _check (text.find ("/DeviceCMYK") != text.npos);
        _check (text.find ("/MediaBox [0 0 288.000000 216.000000]")
                != text.npos);
        ++prints;
        release.acquire ();
        detached = stop.stop_requested ();
        done.release ();
        throw std::runtime_error ("lost receipt");
      }
  };

  std::unique_ptr<print_view> view;
  const auto field = [&] (const char *name)
    {
      auto *w = _find (view->widget (), name);
      if (!w)
        g_error ("missing print control %s", name);
      return w;
    };
  const auto click = [&] (const char *name)
    {
      auto *w = field (name);
      _check (gtk_widget_is_sensitive (w));
      g_signal_emit_by_name (w, "clicked");
    };
  const auto settle
      = [&] (std::source_location at = std::source_location::current ())
    {
      _wait ([&] { return !view->busy (); });
      const auto *message
          = gtk_label_get_text (GTK_LABEL (field ("print-status")));
      if (!std::string_view (message).starts_with ("proof ready")
          && printing::pdf_available ())
        g_error ("unexpected print status at line %u - %s", at.line (),
                 message);
    };
  const auto mount = [&]
    {
      view = std::make_unique<print_view> (paths.database, browse, events,
                                           workers, engine, monitor, fake);
      gtk_window_set_child (window, view->widget ());
      gtk_window_present (window);
      settle ();
    };
  const auto leave = [&]
    {
      gtk_window_set_child (window, nullptr);
      view.reset ();
    };

  mount ();
  auto *orientation = GTK_DROP_DOWN (field ("orientation"));
  _check (gtk_drop_down_get_selected (orientation)
          == 1); // follows the photo until changed by hand
  gtk_drop_down_set_selected (orientation, 0);
  settle ();
  _check (gtk_drop_down_get_selected (orientation) == 0);
  _check (searches == 0 && prints == 0
          && !gtk_widget_is_sensitive (field ("print")));
  click ("find printers");
  settle ();
  _check (searches == 1);
  gtk_drop_down_set_selected (orientation, 1);
  auto *width = GTK_SPIN_BUTTON (field ("width"));
  auto *height = GTK_SPIN_BUTTON (field ("height"));
  _check (std::abs (gtk_spin_button_get_value (width) - 67.6) < .01);
  gtk_spin_button_set_value (width, 33.8);
  gtk_spin_button_set_value (height, 21.1);
  settle ();

  auto *canvas = field ("print-page");
  gtk_test_widget_wait_for_draw (canvas);
  double w, h, sf; // the side panel can resize the page between edits
  const auto measure = [&]
    {
      w = gtk_widget_get_width (canvas);
      h = gtk_widget_get_height (canvas);
      sf = std::min ((w - 36) / 101.6, (h - 36) / 76.2);
    };
  measure ();
  const auto cx = w * .5 - sf * 16.9, cy = h * .5 - sf * 10.55;
  auto *left = GTK_SPIN_BUTTON (field ("left"));
  _drag (canvas, GTK_WIDGET (window), cx, cy, sf * 7, sf * 5, true);
  _wait ([&] { return gtk_widget_has_focus (canvas); });
  _check (std::abs (gtk_spin_button_get_value (left) - 17) < .01);
  _drag (canvas, GTK_WIDGET (window), cx, cy, sf * 7, sf * 5, false);
  _wait ([&] { return gtk_spin_button_get_value (left) > 23.; });
  settle ();
  const auto before = gtk_spin_button_get_value (left);
  gtk_drop_down_set_selected (GTK_DROP_DOWN (field ("unit")), 2);
  _check (std::abs (gtk_spin_button_get_value (left) * 25.4 - before) < .01);
  gtk_drop_down_set_selected (GTK_DROP_DOWN (field ("unit")), 0);

  // draw an area at the lower right corner, then remove it
  gtk_test_widget_wait_for_draw (canvas);
  measure ();
  _drag (canvas, GTK_WIDGET (window), w * .5 + sf * 30, h * .5 + sf * 18,
         -sf * 12, -sf * 8, false);
  const auto near = [&] (GtkSpinButton *w, double mm)
    { return std::abs (gtk_spin_button_get_value (w) - mm) < .5; };
  _wait (
      [&]
        {
          return near (width, 12) && near (height, 8)
                 && near (left, 50.8 + 30 - 12);
        });
  settle ();
  gtk_test_widget_wait_for_draw (canvas);
  measure ();
  _pointer (
      _motion (canvas, GTK_WIDGET (window), w * .5 + sf * 24, h * .5 + sf * 14)
      + " click 3");
  _wait ([&] { return near (left, before) && near (width, 33.8); });
  settle ();

  // a corner keeps the proportions, whatever the pointer does vertically
  gtk_test_widget_wait_for_draw (canvas);
  measure ();
  auto *top = GTK_SPIN_BUTTON (field ("top"));
  const auto right = before + 33.8 - 50.8,
             bottom = gtk_spin_button_get_value (top) + 21.1 - 38.1;
  _drag (canvas, GTK_WIDGET (window), w * .5 + sf * (right - .5),
         h * .5 + sf * (bottom - .5), -sf * 8, 0, false);
  _wait (
      [&] { return near (width, 25.8) && near (height, 25.8 * 21.1 / 33.8); });
  settle ();
  _check (browse.select (page.cell (1)));
  const auto &preset = gtk::attached<panel_instance> (view->tools ())->presets;
  const auto value = preset.capture ();
  gtk_spin_button_set_value (GTK_SPIN_BUTTON (field ("top margin")), 5);
  click ("clear");
  _wait ([&] { return !view->busy (); });
  const auto empty = preset.capture ();
  preset.apply (value);
  _wait ([&] { return !view->busy (); });
  _check (std::abs (gtk_spin_button_get_value (
                        GTK_SPIN_BUTTON (field ("top margin")))
                    - 17)
          < .01);
  _check (std::abs (gtk_spin_button_get_value (left) - before) < .01);
  _check (preset.capture () == value);
  preset.apply (empty);
  _wait ([&] { return !view->busy (); });
  _check (preset.capture () == empty);
  click ("use selection");
  settle ();
  click ("add photo");
  settle ();
  _check (browse.anchor () == other);
  click ("remove photo");
  gtk_editable_set_text (GTK_EDITABLE (field ("printer ICC profile")),
                         icc.c_str ());
  view->set_monitor (
      bind_target ({ DT_COLORSPACE_LIN_REC2020, "",
                     DT_INTENT_RELATIVE_COLORIMETRIC, 0, 203 }));
  settle ();
  if (!printing::pdf_available ())
    {
      _check (!gtk_widget_is_sensitive (field ("print")));
      leave ();
      gtk_window_destroy (window);
      return 0;
    }

  std::filesystem::remove (icc); // the accepted proof owns its profile
  click ("print");
  _wait ([&] { return prints == 1; });
  _check (unresolved_handoffs (db).size () == 1
          && !gtk_widget_is_sensitive (field ("print")));
  leave ();
  release.release ();
  _check (done.try_acquire_for (std::chrono::seconds (2)));
  _check (detached && read_facts (db, id).tags.empty ());
  write_icc ();
  mount ();
  _check (searches == 2 && prints == 1); // reopening finds the last printer
                                         // and restores its settings
  _check (gtk_editable_get_text (GTK_EDITABLE (field ("printer ICC profile")))
          == icc.string ());
  _check (gtk_widget_get_visible (field ("print-uncertain")) && prints == 1);
  click ("refresh proof");
  click ("cancel");
  _wait ([&] { return !view->busy (); });
  click ("it was printed");
  _check (!gtk_widget_get_visible (field ("print-uncertain"))
          && unresolved_handoffs (db).empty ());
  click ("refresh proof");
  leave ();
  gtk_window_destroy (window);
  workers.drain ();
  _check (prints == 1);
}
