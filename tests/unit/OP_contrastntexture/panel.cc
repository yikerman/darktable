/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ops/contrastntexture/settings.h"
#include "tests/unit/support/profile.h"
#include "ui/gtk_ffi.hpp"
#include "ui/gui/settings.hpp"
#include "ui/libs/modulegroups.hpp"

#include <fstream>
#include <source_location>

using namespace dt;
using namespace dt::ops;

static void
_check (bool ok, std::source_location at = std::source_location::current ())
{
  if (!ok)
    g_error ("failed at line %u", at.line ());
}

// a 1024-pixel image at base 5 has band centers at detail levels 5, 7 and 9
static void
_graph (GtkWidget *graph, std::array<float, 3> gain)
{
  gtk_test_widget_wait_for_draw (graph);
  const int w = gtk_widget_get_width (graph),
            h = gtk_widget_get_height (graph);
  g_autoptr (GdkPaintable) paintable = gtk_widget_paintable_new (graph);
  auto *snapshot = gtk_snapshot_new ();
  gdk_paintable_snapshot (paintable, GDK_SNAPSHOT (snapshot), w, h);
  g_autoptr (GskRenderNode) node = gtk_snapshot_free_to_node (snapshot);
  _check (node);
  auto *surface = cairo_image_surface_create (CAIRO_FORMAT_ARGB32, w, h);
  auto *cr = cairo_create (surface);
  gsk_render_node_draw (node, cr);
  cairo_surface_flush (surface);
  const auto *data = cairo_image_surface_get_data (surface);
  const int stride = cairo_image_surface_get_stride (surface);
  g_autoptr (PangoLayout) layout
      = gtk_widget_create_pango_layout (graph, "-100%");
  int label;
  pango_layout_get_pixel_size (layout, &label, nullptr);
  for (int i = 0; i < 3; ++i)
    {
      const int x = label + 6 + int ((w - label - 10) * (4.5 + 2 * i) / 9);
      const int y = 4 + int ((h - 8) * (.5 - gain[i] / 1.1));
      _check (std::max (data[y * stride + 4 * x],
                        std::max (data[(y + 1) * stride + 4 * x],
                                  data[(y - 1) * stride + 4 * x]))
              > 170);
    }
  cairo_destroy (cr);
  cairo_surface_destroy (surface);
}

