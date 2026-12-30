/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ops/crop/settings.h"
#include "ops/exposure/settings.h"
#include "ops/flip/settings.h"
#include "ops/retouch/settings.h"
#include "tests/unit/FRAME_PROJECTION/frame.h"
#include "tests/unit/INPUT/fixtures.h"
#include "tests/unit/OP_crop/labels.h"
#include "tests/unit/support/edits.h"
#include "tests/unit/support/profile.h"
#include "ui/gui/settings.hpp"
#include "ui/views/darkroom.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <source_location>

using namespace dt;
using where = std::source_location;

namespace
{
constexpr int width = 96, height = 64;
const instance_id retouch{ 1 }, light{ 2 };

void
_check (bool good, where at = where::current ())
{
  if (!good)
    g_error ("failed at %u", at.line ());
}

void
_wait (auto ready, where at = where::current ())
{
  const auto deadline = g_get_monotonic_time () + 5 * G_TIME_SPAN_SECOND;
  while (!ready () && g_get_monotonic_time () < deadline)
    {
      while (g_main_context_iteration (nullptr, false))
        {
        }
      g_usleep (1000);
    }
  _check (ready (), at);
}

float
_texture (int x, int y, int c)
{
  return .2f + .1f * c + .3f * float ((x * 7 + y * 13 + c) % 11) / 11;
}

void
_write (const std::filesystem::path &path)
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
  for (int y = 0; y < height; ++y)
    {
      std::array<float, width * 3> row;
      for (int x = 0; x < width; ++x)
        for (int c = 0; c < 3; ++c)
          row[3 * x + c] = _texture (x, y, c);
      _check (TIFFWriteScanline (t, row.data (), y) >= 0);
    }
}

GtkWidget *
_find (GtkWidget *root, const char *label)
{
  if (GTK_IS_BUTTON (root))
    {
      if (const auto *text = gtk_button_get_label (GTK_BUTTON (root));
          text && !std::strcmp (text, label))
        return root;
      g_autofree char *mismatch = gtk_test_accessible_check_property (
          GTK_ACCESSIBLE (root), GTK_ACCESSIBLE_PROPERTY_LABEL, label);
      if (!mismatch)
        return root;
    }
  if (!gtk_widget_get_child_visible (root))
    return nullptr;
  for (auto *w = gtk_widget_get_first_child (root); w;
       w = gtk_widget_get_next_sibling (w))
    if (auto *found = _find (w, label))
      return found;
  return nullptr;
}

GtkWidget *
_titled (GtkWidget *root, const char *label)
{
  if (GTK_IS_LABEL (root)
      && g_str_has_prefix (gtk_label_get_text (GTK_LABEL (root)), label))
    return root;
  for (auto *w = gtk_widget_get_first_child (root); w;
       w = gtk_widget_get_next_sibling (w))
    if (auto *found = _titled (w, label))
      return found;
  return nullptr;
}

void
_send (const std::string &sequence)
{
  int status;
  const auto command
      = "xdotool search --onlyvisible --name ^dt-retouch$ " + sequence;
  if (!g_spawn_command_line_sync (command.c_str (), nullptr, nullptr, &status,
                                  nullptr)
      || status)
    g_error ("could not replay %s", sequence.c_str ());
}

std::string
_position (GtkWidget *canvas, graphene_point_t from)
{
  graphene_point_t to;
  _check (gtk_widget_compute_point (
      canvas, GTK_WIDGET (gtk_widget_get_root (canvas)), &from, &to));
  const int scale = gtk_widget_get_scale_factor (canvas);
  return "mousemove --window %1 " + std::to_string (int (to.x * scale)) + " "
         + std::to_string (int (to.y * scale)) + " ";
}

std::string
_move (GtkWidget *canvas, double x, double y)
{
  const auto p = canvas_mapping (canvas)->forward ({ x, y });
  return _position (canvas, { float (p.x), float (p.y) });
}

