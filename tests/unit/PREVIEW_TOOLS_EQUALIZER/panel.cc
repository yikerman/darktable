/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ops/colorequal/panel.hpp"
#include "runtime/dispatch.h"
#include "runtime/frame_output.h"
#include "tests/unit/COLOR_BOUNDARY/check.h"
#include "tests/unit/FRAME_PROJECTION/frame.h"
#include "tests/unit/support/edits.h"
#include "tests/unit/support/operations.h"
#include "tests/unit/support/profile.h"
#include "ui/panels/operation_gui.hpp"

#include <cmath>
#include <cstring>
#include <format>

using namespace dt;
using namespace dt::ops;
using cases::check;

int
main ()
{
  cases::profile paths;
  gtk_init ();
  const pinned_source file (std::array<std::uint8_t, 1>{ 7 });
  revision_resources files;
  files.originals.emplace (file.id (), file);
  edit image{};
  image.source = file.id ();
  image.working = DT_COLORSPACE_LIN_REC709;
  constexpr instance_id id{ 1 };
  const colorequal_settings values{ .chroma_size = 6 };
  image.stack = { { id, values } };
  edit_session editor (cases::valid (image));
  edit_events events;
  edit_actions actions (editor, events);
  const auto initial = editor.current ();
  constexpr pixel_rect bounds{ 0, 0, 64, 32 };
  auto rgb = image_buffer::allocate (
      bounds, { color_model::rgb, channel_role::alpha });
  for (int y = 0; y < bounds.height; ++y)
    for (int x = 0; x < bounds.width; ++x)
      {
        rgb (x, y, 0) = x < 32 ? 1 : .025f;
        rgb (x, y, 1) = x < 32 ? .05f : .7f;
        rgb (x, y, 2) = x < 16 ? .3f : x < 32 ? .4f : .05f;
        rgb (x, y, 3) = 1;
      }

  auto original = std::make_shared<const decoded_image> (
      decoded_image{ file.id (),
                     { .decoder = image_decoder::tiff,
                       .full = bounds,
                       .active = bounds,
                       .working = image.working },
                     rgb });
  auto view = std::make_shared<render_view> (editor.id (), view_id{ 1 });
  auto canvas = gtk::hold (image_canvas ("photo", view, original));
  canvas_tool tool;
  input_analysis analyze;
  analysis_receiver deliver, picked;
  std::function<input_analysis (pixel_rect)> reduce;
  int canceled = 0;
  GtkWidget *armed = nullptr;
  sample_extent extent{};
  int activations = 0;
  panel_context context{
    .editor = editor,
    .actions = actions,
    .events = events,
    .facts = {},
    .take_canvas =
        [&] (canvas_tool next)
      {
        tool = next;
        return claim_canvas (canvas.get (), std::move (next));
      },
    .cancel_pick =
        [&] (GtkWidget *button)
      {
        if (armed == button)
          {
            gtk_widget_unset_state_flags (button, GTK_STATE_FLAG_CHECKED);
            armed = nullptr;
            picked (nullptr);
          }
      },
    .analyze =
        [&] (instance_id target, measurement_grid grid,
             input_analysis operation, analysis_receiver receive)
      {
        check (target == id && grid == measurement_grid::preview);
        analyze = std::move (operation);
        deliver = std::move (receive);
        return [&] { ++canceled; };
      },
    .pick_input =
        [&] (GtkWidget *button, instance_id target, sample_extent size,
             auto make, analysis_receiver receive)
      {
        check (target == id);
        ++activations;
        extent = size;
        armed = button;
        gtk_widget_set_state_flags (button, GTK_STATE_FLAG_CHECKED, false);
        reduce = std::move (make);
        picked = std::move (receive);
      }
  };
  const auto definition
      = std::ranges::find (editor_panels (), std::string_view ("colorequal"),
                           &panel_definition::name);
  auto panel = definition->build (context, id);
  auto held = gtk::hold (panel.widget);
  auto *window = GTK_WINDOW (gtk_window_new ());
  gtk_window_set_title (window, "dt-equalizer");
  gtk_window_set_child (window, panel.widget);
  gtk_window_set_default_size (window, 360, 400);
  gtk_window_present (window);
  gtk_test_widget_wait_for_draw (panel.primary);
  auto *picker
      = gtk_widget_get_last_child (field_control (panel, "hue_shift"));
  check (gtk_widget_is_sensitive (picker));
  g_signal_emit_by_name (picker, "clicked");
  check (armed == picker && reduce && picked
         && extent == sample_extent::point);
  const auto send = [picker] (const std::string &events)
    {
      int status;
      const auto command
          = "xdotool search --onlyvisible --name ^dt-equalizer$ " + events;
      check (g_spawn_command_line_sync (command.c_str (), nullptr, nullptr,
                                        &status, nullptr)
             && !status);
      gtk_widget_queue_draw (picker);
    };
  graphene_point_t button{ gtk_widget_get_width (picker) / 2.f,
                           gtk_widget_get_height (picker) / 2.f },
      at{};
  check (gtk_widget_compute_point (picker, GTK_WIDGET (window), &button, &at));
  const int density = gtk_widget_get_scale_factor (picker);
  send (std::format (
      "windowfocus --sync mousemove --window %1 {} {} keydown ctrl click 1",
      std::lround (density * at.x), std::lround (density * at.y)));
  gtk_test_widget_wait_for_draw (picker);
  check (!armed && activations == 1);
  send ("click 1");
  gtk_test_widget_wait_for_draw (picker);
  check (armed == picker && activations == 2 && extent == sample_extent::area);
  send ("keyup ctrl");

  render_dispatch engine ({ .cache_bytes = 0 });
  const auto show = [&] (double scale)
    {
      render_options options{ .region = {}, .grid = { scale }, .through = id };
      options.region = photo_bounds (*initial, *original, options);
      const auto request = capture_request (initial, files, options);
      const auto next = view->request (request);
      const auto result = render_dispatch ().render (request, *original);
      check (view->accept (
          next, cases::preview_frame (*request, *original, result)));
      const auto accepted = view->accepted ();
      panel.preview (accepted.get ());
      return canvas_frame{ { options.region, options.grid, { 10, 20 }, 2 },
                           accepted,
                           original };
    };
  const auto old = show (1);
  // Linear Rec.709 (1, .05, .3/.4) gives JzCzHz angles +4.87 and -4.77
  // degrees. The graph starts at 20 degrees. Use the alternate half turn.
  const auto swatch = [&] (pixel_rect area)
    {
      const auto report
          = engine.analyze (old.image->request, *original, reduce (area));
      picked (&report);
      return present (report.as<std::optional<colorequal_pick>> ());
    };
  const auto region = swatch ({ 4, 4, 24, 16 });
  cases::close (region.minimum, (340 - 4.77) / 360, .002);
  cases::close (region.maximum, (340 + 4.87) / 360, .002);
  cases::close (region.mean, 340. / 360, .002);
  const auto point = swatch ({ 15, 5, 1, 1 });
  check (point.mean == point.minimum && point.mean == point.maximum);
  check (point.mean > region.mean && point.mean < region.maximum - .002f);
  gtk_test_widget_wait_for_draw (panel.primary);
  check (editor.current () == initial && engine.used () == 0);

  panel.focus (true);
  check (analyze && deliver && tool.hover && tool.scroll && tool.overlay);
  const auto late = deliver;
  panel.preview (nullptr);
  check (canceled == 1);
  const auto current = show (.5);
  constexpr pointer_sample spot{ 58, 34 };
  {
    const auto stale = engine.analyze (old.image->request, *original, analyze);
    const auto &guide = stale.as<colorequal_preview> ();
    const auto edge = present (guide.at ({ 15, 5 }));
    device_stats stats{ backend::cpu };
    device_chain chain (stats, memory_budget (16 << 20), {});
    const auto input = cases::context_of (rgb);
    const auto filtered = colorequal_cursor (chain, rgb, values, input, 15, 5);
    const auto raw = colorequal_cursor (chain, rgb, { .use_filter = false },
                                        input, 15, 5);
    cases::close (edge.hue, filtered.hue, .0001);
    cases::close (edge.saturation, filtered.saturation, .0001);
    cases::close (edge.brightness, filtered.brightness, .0001);
    check (std::abs (edge.hue - raw.hue) > .001);
    late (&stale);
    check (!tool.scroll (spot, 0, -1, old));
    check (!tool.scroll (spot, 0, -1, current));
  }
  check (!engine.used ());
  {
    const auto value
        = engine.analyze (current.image->request, *original, analyze);
    const auto &guide = value.as<colorequal_preview> ();
    check (guide.luv.bounds () == pixel_rect{ 0, 0, 32, 16 });
    check (!guide.at ({ -.51, 0 }) && guide.at ({ -.5, 0 })
           && !guide.at ({ 31.5, 0 }));
    deliver (&value);
  }
  check (engine.used () == 32 * 16 * 4 * sizeof (float));
  check (!tool.scroll (spot, 0, -1, old));
  tool.hover (spot, current);
  auto *snapshot = gtk_snapshot_new ();
  tool.overlay (snapshot, current);
  g_autoptr (GskRenderNode) overlay = gtk_snapshot_free_to_node (snapshot);
  check (overlay);
  auto *surface = cairo_image_surface_create (CAIRO_FORMAT_ARGB32, 200, 80);
  auto *cr = cairo_create (surface);
  gsk_render_node_draw (overlay, cr);
  cairo_destroy (cr);
  cairo_surface_flush (surface);
  // both discs are green before the first adjustment
  for (int x : { 58, 70 })
    {
      const auto *pixel = cairo_image_surface_get_data (surface)
                          + 34 * cairo_image_surface_get_stride (surface)
                          + 4 * x;
      std::uint32_t argb;
      std::memcpy (&argb, pixel, sizeof (argb));
      const auto green = (argb >> 8) & 255;
      check (green > (argb & 255) && green > ((argb >> 16) & 255));
    }
  cairo_surface_destroy (surface);
  tool.hover ({}, current);
  check (!colorequal_scroll (panel.widget, {}, 1));
  // Scrolling must look up the event location even without prior motion.
  auto fine = spot;
  fine.modifiers = GDK_CONTROL_MASK;
  check (tool.scroll (fine, 0, -1, current));
  const auto changed = editor.current ();
  const auto p = changed->stack.front ().params.as<colorequal_settings> ();
  // a 120.55 degree graph hue weights the 135 degree node by .918
  cases::close (p.curves[0][3], .0918, .003);
  check (p.curves[0][0] == 0 && p.curves[0][4] > 0);
  check (!tool.scroll (fine, 0, -1, current) && editor.current () == changed);
  actions.send (editor.id (), undo{});
  check (editor.current () == initial);
  panel.preview (nullptr);
  check (!engine.used ());
  fine.modifiers = GDK_ALT_MASK;
  check (tool.scroll (fine, 0, -1, current));
  auto *book = GTK_NOTEBOOK (gtk_widget_get_first_child (panel.widget));
  check (gtk_notebook_get_current_page (book) == 1);
  panel.preview (current.image.get ());
  const auto after = deliver;
  panel.unbind ();
  check (!armed);
  {
    const auto result
        = engine.analyze (current.image->request, *original, analyze);
    after (&result);
    picked (nullptr);
    check (!tool.scroll (spot, 0, -1, current));
  }
  check (engine.used () == 0 && editor.current () == initial);
  gtk_window_destroy (window);
}
