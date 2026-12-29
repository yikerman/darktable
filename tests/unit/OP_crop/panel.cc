/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ops/crop/settings.h"
#include "ops/exposure/settings.h"
#include "tests/unit/INPUT/fixtures.h"
#include "tests/unit/support/edits.h"
#include "tests/unit/support/profile.h"
#include "tests/unit/support/render.h"
#include "ui/gui/settings.hpp"
#include "ui/views/darkroom.hpp"

#include <cmath>
#include <source_location>

using namespace dt;

constexpr instance_id light{ 1 }, frame{ 2 };
constexpr int width = 60, height = 40;

static void
_check (bool ok, std::source_location site = std::source_location::current ())
{
  if (!ok)
    g_error ("failed at %u", site.line ());
}

static void
_wait (auto ready,
       std::source_location site = std::source_location::current ())
{
  const auto deadline = g_get_monotonic_time () + 5 * G_TIME_SPAN_SECOND;
  while (!ready () && g_get_monotonic_time () < deadline)
    {
      while (g_main_context_iteration (nullptr, false))
        {
        }
      g_usleep (1000);
    }
  _check (ready (), site);
}

static void
_send (const std::string &sequence)
{
  int status;
  const auto command
      = "xdotool search --onlyvisible --name ^dt-crop$ " + sequence;
  if (!g_spawn_command_line_sync (command.c_str (), nullptr, nullptr, &status,
                                  nullptr)
      || status)
    g_error ("could not replay %s", sequence.c_str ());
}

static void
_write_photo (const std::filesystem::path &path)
{
  const auto file = cases::create_tiff (path);
  auto *t = file.get ();
  TIFFSetField (t, TIFFTAG_IMAGEWIDTH, width);
  TIFFSetField (t, TIFFTAG_IMAGELENGTH, height);
  TIFFSetField (t, TIFFTAG_PHOTOMETRIC, PHOTOMETRIC_RGB);
  TIFFSetField (t, TIFFTAG_SAMPLEFORMAT, SAMPLEFORMAT_IEEEFP);
  TIFFSetField (t, TIFFTAG_BITSPERSAMPLE, 32);
  TIFFSetField (t, TIFFTAG_SAMPLESPERPIXEL, 3);
  TIFFSetField (t, TIFFTAG_PLANARCONFIG, PLANARCONFIG_CONTIG);
  std::array<float, width * 3> row;
  row.fill (.25f);
  for (int y = 0; y < height; ++y)
    _check (TIFFWriteScanline (t, row.data (), y) >= 0);
}

template <typename Match>
static GtkWidget *
_find (GtkWidget *root, const Match &match)
{
  if (match (root))
    return root;
  for (auto *w = gtk_widget_get_first_child (root); w;
       w = gtk_widget_get_next_sibling (w))
    if (auto *found = _find (w, match))
      return found;
  return nullptr;
}

struct widgets
{
  GtkWidget *aspect, *turn, *panel;
  explicit widgets (GtkWidget *primary)
      : aspect (primary), turn (gtk_widget_get_next_sibling (primary)),
        panel (gtk_widget_get_parent (gtk_widget_get_parent (primary)))
  {
  }

  void
  type (const char *text) const
  {
    _check (bauhaus::choose_text (aspect, text));
  }
  std::string
  choice () const
  {
    return gtk_string_object_get_string (GTK_STRING_OBJECT (
        gtk_drop_down_get_selected_item (GTK_DROP_DOWN (aspect))));
  }
  void
  choose (std::string_view start) const
  {
    auto *model = gtk_drop_down_get_model (GTK_DROP_DOWN (aspect));
    for (guint i = 0; i < g_list_model_get_n_items (model); ++i)
      if (std::string_view (
              gtk_string_list_get_string (GTK_STRING_LIST (model), i))
              .starts_with (start))
        return gtk_drop_down_set_selected (GTK_DROP_DOWN (aspect), i);
    _check (false);
  }
  GtkWidget *
  margin (int i) const
  {
    auto *expander
        = _find (panel, [] (GtkWidget *w) { return GTK_IS_EXPANDER (w); });
    auto *w = gtk_widget_get_first_child (
        gtk_expander_get_child (GTK_EXPANDER (expander)));
    while (i--)
      w = gtk_widget_get_next_sibling (w);
    return w;
  }
};

