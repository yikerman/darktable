/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ops/primaries/settings.h"
#include "tests/unit/support/profile.h"
#include "ui/gtk_ffi.hpp"
#include "ui/panels/operation_gui.hpp"

#include <algorithm>
#include <fstream>
#include <numbers>

using namespace dt;
using namespace dt::ops;

int
main ()
{
  cases::profile paths;
  gtk_init ();
  catalog_store store (paths.database);
  edit_events events;
  const auto path = paths.output / "photo";
  std::ofstream (path) << "photo";
  const auto version = import_source (store, events, path);
  auto doc = document_session::open (store, version);
  auto &editor = doc.editor;
  edit_actions actions (editor, events);
  const auto session = editor.id ();
  const instance_id id{ 1 };
  actions.send (session, add_instance{ { id, defaults ("primaries") } });
  const auto def
      = std::ranges::find (editor_panels (), std::string_view ("primaries"),
                           &panel_definition::name);
  if (def == editor_panels ().end ()
      || !operation ("primaries").presets.empty ())
    return 1;
  auto panel = def->build ({ editor, actions, events, {} }, id);
  auto quick = def->quick ({ editor, actions, events, {} }, id);
  auto panel_widget = gtk::hold (panel.widget);
  auto quick_widget = gtk::hold (quick.widget);
  auto listener = events.subscribe (
      [&] (const edit_event &event)
        {
          if (const auto *change = std::get_if<live_edit> (&event))
            {
              panel.refresh (change->root->stack.front ());
              quick.refresh (change->root->stack.front ());
            }
        });
  const auto values = [&]
    {
      return editor.current ()
          ->stack.front ()
          .params.as<primaries_settings> ();
    };
  const auto enter = [] (GtkWidget *slider, double shown)
    { gtk_spin_button_set_value (bauhaus::entry (slider), shown); };
  auto *hue = field_control (panel, "achromatic_tint_hue");
  auto *purity = field_control (panel, "red_purity");
  const auto hue_limits = bauhaus::visible_limits (hue);
  const auto purity_limits = bauhaus::visible_limits (purity);
  if (hue_limits.soft_min != -180 || hue_limits.soft_max != 180
      || hue_limits.suffix != "°" || hue_limits.digits != 1
      || purity_limits.min != -99 || purity_limits.max != 400
      || purity_limits.soft_min != -50 || purity_limits.soft_max != 50
      || purity_limits.suffix != "%" || purity_limits.digits != 1
      || gtk_widget_get_next_sibling (quick.primary))
    return 2;
  enter (hue, 90.);
  const primaries_settings quarter{ .achromatic_tint_hue
                                    = std::numbers::pi_v<float> / 2 };
  if (values () != quarter)
    return 3;
  actions.send (session, undo{});
  if (values () != primaries_settings{})
    return 4;
  actions.send (session, redo{});
  if (values () != quarter)
    return 5;
  enter (quick.primary, -35.);
  enter (purity, 25.);
  const primaries_settings custom{ .red_hue
                                   = -35 * std::numbers::pi_v<float> / 180,
                                   .red_purity = .25f,
                                   .achromatic_tint_hue
                                   = quarter.achromatic_tint_hue };
  const auto saved = values ();
  if (std::abs (saved.red_hue - custom.red_hue) > 1e-7
      || saved.red_purity != custom.red_purity || !doc.save (store, events)
      || *document_session::open (store, version).editor.current ()
             != *editor.current ())
    return 6;

  save_preset (store, "quarter turn", { saved, { "red_hue", "red_purity" } });
  bauhaus::reset (purity);
  bauhaus::reset (quick.primary);
  if (values () != quarter)
    return 7;
  const auto preset = load_preset (store, "primaries", "quarter turn");
  const auto applied = apply_preset (*editor.current (), id, preset);
  if (!applied)
    return 8;
  actions.send (session,
                replace_settings{ id, (*applied)->stack.front ().params });
  if (values () != saved)
    return 9;

  actions.send (session,
                set_colors{ { .working = DT_COLORSPACE_LIN_REC709 } });
  if (values () != saved
      || editor.current ()->working != DT_COLORSPACE_LIN_REC709)
    return 10;
  listener.reset ();
  quick.unbind ();
  panel.unbind ();
  enter (hue, -90.);
  enter (quick.primary, 10.);
  if (values () != saved)
    return 11;
}