int
main ()
{
  cases::profile paths;
  gtk_init ();
  catalog_store store (paths.database);
  edit_events events;
  settings_store preferences (paths.output / "rc");
  const auto path = paths.output / "photo";
  std::ofstream (path) << "photo";
  const auto version = import_source (store, events, path);
  auto image = std::make_shared<bound_image> (store, version, events);
  auto &editor = image->document.editor;
  const auto send = [&] (edit_command change)
    {
      _check (image->actions.send (editor.id (), std::move (change))
              == action_result::changed);
    };
  constexpr instance_id id{ 1 }, other{ 2 };
  send (add_instance{ { id, contrastntexture_settings{}, false } });
  send (add_instance{ { other, defaults ("sigmoid") } });
  const auto read = [&]
    {
      return editor.current ()
          ->stack.front ()
          .params.as<contrastntexture_settings> ();
    };
  input_facts facts{};
  facts.full = facts.active = { 0, 0, 1024, 16 };
  auto original = std::make_shared<decoded_image> (
      editor.current ()->source, facts,
      image_buffer::allocate (facts.full,
                              { color_model::rgb, channel_role::alpha }));
  auto *window = GTK_WINDOW (gtk_window_new ());
  auto *host = GTK_BOX (gtk_box_new (GTK_ORIENTATION_VERTICAL, 0));
  gtk_window_set_child (window, GTK_WIDGET (host));
  auto *canvas = image_canvas (
      "preview", std::make_shared<render_view> (editor.id (), view_id{ 1 }),
      original);
  gtk_box_append (host, canvas);
  gtk::owned<GtkWidget> stale;
  {
    panel_stack panels (host, store, image, events, {}, 0, editor_panels (),
                        {}, {}, {}, original, [canvas] (canvas_tool tool)
                          { return claim_canvas (canvas, std::move (tool)); },
                        { .preferences = &preferences });
    gtk_window_present (window);
    _check (panels.focus (id));
    const auto field
        = [&] (const char *key) { return panels.field (id, key); };
    auto *base = field ("base_detail_level");
    _check (bauhaus::visible_limits (base).max == 7);
    _check (gtk_spin_button_get_digits (bauhaus::entry (field ("noise_bias")))
            == 4);
    auto *expander
        = GTK_EXPANDER (gtk_widget_get_next_sibling (field ("noise_bias")));
    _check (!gtk_expander_get_expanded (expander));
    gtk_expander_set_expanded (expander, true);
    auto *graph = gtk_aspect_frame_get_child (
        GTK_ASPECT_FRAME (gtk_expander_get_child (expander)));
    gtk_test_accessible_assert_role (graph, GTK_ACCESSIBLE_ROLE_IMG);
    _check (preferences.text ("plugins/darkroom/contrastntexture",
                              "expand_gain_graph")
            == "true");
    auto *coarse = field ("gain_coarse");
    stale = gtk::hold (coarse);
    const auto toggle = [&] (const char *key)
      { return gtk_widget_get_last_child (field (key)); };
    const auto shown = [&]
      {
        render_options options{};
        adjust_view (canvas, options);
        return options.view;
      };
    for (const auto &[key, band] :
         { std::pair{ "gain_coarse", texture_band::coarse },
           { "gain_medium", texture_band::medium },
           { "gain_fine", texture_band::fine },
           { "base_detail_level", texture_band::lowpass } })
      {
        g_signal_emit_by_name (toggle (key), "clicked");
        _check (shown ()
                == view_of<contrastntexture_settings> (
                    id, contrastntexture_view{ band }));
        _check (
            gtk_toggle_button_get_active (GTK_TOGGLE_BUTTON (toggle (key))));
        _check (editor.current ()->stack.front ().enabled);
      }
    _check (canvas_key (canvas, GDK_KEY_Escape, {}));
    _check (!shown ());
    _check (gtk_widget_grab_focus (toggle ("gain_medium")));
    g_signal_emit_by_name (toggle ("gain_medium"), "clicked");
    _check (shown ().has_value ());
    _check (panels.focus (other));
    _check (!shown ());
    _check (panels.focus (id));
    gtk_spin_button_set_value (bauhaus::entry (field ("gain_medium")), 10);
    gtk_spin_button_set_value (bauhaus::entry (coarse), 25);
    _graph (graph, { .25f, .1f, 0 });
    gtk_spin_button_set_value (bauhaus::entry (field ("gain_fine")), -25);
    _graph (graph, { .25f, .1f, -.25f });
    _check (read ().gain_coarse == .25f && read ().gain_medium == .1f
            && read ().gain_fine == -.25f);
    save_preset (store, "texture",
                 { read (), { "gain_fine", "gain_coarse" } });
    send (undo{});
    _check (read ().gain_coarse == .25f && read ().gain_medium == .1f
            && read ().gain_fine == 0);
    _check (panels.reset (id) && read () == contrastntexture_settings{});
    _graph (graph, { 0, 0, 0 });
    _check (panels.preset (id, "texture"));
    _graph (graph, { .25f, 0, -.25f });
    g_signal_emit_by_name (toggle ("gain_fine"), "clicked");
    _check (shown ().has_value ());
  }
  const auto before = editor.current ();
  gtk_spin_button_set_value (bauhaus::entry (stale.get ()), 100);
  g_signal_emit_by_name (gtk_widget_get_last_child (stale.get ()), "clicked");
  render_options options{};
  adjust_view (canvas, options);
  _check (!options.view && !editor.dragging () && before == editor.current ());
  gtk_window_destroy (window);
  _check (bool (image->document.save (store, events)));
  const auto reopened = document_session::open (store, version);
  _check (*reopened.editor.current () == *before);
}
