/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "codecs/input.h"
#include "core/work_queue.h"
#include "ops/agx/settings.h"
#include "runtime/analysis.h"
#include "runtime/photo.h"
#include "tests/unit/INPUT/fixtures.h"
#include "tests/unit/support/edits.h"
#include "tests/unit/support/profile.h"
#include "ui/gtk_ffi.hpp"
#include "ui/gui/settings.hpp"
#include "ui/libs/modulegroups.hpp"

#include <algorithm>
#include <cmath>
#include <source_location>

using namespace dt;
using namespace dt::ops;

static void
_check (bool ok, std::source_location at = std::source_location::current ())
{
  if (!ok)
    g_error ("failed AgX panel check at line %u", at.line ());
}

static GtkWidget *
_child (GtkWidget *parent, int index,
        std::source_location at = std::source_location::current ())
{
  auto *w = gtk_widget_get_first_child (parent);
  while (w && index-- > 0)
    w = gtk_widget_get_next_sibling (w);
  _check (w != nullptr, at);
  return w;
}

static void
_basic (GtkWidget *box)
{
  _check (std::string_view (gtk_label_get_text (GTK_LABEL (_child (box, 0))))
          == "basic curve parameters");
  int index = 2;
  for (auto name : { "pivot relative exposure", "pivot target output",
                     "contrast", "shoulder power", "toe power" })
    gtk_test_accessible_assert_property (
        bauhaus::track (_child (box, index++)), GTK_ACCESSIBLE_PROPERTY_LABEL,
        name);
  _check (!gtk_widget_get_next_sibling (_child (box, 6)));
}

static void
_exercise (settings_store &store, bool extra)
{
  store.set_text ("plugins/darkroom/agx", "enable_curve_tab",
                  extra ? "true" : "false");
  constexpr instance_id id{ 2 };
  edit image{};
  image.stack
      = { { { 1 }, exposure_settings{ .ev = 1 } }, { id, agx_settings{} } };
  edit_session editor (cases::valid (image));
  edit_events events;
  edit_actions actions (editor, events);
  sample_receiver pending;
  const panel_context context{
    .editor = editor,
    .actions = actions,
    .events = events,
    .facts = {},
    .pick_area =
        [&] (picker_control control, prepare_sample prepare)
      {
        _check (control.id == id
                && control.space == measurement_space::working);
        pending = prepare ();
      },
    .preferences = &store
  };
  const auto panels = editor_panels ();
  auto definition = std::ranges::find (panels, std::string_view ("agx"),
                                       &panel_definition::name);
  _check (definition != panels.end ());
  auto panel = definition->build (context, id);
  const auto root = gtk::hold (panel.widget);
  const auto subscription = events.subscribe (
      [&] (const edit_event &) { panel.refresh (*context.find (id)); });
  auto *tabs = GTK_NOTEBOOK (panel.widget);
  _check (gtk_notebook_get_n_pages (tabs) == (extra ? 3 : 2));
  auto *main = gtk_notebook_get_nth_page (tabs, 0);
  auto *detail = extra ? gtk_notebook_get_nth_page (tabs, 1) : nullptr;
  auto *basic = _child (main, 6);
  _basic (basic);
  for (int i = 0; i < 3; ++i)
    {
      if (extra)
        {
          gtk_notebook_set_current_page (tabs, 1);
          _check (_child (detail, 0) == basic
                  && GTK_IS_EXPANDER (_child (detail, 1)));
          _basic (basic);
        }
      gtk_notebook_set_current_page (tabs, -1);
      gtk_notebook_set_current_page (tabs, 0);
      _check (_child (main, 6) == basic && GTK_IS_EXPANDER (_child (main, 7)));
      _basic (basic);
    }
  _check (editor.revisions ().size () == 1 && !editor.dragging ());

  auto current = [&] { return context.find<agx_settings> (id).value (); };
  auto *contrast = _child (basic, 4);
  gtk_spin_button_set_value (bauhaus::entry (contrast), 4);
  _check (current ().contrast == 4 && editor.undo ()
          && current () == agx_settings{});
  _check (editor.redo () && current ().contrast == 4);
  bauhaus::reset (contrast);
  _check (current () == agx_settings{});
  gtk_spin_button_set_value (bauhaus::entry (_child (basic, 2)), 1);
  gtk_spin_button_set_value (bauhaus::entry (panel.primary), 8);
  _check (current ().white_ev == 8
          && std::abs (current ().pivot_ev () - 1) < 1e-5f);
  bauhaus::reset (_child (basic, 2));
  _check (std::abs (current ().pivot_ev ()) < 1e-5f);
  g_signal_emit_by_name (_child (_child (main, 5), 2), "clicked");
  _check (std::abs (current ().white_ev - 5.28f) < 1e-5f);
  g_signal_emit_by_name (_child (_child (main, 5), 1), "clicked");
  const picker_values pick{ { .36f, .36f, .36f },
                            { .045f, .09f, .18f },
                            { .36f, .72f, 1.44f } };
  pending ({ pick });
  _check (std::abs (current ().black_ev + 2.2f) < 1e-5
          && std::abs (current ().white_ev - 3.3f) < 1e-5);
  g_signal_emit_by_name (gtk_widget_get_last_child (_child (basic, 2)),
                         "clicked");
  pending ({ pick });
  _check (std::abs (current ().pivot_ev () - 1) < 1e-5f);
  auto *advanced = gtk_expander_get_child (
      GTK_EXPANDER (extra ? _child (detail, 1) : _child (main, 8)));
  gtk_check_button_set_active (GTK_CHECK_BUTTON (_child (advanced, 5)), true);
  _check (current ().auto_gamma
          && !gtk_widget_get_visible (_child (advanced, 6)));
  auto *primaries = gtk_notebook_get_nth_page (tabs, -1);
  auto *pre = _child (primaries, 2);
  gtk_check_button_set_active (GTK_CHECK_BUTTON (_child (primaries, 1)), true);
  _check (current ().primaries.disabled && !gtk_widget_get_visible (pre));
  gtk_check_button_set_active (GTK_CHECK_BUTTON (_child (primaries, 1)),
                               false);
  auto *reverse = _child (pre, 11);
  gtk_check_button_set_active (GTK_CHECK_BUTTON (_child (reverse, 0)), true);
  _check (current ().primaries.reverse
          && !gtk_widget_get_visible (_child (pre, 12)));
  gtk_check_button_set_active (GTK_CHECK_BUTTON (_child (reverse, 0)), false);
  g_signal_emit_by_name (_child (reverse, 1), "clicked");
  _check (current ().primaries.inset == current ().primaries.outset
          && current ().primaries.reversal == 1);

  g_signal_emit_by_name (gtk_widget_get_last_child (panel.primary), "clicked");
  const auto snapshot = editor.current ();
  panel.unbind ();
  pending ({ pick });
  gtk_spin_button_set_value (bauhaus::entry (contrast), 5);
  _check (editor.current () == snapshot && !editor.dragging ());
  auto quick = definition->quick (context, id);
  const auto quick_root = gtk::hold (quick.widget);
  const auto previous = current ().pivot_ev ();
  gtk_spin_button_set_value (bauhaus::entry (quick.primary), 6);
  _check (current ().white_ev == 6
          && std::abs (current ().pivot_ev () - previous) < 1e-5f);
  quick.unbind ();
}

