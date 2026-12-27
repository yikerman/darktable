/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ops/blurs/settings.h"
#include "tests/unit/support/profile.h"
#include "ui/gtk_ffi.hpp"
#include "ui/panels/operation_gui.hpp"

#include <fstream>
#include <numbers>

using namespace dt;
using enum ops::blur_type;

int
main ()
{
  cases::profile paths;
  gtk_init ();
  const field_spec reversed{ .key = "x",
                             .label = "x",
                             .initial = 1.f,
                             .min = -2,
                             .max = 3,
                             .step = .25,
                             .display_scale = -4,
                             .soft_min = -1,
                             .soft_max = 2 };
  const auto limits = field_limits (reversed);
  if (limits.min != -12 || limits.max != 8 || limits.soft_min != -8
      || limits.soft_max != 4 || limits.step != 1 || limits.reset != -4
      || std::signbit (display_value (reversed, 0)))
    return 11;
  catalog_store store (paths.database);
  edit_events events;
  const auto path = paths.output / "photo";
  std::ofstream (path) << "photo";
  const auto version = import_source (store, events, path);
  auto image = std::make_shared<bound_image> (store, version, events);
  auto &editor = image->document.editor;
  auto &actions = image->actions;
  const instance_id id{ 1 };
  actions.send (editor.id (), add_instance{ { id, blurs_settings{} } });
  const auto values = [&]
    { return editor.current ()->stack.front ().params.as<blurs_settings> (); };
  const auto roundtrip = [&]
    {
      return image->document.save (store, events)
             && *document_session::open (store, version).editor.current ()
                    == *editor.current ();
    };
  const blurs_settings curve{ .type = motion,
                              .curvature = .5f,
                              .offset = -.25f };
  save_preset (store, "curve", { curve, { "type", "curvature", "offset" } });
  save_preset (store, "original",
               { blurs_settings{ .legacy_radius = 12 }, { "radius" } });
  auto *window = GTK_WINDOW (gtk_window_new ());
  auto *host = GTK_BOX (gtk_box_new (GTK_ORIENTATION_VERTICAL, 0));
  auto *scrolled = gtk_scrolled_window_new ();
  gtk_window_set_default_size (window, 300, 640);
  gtk_scrolled_window_set_child (GTK_SCROLLED_WINDOW (scrolled),
                                 GTK_WIDGET (host));
  gtk_window_set_child (window, scrolled);
  gtk::owned<GtkWidget> held;
  {
    panel_stack panels (host, store, image, events, {}, 0, editor_panels (),
                        {});
    gtk_window_present (window);
    if (!panels.focus (id))
      return 1;
    const auto field
        = [&] (const char *name) { return panels.field (id, name); };
    const auto spin
        = [&] (const char *name) { return bauhaus::entry (field (name)); };
    auto *type = GTK_DROP_DOWN (field ("type"));
    held = gtk::hold (field ("angle"));
    gtk_test_widget_wait_for_draw (panels.control (id));
    auto *shape = gtk_widget_get_prev_sibling (field ("blur_radius"));
    const auto deadline = g_get_monotonic_time () + 3 * G_TIME_SPAN_SECOND;
    while (gtk_widget_get_width (shape) < 4
           || gtk_widget_get_height (shape) != gtk_widget_get_width (shape))
      {
        if (g_get_monotonic_time () > deadline)
          g_error ("blur preview size %dx%d", gtk_widget_get_width (shape),
                   gtk_widget_get_height (shape));
        g_main_context_iteration (nullptr, false);
        g_usleep (1000);
      }
    gtk_test_accessible_assert_role (type, GTK_ACCESSIBLE_ROLE_COMBO_BOX);
    gtk_test_accessible_assert_property (bauhaus::track (held.get ()),
                                         GTK_ACCESSIBLE_PROPERTY_LABEL,
                                         "direction");
    const auto visible = [&] (ops::blur_type mode)
      {
        for (auto key : { "blades", "concavity", "linearity", "rotation" })
          if (bool (gtk_widget_get_visible (field (key))) != (mode == lens))
            return false;
        for (auto key : { "angle", "curvature", "offset" })
          if (bool (gtk_widget_get_visible (field (key))) != (mode == motion))
            return false;
        return values ().type == mode
               && gtk_drop_down_get_selected (type) == unsigned (mode);
      };
    if (!visible (lens)
        || gtk_spin_button_get_value (spin ("blur_radius")) != 8)
      return 2;
    gtk_spin_button_set_value (spin ("rotation"), 30);
    constexpr float angle = std::numbers::pi_v<float> / 6;
    if (values ().rotation != angle || !roundtrip ())
      return 3;
    gtk_drop_down_set_selected (type, unsigned (motion));
    gtk_spin_button_set_value (spin ("angle"), 30);
    if (!visible (motion) || values ().angle != -angle
        || values ().rotation != angle || !roundtrip ())
      return 4;
    for (int sign : { -1, 1 })
      {
        gtk_spin_button_set_value (spin ("angle"), 180 * sign);
        const operation_shortcut key{ GDK_KEY_a, GDK_ALT_MASK, id,
                                      "blurs",   "angle",      -sign };
        if (values ().angle != -sign * std::numbers::pi_v<float>
            || !activate_shortcut ({ &key, 1 }, key.key, key.modifiers, editor,
                                   actions)
            || !(sign * values ().angle > -std::numbers::pi_v<float>))
          return 5;
        actions.send (editor.id (), undo{});
        if (gtk_spin_button_get_value (spin ("angle")) != 180 * sign)
          return 6;
      }
    bauhaus::reset (held.get ());
    if (values ().angle != 0 || !panels.preset (id, "curve")
        || values ().curvature != .5f || values ().offset != -.25f)
      return 7;
    const auto before = editor.current ();
    gtk_drop_down_set_selected (type, unsigned (gaussian));
    if (!visible (gaussian) || !roundtrip ())
      return 8;
    actions.send (editor.id (), undo{});
    if (editor.current () != before || !visible (motion) || !panels.reset (id)
        || values () != blurs_settings{} || !visible (lens))
      return 9;
    if (!panels.preset (id, "original") || values ().legacy_radius != 12
        || gtk_widget_is_visible (field ("blur_radius")) || !panels.reset (id)
        || values () != blurs_settings{}
        || !gtk_widget_is_visible (field ("blur_radius")))
      return 13;
  }
  gtk_spin_button_set_value (bauhaus::entry (held.get ()), 90);
  if (values () != blurs_settings{} || editor.dragging ())
    return 10;
  gtk_window_destroy (window);
}