void
_retained (const cases::labels &photo, const panel_context &context,
           instance_id id, const panel_content &panel, const canvas_tool &tool)
{
  auto &editor = context.editor;
  constexpr instance_id flip{ 2 };
  auto recipe = photo.photo (
      { { flip, ops::flip_settings{ ops::orientation::horizontal } },
        { id, ops::retouch_settings{} } });
  const auto apply = [&]
    {
      _check (editor.apply (cases::valid (recipe)) == edit_result::changed);
      panel.refresh (*editor.control (id));
    };
  const auto frame = [&] (render_options options = {})
    {
      return canvas_frame{ { { 0, 0, width, height }, {}, {}, 1 },
                           cases::preview_view (
                               photo.request (recipe, options),
                               *context.original),
                           context.original };
    };
  const auto choose = [&] (const char *name)
    {
      gtk_toggle_button_set_active (
          GTK_TOGGLE_BUTTON (_find (panel.widget, name)), true);
    };
  const auto click = [&] (pointer_sample p, const canvas_frame &shown)
    {
      _check (tool.drag (drag_phase::begin, p, shown)
              && tool.drag (drag_phase::end, p, shown));
    };

  apply ();
  const auto valid = frame ();
  const auto hidden = frame ({ .region = {}, .unframed = { flip } });
  const auto prior = editor.accepted ();
  const auto rows = editor.revisions ().size ();
  const pointer_sample start{ 24, 16, .25 }, end{ 72, 32, .75 };
  choose ("clone");
  choose ("brush");
  click ({ 48, 8, 1, GDK_SHIFT_MASK }, valid);
  for (const auto &lost :
       { hidden, frame ({ .region = {}, .through = flip }) })
    {
      _check (!tool.drag (drag_phase::begin, start, lost));
      const pointer_sample pick{ 64, 8, 1, GDK_SHIFT_MASK };
      _check (!tool.drag (drag_phase::begin, pick, lost));
      _check (tool.drag (drag_phase::begin, pick, valid)
              && tool.drag (drag_phase::end, pick, lost));
      for (const auto phase : { drag_phase::update, drag_phase::end })
        {
          _check (tool.drag (drag_phase::begin, start, valid)
                  && editor.dragging () && editor.current () != prior);
          _check (tool.drag (phase, end, lost));
          _check (!editor.dragging () && editor.current () == prior);
          if (phase == drag_phase::update)
            tool.drag (drag_phase::end, end, valid);
          _check (editor.current () == prior
                  && editor.revisions ().size () == rows);
        }
    }
  click (start, valid);
  const auto mark = context.find<ops::retouch_settings> (id);
  _check (mark->strokes.size () == 1
          && mark->strokes.front ().source == mask_point{ .25f, -.125f });
  const auto saved = editor.current ();
  _check (!tool.scroll (start, 0, -1, hidden));
  tool.secondary (start, hidden);
  _check (editor.current () == saved
          && editor.revisions ().size () == rows + 1);
  const auto draft = [&]
    {
      choose ("path");
      for (const auto &p : { start, end, pointer_sample{ 72, 16 } })
        click (p, valid);
    };
  draft ();
  tool.secondary (start, hidden);
  tool.secondary (start, valid);
  _check (editor.current () == saved);

  draft ();
  std::ranges::reverse (recipe.stack);
  apply ();
  const auto mirrored = frame ();
  const auto revealed = frame ({ .region = {}, .unframed = { flip } });
  const auto reordered = editor.current ();
  tool.secondary (start, mirrored);
  _check (editor.current () == reordered);

  // an earlier exposure leaves the source intact, while a later mirror
  // moves the same native column from 72 to 24
  choose ("brush");
  click ({ 36, 8, 1, GDK_SHIFT_MASK }, mirrored);
  recipe.stack.insert (recipe.stack.begin (),
                       { { 3 }, exposure_settings{ 1 } });
  apply ();
  _check (tool.drag (drag_phase::begin, { 72, 16, .25 }, mirrored));
  _check (tool.drag (drag_phase::update, { 24, 32, .75 }, revealed));
  _check (tool.drag (drag_phase::end, { 24, 32, 0 }, revealed));
  const auto result = context.find<ops::retouch_settings> (id);
  const auto &s = result->strokes.front ();
  const auto &line = std::get<stroke> (s.shape);
  _check (s.source == mask_point{ .375f, -.125f } && line.linear_falloff
          && line.knots.size () == 2
          && line.knots.front ().point == mask_point{ .25f, .25f }
          && line.knots.back ().point == mask_point{ .25f, .5f }
          && line.knots.front ().density == .25f
          && line.knots.back ().density == .75f);
}