static void
_supersede (const cases::profile &paths, bool camera_last)
{
  const auto file = paths.output / "meter.dng";
  cases::write_bayer (file);
  const auto original = std::make_shared<decoded_image> (
      decode_source (pinned_source::read (file).value ()));
  auto image = *initial_edit (*original);
  for (auto &item : image.stack)
    if (item.params.is<exposure_settings> ())
      item.params = exposure_settings{ .deflicker = true };
  constexpr instance_id id{ 123 };
  image.stack.push_back ({ id, agx_settings{} });
  edit_session editor (cases::valid (image));
  edit_events events;
  edit_actions actions (editor, events);
  work_queue workers;
  sample_receiver pending;
  const panel_context context{ .editor = editor,
                               .actions = actions,
                               .events = events,
                               .facts = camera_exposure (original->facts),
                               .pick_area
                               = [&] (picker_control, prepare_sample prepare)
                                 { pending = prepare (); },
                               .original = original,
                               .workers = &workers };
  const auto panels = editor_panels ();
  const auto definition = std::ranges::find (panels, std::string_view ("agx"),
                                             &panel_definition::name);
  auto panel = definition->build (context, id);
  const auto root = gtk::hold (panel.widget);
  auto *main = gtk_notebook_get_nth_page (GTK_NOTEBOOK (panel.widget), 0);
  auto *tune = _child (main, 5);
  const auto before = editor.current ();
  const auto area
      = [&] { g_signal_emit_by_name (_child (tune, 1), "clicked"); };
  if (camera_last)
    area ();
  g_signal_emit_by_name (_child (tune, 2), "clicked");
  // finish the camera reading but leave its notification queued
  workers.drain ();
  if (!camera_last)
    area ();
  while (g_main_context_iteration (nullptr, false))
    {
    }
  _check ((editor.current () != before) == camera_last);
  pending ({ { { .36f, .36f, .36f },
               { .045f, .09f, .18f },
               { .36f, .72f, 1.44f } } });
  _check (editor.revisions ().size () == 2);
  panel.unbind ();
}

int
main ()
{
  cases::profile profile;
  gtk_init ();
  settings_store store (profile.config / "settings");
  _exercise (store, false);
  _exercise (store, true);
  _supersede (profile, false);
  _supersede (profile, true);
}
