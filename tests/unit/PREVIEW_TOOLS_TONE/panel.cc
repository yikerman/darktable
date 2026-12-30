/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ops/toneequal/panel.hpp"
#include "runtime/dispatch.h"
#include "runtime/frame_output.h"
#include "tests/unit/COLOR_BOUNDARY/check.h"
#include "tests/unit/FRAME_PROJECTION/frame.h"
#include "tests/unit/support/edits.h"
#include "tests/unit/support/profile.h"
#include "ui/gtk_ffi.hpp"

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
  constexpr instance_id id{ 1 };
  image.stack = { { id,
                    toneequal_settings{ .method = toneequal_method::value,
                                        .details = toneequal_filter::none },
                    false } };
  edit_session editor (cases::valid (image));
  edit_events events;
  edit_actions actions (editor, events);
  const auto initial = editor.current ();
  constexpr pixel_rect bounds{ 0, 0, 32, 16 };
  auto rgb = image_buffer::allocate (
      bounds, { color_model::rgb, channel_role::alpha });
  for (int y = 0; y < bounds.height; ++y)
    for (int x = 0; x < bounds.width; ++x)
      for (int c = 0; c < 4; ++c)
        rgb (x, y, c) = c == 3 ? 1 : x < 16 ? .0625f : .5f;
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
  int claims = 0;
  panel_context context{ .editor = editor,
                         .actions = actions,
                         .events = events,
                         .facts = {},
                         .take_canvas = [&] (canvas_tool next)
                           {
                             ++claims;
                             tool = next;
                             return claim_canvas (canvas.get (),
                                                  std::move (next));
                           } };
  auto panel = toneequal_panel (context, id);
  auto held = gtk::hold (panel.widget);
  auto *mask = GTK_TOGGLE_BUTTON (
      gtk_widget_get_last_child (gtk_widget_get_last_child (held.get ())));
  panel.focus (true);
  check (claims == 1);
  render_dispatch engine ({ .cache_bytes = 0 });
  const auto present = [&] (double scale)
    {
      const auto root = editor.current ();
      render_options options{ .region = {}, .grid = { scale } };
      if (root->stack.front ().enabled)
        options.readings.insert (id);
      options.region = photo_bounds (*root, *original, options);
      auto request = capture_request (root, files, options);
      const auto wanted = view->request (request);
      auto result = engine.render (request, *original);
      check (view->accept (
          wanted, cases::preview_frame (*request, *original, result)));
      auto accepted = view->accepted ();
      const auto &reports = accepted->frame->readings;
      const auto report = reports.find (id);
      panel.reading (report == reports.end () ? nullptr : &report->second);
      return canvas_frame{ { options.region, options.grid, { 10, 20 }, 2 },
                           accepted,
                           original };
    };
  constexpr pointer_sample here{ 34, 28 };
  const auto disabled = present (1);
  check (disabled.image->frame->readings.empty ());
  check (!tool.scroll (here, 1, 0, disabled));
  check (editor.current () == initial);
  check (tool.scroll (here, 0, -1, disabled));
  const auto enabled = editor.current ();
  check (enabled->stack.front ().enabled);
  check (enabled->stack.front ().params == initial->stack.front ().params);
  check (tool.scroll (here, 0, -1, disabled));
  check (editor.current () == enabled);

  gtk_toggle_button_set_active (mask, true);
  gtk_toggle_button_set_active (mask, false);
  const auto old = present (1), current = present (.5);
  check (claims == 1);
  // at half scale the same display position now sees the right-hand patch
  tool.hover (here, old);
  tool.scroll (here, 0, -1, old);
  check (editor.current () == enabled);
  tool.hover (here, current);
  panel.reading (nullptr);
  tool.scroll (here, 0, -1, current);
  check (editor.current () == enabled);
  panel.reading (&current.image->frame->readings.at (id));
  check (tool.scroll (here, 0, -1, current));
  const auto changed = editor.current ();
  const auto settings
      = changed->stack.front ().params.as<toneequal_settings> ();
  check (settings.bands[7] > .2f && settings.bands[4] < .05f);
  tool.scroll (here, 0, -1, current);
  check (editor.current () == changed);
  actions.send (editor.id (), set_enabled{ id, false });
  const auto off = editor.current ();
  panel.focus (false);
  check (!tool.scroll (here, 0, -1, current));
  check (editor.current () == off);
  panel.focus (true);
  panel.unbind ();
  check (!tool.scroll (here, 0, -1, current));
  check (editor.current () == off);
}