void
_first_stroke (const std::filesystem::path &file)
{
  const cases::labels photo (width, height);
  const auto initial = cases::valid (photo.photo ({}));
  edit_session editor (initial);
  const auto id = editor.prepare (defaults ("retouch")).value ();
  edit_events events;
  edit_actions actions (editor, events);
  const auto original = std::make_shared<const decoded_image> (photo.image);
  const auto canvas = gtk::hold (image_canvas (
      "retouch", std::make_shared<render_view> (editor.id (), view_id{ 1 }),
      original));
  canvas_tool tool;
  settings_store preferences (file);
  preferences.set_text ("masks", "pressure_sensitivity", "opacity (relative)");
  preferences.set_text ("masks", "brush_smoothing", "high");
  panel_context context{ .editor = editor,
                         .actions = actions,
                         .events = events,
                         .facts = {},
                         .original = original,
                         .take_canvas =
                             [&] (canvas_tool t)
                           {
                             tool = t;
                             return claim_canvas (canvas.get (),
                                                  std::move (t));
                           },
                         .preferences = &preferences };
  const auto &definition = *std::ranges::find (
      editor_panels (), std::string_view ("retouch"), &panel_definition::name);
  auto panel = definition.build (context, id);
  const auto body = gtk::hold (panel.widget);
  auto *brush = _find (body.get (), "brush");
  canvas_frame shown{ { { 0, 0, width, height }, {}, { 0, 0 }, 4 },
                      cases::preview_view (photo.request (*initial),
                                           *original),
                      original };
  const auto pick = [&] (GdkModifierType modifiers)
    {
      _check (tool.drag (drag_phase::begin, { 200, 40, 1, modifiers }, shown));
      _check (!editor.dragging () && editor.current () == initial);
      _check (tool.drag (drag_phase::end, { 200, 40, 0 }, shown));
      _check (editor.untouched () && editor.revisions ().size () == 1);
    };
  for (bool cancel : { true, false })
    {
      gtk_toggle_button_set_active (GTK_TOGGLE_BUTTON (brush), true);
      if (cancel)
        pick (GDK_SHIFT_MASK);
      const double start = cancel ? 64 : 80;
      _check (tool.drag (drag_phase::begin, { start, 80, .25 }, shown));
      _check (tool.drag (drag_phase::update, { 90, 90, .5 }, shown));
      _check (tool.drag (drag_phase::update, { 100, 96, .75 }, shown));
      _check (editor.control (id)->enabled);
      const auto delta
          = context.find<ops::retouch_settings> (id)->strokes.front ().source;
      _check (std::abs (delta.x * width * 4 - (200 - start)) < .0001
              && std::abs (delta.y * height * 4 + 40) < .0001);
      _check (tool.drag (cancel ? drag_phase::cancel : drag_phase::end,
                         { 120, 104, 0 }, shown));
      _check (!gtk_toggle_button_get_active (GTK_TOGGLE_BUTTON (brush)));
      if (cancel)
        _check (editor.current () == initial && editor.untouched ());
    }
  const auto after = context.find<ops::retouch_settings> (id);
  _check (after && after->strokes.size () == 1
          && editor.revisions ().size () == 2);
  const auto &points = std::get<stroke> (after->strokes.front ().shape).knots;
  _check (points.size () == 2 && points.front ().density == .25f
          && points.back ().density == .75f && points.front ().radius == .05f
          && points.back ().hardness == .66f);
  _check (editor.undo () && editor.current () == initial);
  _check (editor.redo ()
          && *context.find<ops::retouch_settings> (id) == *after);

  // a pick on the previous frame survives the tool revealing the full photo
  auto rotated = *editor.current ();
  rotated.stack.push_back (
      { instance_id{ 2 }, ops::flip_settings{ ops::orientation::right } });
  rotated.stack.push_back (
      { instance_id{ 3 }, crop_settings{ .left = .25f, .right = .75f } });
  _check (editor.apply (cases::valid (rotated)) == edit_result::changed);
  const canvas_frame cropped{ { { 0, 0, 32, 96 }, {}, { 30, -5 }, 3 },
                              cases::preview_view (photo.request (rotated),
                                                   *original),
                              original };
  gtk_toggle_button_set_active (GTK_TOGGLE_BUTTON (brush), true);
  const pointer_sample fixed{
    102, 211, 1, GdkModifierType (GDK_CONTROL_MASK | GDK_SHIFT_MASK)
  };
  _check (tool.drag (drag_phase::begin, fixed, cropped)
          && tool.drag (drag_phase::end, fixed, cropped));
  render_options options{};
  tool.view (options);
  _check (options.unframed == std::set{ instance_id{ 2 }, instance_id{ 3 } });
  shown.image
      = cases::preview_view (photo.request (rotated, options), *original);
  for (const auto start : { 48., 192. })
    {
      gtk_toggle_button_set_active (GTK_TOGGLE_BUTTON (brush), true);
      _check (tool.drag (drag_phase::begin, { start, 64, 1 }, shown)
              && tool.drag (drag_phase::end, { start, 64, 0 }, shown));
      const auto current = context.find<ops::retouch_settings> (id);
      const auto &s = current->strokes.back ();
      const auto anchor = std::get<stroke> (s.shape).knots.front ().point;
      _check (std::abs (anchor.x + s.source.x - .75f) < 1e-6f
              && std::abs (anchor.y + s.source.y - .375f) < 1e-6f);
    }
  const auto before = editor.current ();
  const auto count = editor.revisions ().size ();
  const std::array<pointer_sample, 4> corners{
    { { 64, 80 }, { 128, 80 }, { 128, 144 }, { 64, 144 } }
  };
  for (const int n : { 2, 3, 4 })
    {
      gtk_toggle_button_set_active (
          GTK_TOGGLE_BUTTON (_find (body.get (), "path")), true);
      for (const auto &corner : std::span (corners).first (n))
        {
          _check (tool.drag (drag_phase::begin, corner, shown)
                  && tool.drag (drag_phase::end, corner, shown));
          _check (!editor.dragging () && editor.current () == before
                  && editor.revisions ().size () == count);
        }
      if (n == 3)
        _check (tool.key (tool_key::cancel));
      else
        tool.secondary ({ 96, 112 }, shown);
    }
  _check (editor.revisions ().size () == count + 1);
  const auto last = context.find<ops::retouch_settings> (id);
  const auto &outline = std::get<stroke> (last->strokes.back ().shape);
  _check (outline.closed && !outline.linear_falloff
          && outline.knots.size () == corners.size ());
  for (const auto &k : outline.knots)
    _check (k.in && k.out && k.radius == .05f);
  _check (editor.undo () && editor.current () == before);
  _retained (photo, context, id, panel, tool);
  panel.unbind ();
}

