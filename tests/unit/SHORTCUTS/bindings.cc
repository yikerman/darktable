/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "tests/unit/DESK/steps.h"
#include "tests/unit/INPUT/fixtures.h"
#include "tests/unit/support/gtk_x11.h"
#include "tests/unit/support/profile.h"
#include "ui/gui/shortcuts.hpp"
#include "ui/libs/file_jobs.hpp"
#include <algorithm>

using namespace dt;
using namespace dt::cases;
using inputs::kind;
using inputs::phase;

namespace
{
const inputs::control key{ kind::key, GDK_KEY_j }, knob{ kind::knob, 7 },
    axis{ kind::axis, 0 };
const shortcut_target ev{ "ev", "exposure", shortcut_effect::up, 1 };
const shortcut_set bindings{ { key, ev }, { knob, ev }, { axis, ev } };

void
_check_set (desk &d)
{
  check (read_shortcuts (write_shortcuts (bindings)) == bindings);
  for (const char *bad : { "x", "[(99,1,0,0,'undo','',0,0,1,false)]",
                           "[(0,1,0,0,'undo','',0,0,nan,false)]" })
    {
      try
        {
          read_shortcuts (bad);
          check (false);
        }
      catch (const std::invalid_argument &)
        {
        }
    }
  auto &actions = d.actions ();
  auto general = actions.add ({ "general",
                                "general",
                                [] (const action_call &) {},
                                {},
                                { { GDK_KEY_j } } });
  auto local = actions.add ({ "local",
                              "local",
                              [] (const action_call &) {},
                              { "lighttable" },
                              { { GDK_KEY_j } } });
  check (actions.match ({ GDK_KEY_j }, "lighttable") == local);
  check (actions.match ({ GDK_KEY_j }, "darkroom") == general);
  check (actions.conflicts (bindings.front ()).size () == 1);
  shortcuts::propose (d, GTK_WIDGET (d.window ()), bindings.front ());
  wait ([] { return window ("shortcut conflict"); });
  auto answer = [] (int index)
    {
      auto *dialog = window ("shortcut conflict");
      check (gtk_widget_activate_action (GTK_WIDGET (dialog),
                                         "prompt.activate", "u", index));
      wait ([] { return !window ("shortcut conflict"); });
    };
  answer (1);
  check (actions.match ({ GDK_KEY_j }, "darkroom") == general);
  shortcuts::propose (d, GTK_WIDGET (d.window ()), bindings.front ());
  wait ([] { return window ("shortcut conflict"); });
  answer (0);
  check (actions.lookup (key, "darkroom") == bindings.front ()
         && actions.match ({ GDK_KEY_j }, "lighttable") == local);
  shortcuts::store (d, bindings);
  const auto prior = actions.lookup ({ kind::key, GDK_KEY_h }, "lighttable");
  check (prior.has_value ());
  shortcuts::store (d, actions.remove (*prior));
  check (!actions.match ({ GDK_KEY_h }, "lighttable"));
  shortcuts::store (d, bindings);
  check (d.run ("shortcut/devices"));
  check (posted (d, "no input devices connected"));
  bool down = false, ran = false;
  action_spec hold{ "hold",
                    "hold",
                    [&] (const action_call &) { down = true; },
                    {},
                    { { GDK_KEY_F7 } } };
  hold.release = [&] (desk &) { down = false; };
  auto keep = actions.add (std::move (hold));
  auto nested = actions.add ({ "nested",
                               "nested",
                               [&] (const action_call &) { ran = down; },
                               {},
                               { { GDK_KEY_F8 } } });
  send ("windowfocus --sync keydown F7 key F8");
  wait ([&] { return ran && down; });
  send ("keyup F7");
  wait ([&] { return !down; });
  send ("keydown F7");
  wait ([&] { return down; });
  actions.cancel ();
  check (!down);
  send ("keyup F7");
}

void
_check_replacement (GtkApplication *app, const profile &paths)
{
  const auto config = paths.config / "bindings.ini";
  const inputs::control f8{ kind::key, GDK_KEY_F8 }, h{ kind::key, GDK_KEY_h };
  const shortcut_set pair{
    { f8, { "select" } },
    { f8, { "ev", "exposure", shortcut_effect::down, -1, 2.5 } }
  };
  const shortcut global{ f8, { "fullscreen" } };
  const auto answer = [] (const char *title, unsigned index)
    {
      wait ([&] { return window (title); });
      check (gtk_widget_activate_action (GTK_WIDGET (window (title)),
                                         "prompt.activate", "u", index));
      wait ([&] { return !window (title); });
    };
  {
    desktop d (app, paths.database, config);
    auto &actions = d.actions ();
    const auto client = GTK_WIDGET (d.window ());
    shortcuts::import_bindings (d, client, write_shortcuts (pair));
    answer ("import shortcuts", 0);
    check (actions.changes () == pair);
    shortcuts::propose (d, client, global);
    wait ([] { return window ("shortcut conflict"); });
    for (const char *part : { "select single image", "exposure", "down",
                              "speed 2.5", "instance -1", "fullscreen" })
      check (find (GTK_WIDGET (window ("shortcut conflict")),
                   [&] (GtkWidget *w)
                     {
                       return GTK_IS_LABEL (w)
                              && std::string_view (
                                     gtk_label_get_text (GTK_LABEL (w)))
                                     .contains (part);
                     }));
    answer ("shortcut conflict", 1);
    check (actions.changes () == pair);
    shortcuts::import_bindings (d, client, write_shortcuts ({ global }));
    answer ("import shortcuts", 1);
    check (actions.changes () == pair);
    const auto saved = d.settings ().text ("accel", "bindings");
    for (const auto &bad :
         { shortcut_set{ global, pair[1] }, shortcut_set{ pair[0], pair[0] },
           shortcut_set{
               { h, { "ev", "exposure", shortcut_effect::toggle } } },
           shortcut_set{
               { h, { "absent", "exposure", shortcut_effect::up } } },
           shortcut_set{ { h, { "ev", "unavailable", shortcut_effect::up } } },
           shortcut_set{ { h, { "unavailable" } } } })
      {
        try
          {
            shortcuts::import_bindings (d, client, write_shortcuts (bad));
            check (false);
          }
        catch (const std::invalid_argument &)
          {
          }
        check (actions.changes () == pair
               && d.settings ().text ("accel", "bindings") == saved);
      }
    const auto original = *actions.lookup (h, "lighttable");
    shortcuts::store (d, actions.assign (original));
    shortcuts::store (d, actions.remove (original));
    check (!actions.lookup (h, "lighttable"));
    d.settings ().save ();
  }
  {
    desktop d (app, paths.database, config);
    auto &actions = d.actions ();
    check (!actions.lookup (h, "lighttable")
           && actions.lookup (f8, "lighttable") == pair[0]
           && actions.lookup (f8, "darkroom") == pair[1]);
    shortcuts::propose (d, GTK_WIDGET (d.window ()), global);
    answer ("shortcut conflict", 0);
    check (actions.lookup (f8, "lighttable") == global
           && actions.lookup (f8, "darkroom") == global);
    actions.replace ({ { h, { "inactive script" } } }, true);
    check (actions.lookup (h, "lighttable")->target.name == "shortcut/help");
  }
}

void
_check_input (desk &d)
{
  auto *room = d.editor ();
  send ("windowfocus --sync");
  wait ([&]
          { return gtk_window_is_active (d.window ()) && room->current (); });
  auto image = room->current ();
  auto &editor = image->document.editor;
  auto ctl = shortcuts::service (d);
  const auto initial = editor.current ();
  const auto length = editor.revisions ().size ();
  const auto no_exposure = [&]
    {
      return std::ranges::none_of (
          editor.current ()->stack, [] (const instance &i)
            { return i.params.is<exposure_settings> (); });
    };
  check (no_exposure ());
  const shortcut unavailable{ { kind::key, GDK_KEY_F9 },
                              { "smooth", "demosaic", shortcut_effect::up } };
  shortcuts::store (d, d.actions ().assign (unavailable));
  check (ctl->dispatch ({ unavailable.input, phase::press }));
  check (ctl->dispatch ({ unavailable.input, phase::release }));
  check (editor.current () == initial
         && editor.revisions ().size () == length);
  shortcuts::store (d, bindings);
  send ("windowfocus --sync key e");
  auto typing
      = [&] { return GTK_IS_EDITABLE (gtk_window_get_focus (d.window ())); };
  wait (typing);
  send ("key Escape");
  wait ([&] { return !typing (); });
  check (editor.current () == initial && no_exposure ());
  send ("windowfocus --sync key e");
  wait (typing);
  send ("key Return");
  wait ([&] { return !typing (); });
  check (editor.current () == initial && no_exposure ());
  send ("windowfocus --sync key e");
  wait (typing);
  send ("key 1 Return");
  wait ([&] { return !typing () && !no_exposure (); });
  check (editor.revisions ().size () == length + 1);
  check (d.run ("undo") && editor.current () == initial);
  room->add_exposure ();
  room->add_exposure ();
  const auto root = editor.current ();
  const auto n = editor.revisions ().size ();
  const auto a = root->stack[root->stack.size () - 2].id,
             b = root->stack.back ().id;
  auto value = [&] (instance_id id)
    {
      return present (find_instance (*editor.current (), id))
          .params.as<exposure_settings> ()
          .ev;
    };
  auto preferred = ev;
  preferred.instance = 0;
  check (shortcuts::resolve (d, preferred) == b);
  check (room->panels ()->focus (a));
  check (shortcuts::resolve (d, preferred) == a);
  d.settings ().set_text ("accel", "prefer_focused", "0");
  check (shortcuts::resolve (d, preferred) == b);
  d.settings ().set_text ("accel", "prefer_unmasked", "1");
  const mask_id first_mask{ 41 }, second_mask{ 42 };
  check (
      image->actions.send (
          editor.id (), set_masks{ .target = a,
                                   .coverage = first_mask,
                                   .changes = { { first_mask, { a, .5f } } },
                                   .blend_enabled = false })
      == action_result::changed);
  check (image->actions.send (
             editor.id (),
             set_masks{ .target = b,
                        .coverage = second_mask,
                        .changes = { { second_mask, { b, .5f } } } })
         == action_result::changed);
  check (shortcuts::resolve (d, preferred) == a);
  d.settings ().set_text ("accel", "prefer_unmasked", "0");
  check (shortcuts::resolve (d, preferred) == b);
  check (d.run ("undo") && d.run ("undo") && editor.current () == root);
  d.settings ().set_text ("accel", "select_order", "1");
  check (shortcuts::resolve (d, preferred) == a);
  preferred.instance = -1;
  check (shortcuts::resolve (d, preferred) == b);
  preferred.instance = 3;
  check (!shortcuts::resolve (d, preferred));
  check (shortcuts::pointed (d, room->exposure_slider (a))->name == "ev");
  send ("key j");
  wait ([&] { return value (a) == .05f && !editor.dragging (); });
  check (value (b) == 0 && editor.revisions ().size () == n + 1);
  check (d.run ("undo") && editor.current () == root);
  auto feed = [&] (inputs::events events, std::source_location site
                                          = std::source_location::current ())
    {
      for (auto e : events)
        check (ctl->dispatch (e), site);
    };
  inputs::midi midi (0);
  const std::uint8_t move[]{ 0xb0, 7, 65, 7, 66, 7, 67, 7, 68 };
  feed (midi.read (move));
  check (value (a) == .15f && editor.dragging ()
         && editor.accepted () == root);
  ctl->unplug (kind::note, 0);
  check (!editor.dragging () && editor.current () == root);
  const std::uint8_t up[]{ 7, 69, 7, 70 };
  feed (midi.read (up));
  wait ([&] { return !editor.dragging (); });
  check (value (a) == .1f && value (b) == 0
         && editor.revisions ().size () == n + 1);
  check (d.run ("undo") && editor.current () == root);
  feed ({ { axis, phase::move, 1 },
          { axis, phase::move, 2 },
          { axis, phase::release } });
  check (value (a) == .15f && editor.revisions ().size () == n + 1);
  check (d.run ("undo") && editor.current () == root);
  feed ({ { axis, phase::move, -1 } });
  ctl->unplug (kind::pad, 0);
  check (!editor.dragging () && editor.current () == root);
  feed ({ { key, phase::press },
          { key, phase::press },
          { { kind::key, GDK_KEY_j, 0, GDK_CONTROL_MASK }, phase::release } });
  check (value (a) == .1f && editor.revisions ().size () == n + 1);
  check (d.run ("undo") && editor.current () == root);
  d.settings ().set_text ("accel", "enable_fallbacks", "1");
  send ("key shift+j");
  wait ([&] { return !editor.dragging () && value (a) == .5f; });
  check (d.run ("undo") && editor.current () == root);

  // a shifted symbol is released after the modifier
  auto extras = bindings;
  extras.push_back ({ { kind::key, GDK_KEY_plus }, ev });
  extras.push_back ({ { kind::button, 2, 0, GDK_ALT_MASK }, ev });
  extras.push_back ({ { kind::scroll, 0, 0, GDK_ALT_MASK }, ev });
  shortcuts::store (d, extras);
  send ("keydown Shift_L keydown equal keyup Shift_L keyup equal");
  wait ([&] { return value (a) == .05f && !editor.dragging (); });
  check (d.run ("undo") && editor.current () == root);
  send ("mousemove --window %1 530 405 keydown Alt_L click 2 keyup Alt_L");
  wait ([&] { return value (a) == .05f && !editor.dragging (); });
  check (d.run ("undo") && editor.current () == root);
  send ("keydown Alt_L click --repeat 2 --delay 30 4 keyup Alt_L");
  wait ([&] { return value (a) == .1f && !editor.dragging (); });
  check (d.run ("undo") && editor.current () == root);
  const inputs::control ctrl{ kind::scroll, 0, 0, GDK_CONTROL_MASK };
  auto second = ev;
  second.instance = 2;
  extras.push_back ({ ctrl, second });
  shortcuts::store (d, extras);
  feed ({ { { kind::scroll, 0, 0, GDK_ALT_MASK }, phase::move, 1 },
          { ctrl, phase::move, 1 } });
  wait ([&] { return !editor.dragging (); });
  check (value (a) == .05f && value (b) == .05f
         && editor.revisions ().size () == n + 2);
  check (d.run ("undo") && value (a) == .05f && value (b) == 0);
  check (d.run ("undo") && editor.current () == root);
  auto *slider = room->exposure_slider (a);
  auto *track = bauhaus::track (slider);
  auto *host = GTK_WIDGET (d.window ());
  const int scale = gtk_widget_get_scale_factor (track);
  send (std::format ("windowsize %1 {} {}", 1240 * scale, 930 * scale));
  wait ([&] { return gtk_widget_get_height (host) >= 900; });
  check (gtk_widget_grab_focus (track));
  gtk_test_widget_wait_for_draw (track);
  float x, y;
  wait (
      [&]
        {
          graphene_rect_t box;
          check (gtk_widget_compute_bounds (track, host, &box));
          x = box.origin.x + .5f * box.size.width;
          y = box.origin.y + .5f * box.size.height;
          auto *hit = gtk_widget_pick (host, x, y, GTK_PICK_DEFAULT);
          return hit && (hit == track || gtk_widget_is_ancestor (hit, track));
        });
  const auto pointer = std::format ("mousemove --window %1 {} {} ",
                                    int (x * scale), int (y * scale));
  send (pointer + "click 2");
  wait ([&] { return bauhaus::visible_limits (slider).soft_max == 18; });
  // the full range spans 36 EV. its stepping order is one tenth of an EV
  send ("key j");
  wait ([&] { return value (a) == .1f && !editor.dragging (); });
  check (d.run ("undo") && editor.current () == root);
  d.settings ().set_text ("bauhaus", "zoom_step", "0");
  send ("key j");
  wait ([&] { return value (a) == .05f && !editor.dragging (); });
  check (d.run ("undo") && editor.current () == root);
  check (d.run ("shortcut/mapping"));
  send (pointer + "key F8");
  wait (
      [&]
        {
          return d.actions ()
              .lookup ({ kind::key, GDK_KEY_F8 }, "darkroom")
              .has_value ();
        });
  auto bound = d.actions ().lookup ({ kind::key, GDK_KEY_F8 }, "darkroom");
  check (bound->target.name == "ev" && bound->target.operation == "exposure");
  send ("key Escape");
  wait ([&] { return !ctl->mapping (); });
  shortcuts::store (d, bindings);
  check (d.run ("second_window"));
  wait (
      [&]
        {
          return room->window (true)
                 && gtk_widget_get_mapped (GTK_WIDGET (room->window (true)));
        });
  send ("search --onlyvisible --name '^second preview$' windowfocus --sync");
  wait ([&] { return gtk_window_is_active (room->window (true)); });
  const auto key_event = [] (const char *command)
    {
      int status;
      check (g_spawn_command_line_sync (command, nullptr, nullptr, &status,
                                        nullptr)
             && !status);
    };
  key_event ("xdotool key j");
  wait ([&] { return value (a) == .05f && !editor.dragging (); });
  check (d.run ("undo") && editor.current () == root);
  key_event ("xdotool keydown j");
  wait ([&] { return editor.dragging ().has_value (); });
  send ("windowfocus --sync");
  wait ([&] { return !editor.dragging () && editor.current () == root; });
  key_event ("xdotool keyup j");
  check (d.run ("second_window"));
  auto *entry = gtk_entry_new ();
  gtk_overlay_add_overlay (room->canvas_overlay (), entry);
  check (gtk_widget_grab_focus (entry));
  send ("key j");
  wait (
      [&]
        {
          return std::string_view (
                     gtk_editable_get_text (GTK_EDITABLE (entry)))
                 == "j";
        });
  check (editor.current () == root);
  gtk_overlay_remove_overlay (room->canvas_overlay (), entry);
  check (d.run ("shortcut/editor"));
  wait ([] { return window ("shortcuts"); });
  auto *receiver = GTK_WIDGET (window ("shortcuts"));
  auto *search
      = find (receiver,
              [] (GtkWidget *w)
                {
                  return GTK_IS_SEARCH_ENTRY (w)
                         && g_strcmp0 (gtk_search_entry_get_placeholder_text (
                                           GTK_SEARCH_ENTRY (w)),
                                       "search actions list")
                                == 0;
                });
  check (search);
  gtk_editable_set_text (GTK_EDITABLE (search), "exposure");
  g_signal_emit_by_name (search, "search-changed");
  click (receiver, "record");
  check (bool (ctl->learn));
  ctl->dispatch ({ { kind::knob, 99 }, phase::move, 1 });
  check (!ctl->learn
         && d.actions ().lookup ({ kind::knob, 99 }, "darkroom").has_value ());
  shortcuts::store (d, bindings);
  click (receiver, "close");
  wait ([] { return !window ("shortcuts"); });
  send ("windowfocus --sync");
  check (gtk_widget_grab_focus (room->canvas ()));
  feed ({ { axis, phase::move, 1 } });
  check (editor.dragging ().has_value ());
  d.show ("lighttable");
  wait ([&] { return !d.editor (); });
  check (!editor.dragging () && editor.current () == root);
}
}