int
main ()
{
  cases::profile paths;
  auto *app = gtk_application_new ("org.darktable.test.crop",
                                   G_APPLICATION_NON_UNIQUE);
  _check (g_application_register (G_APPLICATION (app), nullptr, nullptr));
  catalog_store store (paths.database);
  edit_events events;
  work_queue queue{ 2 };
  const auto file = paths.output / "photo.tif";
  _write_photo (file);
  const auto photo = import_source (store, events, file);
  auto doc = document_session::open (store, photo);
  auto initial = *doc.editor.current ();
  initial.stack
      = { { light, exposure_settings{ 0 } }, { frame, defaults ("crop") } };
  doc.editor.apply (cases::valid (initial));
  _check (doc.save (store, events));

  auto *window = GTK_WINDOW (gtk_application_window_new (app));
  gtk_window_set_title (window, "dt-crop");
  gtk_window_set_decorated (window, false);
  gtk_window_set_default_size (window, 1100, 700);
  {
    darkroom room (app, store, events, queue, window);
    _check (room.open (photo));
    const auto ready = [&]
      {
        return !room.busy () && room.error ().empty ()
               && canvas_mapping (room.canvas ()).has_value ();
      };
    _wait (ready);
    auto *canvas = room.canvas ();
    auto &editor = room.current ()->document.editor;
    auto &actions = room.current ()->actions;
    const pixel_rect input{ 0, 0, width, height };
    const auto crop = [&]
      { return editor.current ()->stack.at (1).params.as<crop_settings> (); };
    const auto area = [&] { return crop ().area (input); };
    const auto shown = [&] { return canvas_mapping (canvas)->bounds; };
    const auto undone = [&]
      {
        _check (actions.send (editor.id (), undo{}) == action_result::changed);
      };
    const widgets ui (room.panels ()->control (frame));

    // a typed ratio, its other orientation and a named one, each a single undo
    // step
    _check (ui.choice () == "freehand" && !gtk_widget_get_sensitive (ui.turn));
    const auto steps = editor.revisions ().size ();
    ui.type ("2.5:1");
    _check (crop ().aspect == crop_aspect::fixed
            && crop ().ratio == proportion{ 5, 2 }
            && ui.choice () == "5:2  2.50"
            && area () == pixel_rect{ 0, 8, 60, 24 }
            && editor.revisions ().size () == steps + 1);
    g_signal_emit_by_name (ui.turn, "clicked");
    _check (crop ().ratio == proportion{ 2, 5 }
            && area () == pixel_rect{ 44, 0, 16, 40 }
            && ui.choice () == "5:2  2.50");
    undone ();
    _check (ui.choice () == "5:2  2.50"
            && area () == pixel_rect{ 0, 8, 60, 24 });
    ui.choose ("3:2");
    _check (ui.choice ().starts_with ("3:2") && area () == input
            && editor.revisions ().size () == steps + 2);
    ui.choose ("original image");
    _check (crop ().aspect == crop_aspect::original && area () == input
            && ui.choice () == "original image");
    ui.type ("2/5");
    // a ratio follows the orientation of the photograph until it is turned
    _check (crop ().ratio == proportion{ 5, 2 });
    g_signal_emit_by_name (ui.turn, "clicked");

    // the tool shows the whole input and drags the crop in it
    const auto at = [&] (double x, double y)
      {
        const auto p = canvas_mapping (canvas)->forward ({ x, y });
        const graphene_point_t from{ float (p.x), float (p.y) };
        graphene_point_t to;
        _check (gtk_widget_compute_point (canvas, GTK_WIDGET (window), &from,
                                          &to));
        const int scale = gtk_widget_get_scale_factor (canvas);
        return "mousemove --window %1 "
               + std::to_string (int (std::lround (to.x * scale))) + " "
               + std::to_string (int (std::lround (to.y * scale))) + " ";
      };
    _check (room.panels ()->focus (light));
    _send ("windowraise windowfocus --sync");
    _wait (
        [&]
          {
            return ready () && gtk_window_is_active (window)
                   && shown () == pixel_rect{ 0, 0, 16, 40 };
          });
    _check (room.panels ()->focus (frame));
    _wait ([&] { return ready () && shown () == input; });
    gtk_test_widget_wait_for_draw (canvas);
    const auto drag
        = [&] (const std::string &keys, pixel_point a, pixel_point b)
      {
        const auto before = editor.accepted ();
        _send (at (a.x, a.y) + keys + "mousedown 1");
        _wait ([&] { return editor.dragging ().has_value (); });
        _send (at (b.x, b.y) + "mouseup 1");
        _wait ([&] { return !editor.dragging (); });
        const auto past = editor.revisions ();
        _check (past.back () == editor.accepted ()
                && past[past.size () - 2] == before);
        _wait (ready);
        _check (shown () == input);
      };
    _check (
        std::abs (gtk_spin_button_get_value (bauhaus::entry (ui.margin (0)))
                  - 100 * 44 / 60.)
        < 1e-3);
    drag ("", { 52, 20 }, { 30, 20 });
    _check (area () == pixel_rect{ 22, 0, 16, 40 });

    // margins move one edge and obey the ratio: 16 x 40 with the right edge at
    // 38
    auto *left = bauhaus::entry (ui.margin (0));
    const auto before_margin = editor.revisions ().size ();
    gtk_spin_button_set_value (left, 50);
    _check (
        area () == pixel_rect{ 30, 10, 8, 20 }
        && editor.revisions ().size () == before_margin + 1
        && std::abs (gtk_spin_button_get_value (bauhaus::entry (ui.margin (1)))
                     - 100 * 22 / 60.)
               < 1e-3);
    undone ();
    _check (std::abs (gtk_spin_button_get_value (left) - 100 * 22 / 60.)
            < 1e-3);

    drag ("", { 30, 20 }, { 42, 26 });
    _check (area () == pixel_rect{ 34, 0, 16, 40 });
    drag ("keydown ctrl ", { 42, 20 }, { 30, 20 });
    _send ("keyup ctrl");
    _check (area () == pixel_rect{ 22, 0, 16, 40 });
    // the lower right corner, with the opposite one in place
    drag ("", { 37, 39 }, { 33, 29 });
    _check (area () == pixel_rect{ 22, 0, 12, 30 });
    ui.choose ("freehand");
    drag ("", { 22, 15 }, { 12, 25 });
    _check (area () == pixel_rect{ 12, 0, 22, 30 });

    const auto plain = editor.current ();

    // escape first cancels a drag and then ends the tool
    _send (at (20, 15) + "mousedown 1");
    _wait ([&] { return editor.dragging ().has_value (); });
    _send (at (30, 15));
    _wait ([&] { return area ().x != 12; });
    _send ("key Escape");
    _wait ([&] { return editor.current () == plain; });
    _send ("mouseup 1");
    _check (!canvas_free (canvas));
    _send ("key Escape");
    _wait ([&] { return ready () && shown () == pixel_rect{ 0, 0, 22, 30 }; });
    _check (canvas_free (canvas) && editor.current () == plain);

    // focusing an inactive crop alone must leave the history unchanged
    _check (room.panels ()->focus (light));
    actions.send (editor.id (), set_enabled{ frame, false });
    const auto disabled = editor.current ();
    _check (room.panels ()->focus (frame));
    _check (editor.current () == disabled);
    actions.send (editor.id (), set_enabled{ frame, true });
    _wait ([&] { return ready () && shown () == input; });
    gtk_widget_grab_focus (canvas);
    _send ("key Return");
    _wait ([&] { return ready () && shown () == pixel_rect{ 0, 0, 22, 30 }; });
    _check (canvas_free (canvas));

    _check (room.panels ()->reset (frame));
    ui.type ("5:2");
    _check (area () == pixel_rect{ 0, 8, 60, 24 });
    _check (room.panels ()->reset (frame) && crop () == crop_settings{}
            && ui.choice () == "freehand");
    undone ();
    g_signal_emit_by_name (ui.turn, "clicked");
    _check (area () == pixel_rect{ 44, 0, 16, 40 }
            && room.current ()->document.save (store, events));

    const auto kept = editor.current ();
    ui.type ("3x2");
    _check (gtk_widget_has_css_class (ui.aspect, "error")
            && room.error ().contains ("invalid ratio format")
            && ui.choice () == "5:2  2.50" && editor.current () == kept);

    // an unbound panel is inert, even with a drag in progress
    const auto original
        = std::make_shared<const decoded_image> (cases::rgb_original (
            {}, image_buffer::allocate (
                    input, { color_model::rgb, channel_role::alpha })));
    settings_store preferences (paths.config / "guides.ini");
    const panel_context context{ .editor = editor,
                                 .actions = actions,
                                 .events = events,
                                 .facts = {},
                                 .original = original,
                                 .preferences = &preferences };
    const auto definition = std::ranges::find (
        editor_panels (), std::string_view ("crop"), &panel_definition::name);
    const auto direct = definition->build (context, frame),
               quick = definition->quick (context, frame);
    g_object_ref_sink (direct.widget);
    g_object_ref_sink (quick.widget);
    _check (!direct.focus);
    gtk_drop_down_set_selected (GTK_DROP_DOWN (quick.primary), 0);
    _check (crop ().aspect == crop_aspect::free);
    undone ();
    const auto last = editor.current ();
    quick.unbind ();
    direct.unbind ();
    const widgets stale (direct.primary);
    stale.type ("7:3");
    g_signal_emit_by_name (stale.turn, "clicked");
    stale.choose ("square");
    gtk_spin_button_set_value (bauhaus::entry (stale.margin (2)), 30);
    gtk_drop_down_set_selected (GTK_DROP_DOWN (quick.primary), 3);
    _check (editor.current () == last && !editor.dragging ());
    g_object_unref (quick.widget);
    g_object_unref (direct.widget);
    gtk_window_close (window);
  }
  {
    darkroom room (app, store, events, queue);
    _check (room.open (photo));
    _wait (
        [&]
          {
            return !room.busy () && room.error ().empty ()
                   && canvas_mapping (room.canvas ()).has_value ();
          });
    const widgets ui (room.panels ()->control (frame));
    const auto &values
        = room.current ()->document.editor.current ()->stack.at (1).params;
    _check (values.get<std::int32_t> ("aspect_width") == 2
            && values.get<std::int32_t> ("aspect_height") == 5
            && ui.choice () == "5:2  2.50");
    _check (canvas_mapping (room.canvas ())->bounds
            == pixel_rect{ 0, 0, 16, 40 });
    gtk_window_close (room.window ());
  }
  queue.drain ();
  while (g_main_context_iteration (nullptr, false))
    {
    }
  g_object_unref (app);
}