void
_preferences (edit_session &editor, edit_events &events,
              const std::filesystem::path &file)
{
  edit_actions actions (editor, events);
  const auto &definition = *std::ranges::find (
      editor_panels (), std::string_view ("retouch"), &panel_definition::name);
  const auto initial = editor.current ();
  for (bool reopen : { false, true })
    {
      settings_store settings (file);
      panel_context context{ .editor = editor,
                             .actions = actions,
                             .events = events,
                             .facts = {},
                             .preferences = &settings };
      auto content = definition.build (context, retouch);
      auto *window = GTK_WINDOW (gtk_window_new ());
      gtk_window_set_title (window, "dt-retouch");
      gtk_window_set_decorated (window, false);
      gtk_window_set_default_size (window, 220, 650);
      gtk_window_set_child (window, content.widget);
      gtk_window_present (window);
      _wait ([&] { return gtk_widget_get_mapped (content.widget); });
      _send ("windowraise windowfocus --sync");
      gtk_test_widget_wait_for_draw (content.widget);
      const auto active = [&] (const char *name)
        {
          return gtk_toggle_button_get_active (
              GTK_TOGGLE_BUTTON (_find (content.widget, name)));
        };
      _check (active (reopen ? "clone" : "heal"));
      if (!reopen)
        {
          for (const char *name :
               { "circle", "ellipse", "path", "brush", "heal", "clone", "fill",
                 "blur", "scale", "masks", "off" })
            {
              auto *w = _find (content.widget, name);
              _check (w && gtk_widget_get_mapped (w)
                      && gtk_widget_grab_focus (w));
            }
          auto *clone = _find (content.widget, "clone");
          _send (_position (clone, { gtk_widget_get_width (clone) / 2.f,
                                     gtk_widget_get_height (clone) / 2.f })
                 + "keydown shift click 1 keyup shift");
          _wait ([&] { return active ("clone"); });
          _check (settings.text ("plugins/darkroom/retouch", "default_algo")
                  == "1");
          _check (gtk_widget_get_width (content.widget) <= 220);
          _check (gtk_widget_grab_focus (_find (content.widget, "fill")));
          _send ("key space");
          _wait ([&] { return active ("fill"); });
          content.reset ();
          _check (active ("clone"));
          settings.save ();
        }
      _check (editor.current () == initial);
      content.unbind ();
      gtk_window_destroy (window);
    }
}
}