int
main ()
{
  profile paths;
  gtk_init ();
  g_set_prgname ("darktable");
  g_set_application_name ("darktable");
  g_log_set_writer_func (cases::popup_log, nullptr, nullptr);
  auto *app = gtk_application_new ("org.darktable.test.shortcuts",
                                   G_APPLICATION_NON_UNIQUE);
  check (g_application_register (G_APPLICATION (app), nullptr, nullptr));
  {
    desktop d (app, paths.database);
    const auto file = paths.home / "a.tif";
    write_chart (file);
    import_files (d, { file });
    wait ([&] { return !d.busy () && d.browse ().size () == 1; }, 10);
    _check_set (d);
    check (d.open (d.browse ().page (0, 1).rows.front ().id));
    wait ([&] { return d.editor () && d.editor ()->current () && !d.busy (); },
          10);
    _check_input (d);
    d.settings ().save ();
  }
  {
    desktop d (app, paths.database);
    check (d.actions ().changes () == bindings);
    for (const auto &s : bindings)
      check (d.actions ().lookup (s.input, "darkroom") == s);
    send ("windowfocus --sync key ctrl+q");
    wait ([&] { return !d.window (); });
  }
  {
    desktop d (app, paths.database);
    shortcuts::show_editor (d, ev);
    wait ([] { return window ("shortcuts"); });
    auto held = gtk::hold (window ("shortcuts"));
    auto record = gtk::hold (button (GTK_WIDGET (held.get ()), "record"));
    g_signal_emit_by_name (record.get (), "clicked");
    check (bool (shortcuts::service (d)->learn));
    d.close ();
    wait ([&] { return !d.window (); });
    g_signal_emit_by_name (record.get (), "clicked");
  }
  _check_replacement (app, paths);
  g_object_unref (app);
}