int
main ()
{
  cases::profile paths;
  auto *app = gtk_application_new ("org.darktable.test.retouch",
                                   G_APPLICATION_NON_UNIQUE);
  _check (g_application_register (G_APPLICATION (app), nullptr, nullptr));
  _first_stroke (paths.config / "brush.ini");
  catalog_store store (paths.database);
  edit_events events;
  work_queue queue{ 2 };
  const auto file = paths.output / "texture.tif";
  _write (file);
  const auto photo = import_source (store, events, file);
  {
    auto doc = document_session::open (store, photo);
    auto initial = *doc.editor.current ();
    initial.working = DT_COLORSPACE_LIN_REC709;
    initial.stack = { { retouch, defaults ("retouch") },
                      { light, exposure_settings{ 1 } } };
    doc.editor.apply (cases::valid (initial));
    _check (doc.save (store, events));
    _preferences (doc.editor, events, paths.config / "settings.ini");
  }
  auto *window = GTK_WINDOW (gtk_application_window_new (app));
  gtk_window_set_title (window, "dt-retouch");
  gtk_window_set_decorated (window, false);
  gtk_window_set_default_size (window, 1100, 900);
  {
    darkroom room (app, store, events, queue, window);
    _check (room.open (photo));
    const auto settled = [&]
      {
        return !room.busy () && !room.current ()->document.editor.dragging ();
      };
    _wait ([&] { return !room.busy () && room.error ().empty (); });
    const auto image = room.current ();
    auto &editor = image->document.editor;
    auto &actions = image->actions;
    auto *canvas = room.canvas ();
    _check (room.panels ()->focus (retouch));
    auto *panel = gtk_widget_get_parent (gtk_widget_get_parent (
        gtk_widget_get_parent (room.panels ()->control (retouch))));
    const auto press = [&] (const char *label, bool on = true)
      {
        auto *button = _find (panel, label);
        if (!button)
          g_error ("no button %s", label);
        if (GTK_IS_TOGGLE_BUTTON (button))
          gtk_toggle_button_set_active (GTK_TOGGLE_BUTTON (button), on);
        else
          g_signal_emit_by_name (button, "clicked");
      };
    const auto pressed = [&] (const char *label)
      {
        return bool (gtk_toggle_button_get_active (
            GTK_TOGGLE_BUTTON (_find (panel, label))));
      };
    const auto params = [&] () -> const operation_values &
      { return editor.current ()->stack.front ().params; };
    const auto strokes = [&] () -> const std::vector<operation_record> &
      { return params ().get<std::vector<operation_record>> ("strokes"); };
    const auto at = [&] (double x, double y) { return _move (canvas, x, y); };
    const auto drag
        = [&] (std::vector<std::string> path, const std::string &keys = "",
               where site = where::current ())
      {
        const auto before = editor.current ();
        const auto step = [] (const std::string &sequence)
          {
            _send (sequence);
            // GTK joins the motions of one iteration
            const auto end
                = g_get_monotonic_time () + 40 * G_TIME_SPAN_MILLISECOND;
            while (g_get_monotonic_time () < end)
              g_main_context_iteration (nullptr, false);
          };
        if (!keys.empty ())
          step ("keydown " + keys);
        step (path.front () + "mousedown 1");
        for (const auto &to : std::span (path).subspan (1))
          step (to);
        step ("mouseup 1");
        if (!keys.empty ())
          step ("keyup " + keys);
        _wait ([&] { return editor.current () != before && settled (); },
               site);
      };
    const auto options = [&] () -> const render_options &
      { return room.view ()->accepted ()->request->options; };
    _send ("windowraise windowfocus --sync");
    _wait ([&] { return gtk_window_is_active (window); });
    gtk_test_widget_wait_for_draw (canvas);

    // start a clone circle and cancel it. the healing path is the only result
    const auto original = editor.current ();
    const auto revisions = editor.revisions ().size ();
    press ("clone");
    press ("circle");
    _send (at (30, 30) + "mousedown 1 sleep .05 " + at (36, 30));
    _wait ([&] { return strokes ().size () == 1 && editor.dragging (); });
    _send ("key Escape");
    _wait ([&] { return !editor.dragging (); });
    _send ("mouseup 1");
    _check (editor.current () == original && pressed ("circle"));
    press ("heal");
    press ("path");
    _check (!pressed ("circle") && !pressed ("clone"));
    _send ("keydown shift " + at (55, 20) + "click 1 keyup shift");
    gtk_test_widget_wait_for_draw (canvas);
    _check (editor.current () == original && !editor.dragging ()
            && pressed ("path"));
    drag ({ at (24, 20), at (40, 20), at (40, 34), at (24, 34) });
    _check (strokes ().size () == 1
            && editor.revisions ().size () == revisions + 1);
    {
      const auto &path
          = std::get<stroke> (strokes ()[0].get<drawn_shape> ("shape"));
      _check (path.closed && path.knots.size () >= 4
              && strokes ()[0].get<std::int32_t> ("algorithm") == 1);
      _check (std::abs (path.knots.front ().point.x - 24.5 / width) < .01
              && std::abs (path.knots.back ().point.y - 34.5 / height) < .01);
    }
    _check (pressed ("edit") && !pressed ("path"));

    const auto path = [&] () -> const stroke &
      { return std::get<stroke> (strokes ()[0].get<drawn_shape> ("shape")); };
    {
      const auto before = editor.current ();
      const auto knots = path ().knots;
      drag ({ at (24, 20), at (21, 17) });
      _check (std::abs (path ().knots.front ().point.x - 21.5 / width) < .01
              && path ().knots[1] == knots[1]);
      actions.send (editor.id (), undo{});
      _wait ([&] { return settled () && editor.current () == before; });
      _send ("keydown shift " + at (32, 20) + "click 1 keyup shift");
      _wait (
          [&]
            {
              return settled () && path ().knots.size () == knots.size () + 1;
            });
      _check (std::abs (path ().knots[1].point.x - 32.5 / width) < .01);
      _send ("keydown ctrl " + at (32, 20) + "click 1 keyup ctrl");
      _wait ([&] { return settled () && path ().knots[1].out.has_value (); });
      const auto old = path ().knots[1];
      drag ({ at (old.out->x * width - .5, old.out->y * height - .5),
              at (36, 15) },
            "shift");
      _check (path ().knots[1].in == old.in
              && std::abs (path ().knots[1].out->y - 15.5 / height) < .01);
      _send (at (32, 20) + "click 3");
      _wait ([&] { return settled () && path ().knots == knots; });
      _send ("keydown shift " + at (32, 27) + "click 4 keyup shift");
      _wait (
          [&]
            {
              return settled () && path ().knots[0].radius > knots[0].radius;
            });
      _check (path ().knots[0].point == knots[0].point);
      actions.send (editor.id (), undo{});
      _wait ([&] { return settled () && path ().knots == knots; });
      _send ("keydown ctrl keydown shift " + at (32, 27)
             + "click 4 keyup shift keyup ctrl");
      _wait (
          [&]
            {
              return settled () && path ().knots[0].point != knots[0].point;
            });
      _check (path ().knots.size () == knots.size ()
              && path ().knots[0].radius == knots[0].radius);
      actions.send (editor.id (), undo{});
      _wait ([&] { return settled () && path ().knots == knots; });
    }

    // the source and the shape move on their own terms
    auto first = strokes ()[0];
    const double offset = first.get ("source_x") * width;
    _check (std::abs (offset - 31) < .5);
    drag ({ at (32 + offset, 27), at (32 + offset + 10, 32) });
    _check (std::abs (strokes ()[0].get ("source_x") * width - offset - 10)
                < .5
            && std::abs (strokes ()[0].get ("source_y") * height - 5) < .5
            && strokes ()[0].get<drawn_shape> ("shape")
                   == first.get<drawn_shape> ("shape"));
    first = strokes ()[0];
    drag ({ at (32, 27), at (28, 24) });
    _check (strokes ()[0].get ("source_x") == first.get ("source_x")
            && strokes ()[0].get<drawn_shape> ("shape")
                   != first.get<drawn_shape> ("shape"));
    first = strokes ()[0];
    drag ({ at (36, 24), at (28, 32) }, "ctrl");
    _check (std::abs (strokes ()[0].get ("angle") + G_PI_2) < .1);

    // the wheel adjusts the shape under the pointer, elsewhere it zooms
    const auto scale = canvas_mapping (canvas)->scale;
    first = strokes ()[0];
    _send (at (28, 24) + "click 4");
    _wait ([&] { return strokes ()[0] != first && settled (); });
    _check (shape_area (strokes ()[0].get<drawn_shape> ("shape"),
                        { 0, 0, 960, 640 })
                ->width
            > shape_area (first.get<drawn_shape> ("shape"), { 0, 0, 960, 640 })
                  ->width);
    const auto grown = strokes ()[0];
    _check (grown.get ("source_x") == first.get ("source_x")
            && grown.get ("source_y") == first.get ("source_y"));
    _send (at (28, 24) + "click 5");
    _wait ([&] { return strokes ()[0] == first && settled (); });
    _send (at (28, 24) + "click 4");
    _wait ([&] { return strokes ()[0] == grown && settled (); });
    _send ("keydown ctrl " + at (28, 24) + "click 5 keyup ctrl");
    _wait ([&] { return strokes ()[0].get ("opacity") < 1 && settled (); });
    _check (canvas_mapping (canvas)->scale == scale);

    // controls change the new shape. the algorithm waits for the next one
    press ("fill");
    _check (strokes ()[0].get<std::int32_t> ("algorithm") == 1);
    press ("circle");
    drag ({ at (70, 40), at (76, 40) });
    _check (strokes ().size () == 2
            && strokes ()[1].get<std::int32_t> ("algorithm") == 3);
    {
      const auto &e
          = std::get<ellipse> (strokes ()[1].get<drawn_shape> ("shape"));
      _check (std::abs (e.rx * height - 6) < .3 && e.rx == e.ry);
    }
    {
      auto circle = [&]
        {
          return std::get<ellipse> (strokes ()[1].get<drawn_shape> ("shape"));
        };
      const auto absolute = circle ();
      press ("proportional border");
      _wait ([&] { return settled () && circle ().proportional; });
      _check (std::abs (circle ().rx * circle ().border - absolute.border)
              < 1e-6);
      press ("proportional border", false);
      _wait ([&] { return settled () && !circle ().proportional; });
      _check (std::abs (circle ().border - absolute.border) < 1e-6);
      drag ({ at (70 + (absolute.rx + absolute.border) * height, 40),
              at (82, 40) });
      _check (circle ().border > absolute.border
              && circle ().rx == absolute.rx);
      actions.send (editor.id (), undo{});
      _wait (
          [&]
            {
              return settled ()
                     && std::abs (circle ().border - absolute.border) < 1e-6;
            });
    }
    auto *opacity = gtk_widget_get_next_sibling (
        gtk_widget_get_parent (_find (panel, "duplicate")));
    gtk_spin_button_set_value (bauhaus::entry (opacity), 50);
    _check (strokes ()[1].get ("opacity") == .5f
            && strokes ()[0].get ("opacity") > .9f);
    press ("pick");
    _check (!pressed ("edit"));
    _wait ([&] { return !room.busy (); });
    _send (at (10, 50) + "click 1");
    _wait (
        [&]
          {
            return strokes ()[1].get<std::int32_t> ("fill") == 1 && settled ();
          });
    _check (std::abs (strokes ()[1].get ("green") - _texture (10, 50, 1))
            < 1e-3);

    // lists keep their order within a scale, and undo takes back one step
    const auto pair = strokes ();
    press ("up");
    _check (strokes ()[0] == pair[1] && strokes ()[1] == pair[0]);
    press ("down");
    _check (strokes () == pair);
    press ("duplicate");
    _check (strokes ().size () == 3
            && strokes ()[2].get ("green") == pair[1].get ("green"));
    press ("delete");
    _check (strokes () == pair);
    press ("cut");
    _wait ([&] { return settled (); });

    // the current scale takes the cut shapes. its picture is a view, never an
    // edit
    actions.send (editor.id (), replace_settings{ retouch, [&]
                                                    {
                                                      auto v = params ();
                                                      v.fields.at ("scales")
                                                          = std::int32_t (3);
                                                      return v;
                                                    }() });
    auto *bar = gtk_widget_get_next_sibling (_titled (panel, "current:"));
    gtk_widget_grab_focus (bar);
    _send ("key Right key Right");
    _wait (
        [&]
          {
            return !std::strcmp (
                gtk_label_get_text (GTK_LABEL (_titled (panel, "current:"))),
                "current: 2");
          });
    press ("paste");
    _check (strokes ()[0].get<std::int32_t> ("layer") == 2
            && strokes ()[1].get<std::int32_t> ("layer") == 2);
    const auto edited = editor.current ();
    press ("masks");
    _wait ([&] { return !room.busy () && options ().view.has_value (); });
    _check (pressed ("edit")
            && std::get<bool> (options ().view->fields.at ("coverage"))
            && !options ().through);
    press ("scale");
    _wait ([&] { return !room.busy () && options ().through == retouch; });
    _check (std::get<std::int32_t> (options ().view->fields.at ("layer")) == 2
            && room.error ().empty ());
    press ("off");
    _wait (
        [&]
          {
            return !room.busy ()
                   && std::get<bool> (options ().view->fields.at ("suppress"));
          });
    actions.send (editor.id (), set_enabled{ retouch, false });
    _wait ([&] { return !room.busy () && !options ().view; });
    actions.send (editor.id (), undo{});
    _wait ([&] { return !room.busy () && options ().view; });
    _check (editor.current () == edited && room.error ().empty ());
    gtk_widget_grab_focus (canvas);
    _send ("key Escape");
    _wait (
        [&]
          {
            return !room.busy () && !options ().view && !options ().through;
          });
    _check (!pressed ("edit") && !pressed ("masks") && !pressed ("scale")
            && !pressed ("off"));

    // an undo applies before its event reaches the panel, and takes the
    // selected shape with it
    for (const char *action : { "", "delete", "duplicate", "up", "down" })
      {
        press ("edit");
        _wait ([&] { return !room.busy (); });
        const auto chosen = [&]
          {
            return !g_str_has_suffix (gtk_label_get_text (GTK_LABEL (
                                          _titled (panel, "shape selected:"))),
                                      "none");
          };
        _send (at (70, 40) + "click 1");
        _wait ([&] { return chosen () && settled (); });
        while (!strokes ().empty ())
          _check (editor.undo ());
        if (*action)
          press (action);
        else
          gtk_spin_button_set_value (bauhaus::entry (opacity), 20);
        _check (strokes ().empty () && settled ());
        while (editor.current () != edited)
          _check (editor.redo ());
        press ("edit", false);
        _wait ([&] { return !room.busy (); });
      }

    // undo below the selection, reset and removal while the tool is active
    press ("edit");
    while (!strokes ().empty ())
      actions.send (editor.id (), undo{});
    press ("delete");
    _check (strokes ().empty ());
    while (editor.current () != edited)
      _check (actions.send (editor.id (), redo{}) == action_result::changed);
    _check (room.panels ()->reset (retouch)
            && params () == defaults ("retouch"));
    actions.send (editor.id (), undo{});
    press ("masks");
    actions.send (editor.id (), delete_instance{ retouch });
    _wait ([&] { return !room.busy (); });
    _check (room.error ().empty () && !options ().view);
    actions.send (editor.id (), undo{});
    _check (*editor.current () == *edited);

    // while a repair is edited, its source stays visible beside a later crop
    const instance_id trim{ 77 };
    auto edges = defaults ("crop");
    edges.fields.at ("right") = .5f;
    actions.send (editor.id (), add_instance{ { trim, edges } });
    _wait ([&] { return !room.busy (); });
    const auto shown = options ().region;
    _check (options ().unframed.empty () && room.panels ()->focus (retouch));
    auto *rebuilt = gtk_widget_get_parent (gtk_widget_get_parent (
        gtk_widget_get_parent (room.panels ()->control (retouch))));
    auto *tool = GTK_TOGGLE_BUTTON (_find (rebuilt, "edit"));
    gtk_toggle_button_set_active (tool, true);
    _wait (
        [&]
          {
            return !room.busy () && options ().unframed == std::set{ trim };
          });
    _check (options ().region.width == 2 * shown.width
            && options ().region.height == shown.height);
    gtk_toggle_button_set_active (tool, false);
    _wait (
        [&]
          {
            return !room.busy () && options ().unframed.empty ()
                   && options ().region == shown;
          });
    actions.send (editor.id (), delete_instance{ trim });
    _check (*editor.current () == *edited);
    _check (room.save ());
    _wait ([&] { return !room.busy (); });
  }
  _check (*document_session::open (store, photo).editor.current () != edit{});
  {
    const auto saved = document_session::open (store, photo);
    const auto &list
        = saved.editor.current ()
              ->stack.front ()
              .params.get<std::vector<operation_record>> ("strokes");
    _check (list.size () == 2 && list[0].get<std::int32_t> ("algorithm") == 1
            && list[1].get<std::int32_t> ("algorithm") == 3);
  }
  queue.drain ();
  while (g_main_context_iteration (nullptr, false))
    {
    }
  g_object_unref (app);
}
