/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "fixture.h"
#include "session/automation/pump.h"
#include "ui/lua/desktop.hpp"

using namespace dt;
using namespace dt::cases;
using automation::command_service;
using automation::lua_desktop;
using automation::lua_runtime;

namespace
{
struct desktop
{
  profile paths;
  catalog_store store{ paths.database };
  edit_events events;
  work_queue workers;
  browse_session browse;
  std::function<bool ()> poll;
  automation::main_pump pump{ [this] { return poll (); } };
  std::optional<command_service> service;
  std::vector<std::string> errors;
  std::optional<lua_runtime> lua;
  std::optional<lua_desktop> view;
  GtkWindow *window = GTK_WINDOW (gtk_window_new ());
  GtkWidget *shown = nullptr;
  std::function<void ()> reset;
  int selections = 0;

  desktop ()
  {
    service.emplace (store, events, workers,
                     automation::service_options{ .collection = &browse,
                                                  .wake = pump.remote () });
    lua.emplace (*service, events,
                 automation::lua_options{
                     .message = [this] (auto, const std::string &text)
                       { errors.push_back (text); } });
    poll = [this] { return lua->poll (); };
    view.emplace (*lua,
                  automation::lua_desktop_host{
                      .browse = &browse,
                      .selection_changed = [this] { ++selections; },
                      .mount =
                          [this] (const automation::lua_panel &panel)
                        {
                          check (panel.id == "test_lib"
                                 && panel.label == "Test"
                                 && panel.places.size () == 1);
                          check (panel.places[0].view == "lighttable"
                                 && panel.places[0].position == 100);
                          shown = panel.widget;
                          reset = panel.reset;
                          gtk_window_set_child (window, shown);
                        } });
    gtk_window_present (window);
  }

  std::string
  run (const std::string &code)
  {
    std::optional<std::string> result;
    lua->run_string ("local dt = darktable " + code,
                     [&] (bool ok, const std::string &text)
                       {
                         check (ok, text);
                         result = text;
                       });
    wait ([&] { return result.has_value (); });
    return *result;
  }

  static void
  wait (auto ready)
  {
    const auto deadline = g_get_monotonic_time () + 10 * G_TIME_SPAN_SECOND;
    while (!ready ())
      {
        check (g_get_monotonic_time () < deadline, "timed out");
        g_main_context_iteration (nullptr, false);
        g_usleep (200);
      }
  }
  void
  settle ()
  {
    wait ([this] { return !poll () && !service->poll (); });
  }
};

GtkWidget *
find (GtkWidget *root, GType type, int skip = 0)
{
  static int left;
  if (skip >= 0)
    left = skip;
  if (G_TYPE_CHECK_INSTANCE_TYPE (root, type) && left-- == 0)
    return root;
  for (auto *child = gtk_widget_get_first_child (root); child;
       child = gtk_widget_get_next_sibling (child))
    if (auto *found = find (child, type, -1))
      return found;
  return nullptr;
}

// every retained type is a GTK4 object with working properties
void
construction (desktop &d)
{
  check (d.run (R"(
    local w = dt.new_widget
    log = {}
    button = w("button"){ label = "go", ellipsize = "middle", image_position = "right",
                          clicked_callback = function(self) log[#log + 1] = "clicked " .. self.label end }
    choice = w("combobox"){ label = "size", value = 2, "small", "large",
                            changed_callback = function(self) log[#log + 1] = "chose " .. self.value end }
    entry = w("entry"){ text = "a", placeholder = "type", completion = { "alpha", "beta" },
                        changed_callback = function(self) log[#log + 1] = "typed " .. self.text end }
    check = w("check_button"){ label = "on", value = true }
    slider = w("slider"){ label = "x", hard_min = 0, hard_max = 10, soft_min = 2, soft_max = 8, digits = 1, value = 12 }
    pages = w("stack"){ w("label"){ label = "one" }, w("text_view"){ text = "two" }, active = 2 }
    box = w("box"){ orientation = "horizontal", expand = false, padding = 3,
                    w("section_label"){ label = "title" }, w("separator"){ orientation = "vertical" },
                    button, choice, entry, check, slider, pages,
                    w("file_chooser_button"){ title = "pick", is_directory = true, value = "/tmp" } }
    box.reset_callback = function() log[#log + 1] = "reset" end
    dt.register_lib("test_lib", "Test", true, true,
                    { [dt.gui.views.lighttable] = { "DT_UI_CONTAINER_PANEL_RIGHT_CENTER", 100 } }, box,
                    function(self, old, new) log[#log + 1] = "enter " .. new.id end,
                    function(self, old, new) log[#log + 1] = "leave " .. old.id end)
    return table.concat({ #box, #choice, choice.value, choice.selected, tostring(check.value), slider.value,
                          pages.active.text, box[1].label, box.orientation }, " ")
  )") == "9 2 large 2 true 10.0 two title horizontal");
  check (GTK_IS_BOX (d.shown)
         && gtk_widget_get_root (d.shown) == GTK_ROOT (d.window));
  check (d.run ("return tostring(pcall(function() button.colour = 1 end)) .. "
                "tostring(pcall(function() box[1] = button end))"
                " .. tostring(pcall(function() choice.value = 'none' end)) .. "
                "choice.value")
         == "falsefalsefalselarge");
  d.settle ();
  d.run ("log = {}");
}

void
callbacks (desktop &d)
{
  g_signal_emit_by_name (find (d.shown, GTK_TYPE_BUTTON), "clicked");
  int end = 1;
  gtk_editable_insert_text (GTK_EDITABLE (find (d.shown, GTK_TYPE_ENTRY, 1)),
                            "b", 1, &end);
  gtk_drop_down_set_selected (
      GTK_DROP_DOWN (find (d.shown, GTK_TYPE_DROP_DOWN)), 0);
  d.reset ();
  // GTK only queues. the script runs from the main loop.
  d.settle ();
  const auto log = d.run ("return table.concat(log, ',')");
  check (log == "clicked go,typed ab,chose small,reset", log);
  d.run ("log = {}");
  d.view->show_view ("darkroom");
  d.settle ();
  d.view->show_view ("lighttable");
  d.settle ();
  check (
      d.run (
          "return table.concat(log, ',') .. ' ' .. dt.gui.current_view().id")
      == "leave lighttable,enter lighttable lighttable");
  check (d.run ("return tostring(box[3] == button and button.sensitive)")
         == "true");
}

void
selection (desktop &d)
{
  const auto photo = d.paths.home / "one.tif";
  write_chart (photo);
  d.run ("first = dt.database.import('" + photo.string ()
         + "') second = first:duplicate_with_history()");
  d.browse.refresh (d.store);
  check (d.run ("local old = dt.gui.selection({ second }) return #old .. "
                "#dt.gui.selection() .. dt.gui.selection()[1].id")
         == "012");
  check (d.selections == 1
         && d.browse.selection () == std::set{ version_id{ 2 } });
  d.browse.hover (d.browse.page (0, 1).cell (0));
  check (d.run ("return dt.gui.hovered.id .. #dt.gui.action_images .. "
                "#dt.collection")
         == "112");
  check (d.run ("return first.rating .. second.rating") == "11");
  d.browse.refresh (d.store, { .minimum_rating = 1 });
  check (d.run ("return #dt.collection") == "2");
  d.browse.refresh (d.store, { .minimum_rating = 2 });
  check (d.run ("return #dt.collection .. #dt.database") == "02");
  check (d.run ("return select(2, pcall(dt.gui.selection, { first }))")
             .find ("not in the collection")
         != std::string::npos);
  check (
      d.run (
           "return select(2, pcall(function() return dt.gui.panel_hide end))")
          .find ("unavailable")
      != std::string::npos);
}

void
ownership (desktop &d)
{
  // a widget lives as long as its parent or its script object
  d.run ("box[#box + 1] = dt.new_widget('label'){ label = 'x' } "
         "collectgarbage()");
  auto *child = gtk_widget_get_last_child (d.shown);
  g_object_add_weak_pointer (G_OBJECT (child),
                             reinterpret_cast<gpointer *> (&child));
  d.run ("kept = box[#box] box[#box] = nil collectgarbage()");
  check (child && !gtk_widget_get_parent (child)
         && d.run ("return kept.label .. #box") == "x9");
  d.run ("kept = nil collectgarbage()");
  check (!child);
}

void
closing (desktop &d)
{
  d.run ("changes=0 dt.register_event('selection', 'selection-changed', "
         "function() changes=changes+1 end)");
  d.view->selection_changed ();
  d.settle ();
  check (d.run ("return changes") == "1");
  // the click is queued and a second callback is suspended when the view goes
  d.run ("ran = 0 button.clicked_callback = function() ran = ran + 1 "
         "dt.control.sleep(150) resumed = pcall(function() return "
         "button.label end) end");
  auto *press = find (d.shown, GTK_TYPE_BUTTON);
  g_signal_emit_by_name (press, "clicked");
  check (d.run ("return ran") == "1");
  g_signal_emit_by_name (press, "clicked");
  auto *panel = d.shown;
  g_object_add_weak_pointer (G_OBJECT (panel),
                             reinterpret_cast<gpointer *> (&panel));
  g_object_ref (press);
  d.view->selection_changed ();
  d.view.reset ();
  gtk_window_destroy (d.window);
  check (!panel);
  g_signal_emit_by_name (press, "clicked");
  g_object_unref (press);
  d.reset ();
  d.settle ();
  check (d.run ("return changes") == "1", "late selection signal");
  const auto after = d.run ("return ran .. tostring(resumed)");
  check (after == "1false", after);
  check (d.run ("return select(2, pcall(dt.new_widget, 'label'))")
             .find ("the view is closed")
         != std::string::npos);
  // commands do not need the view
  check (d.run ("first.rating = 4 return first.rating") == "4");
  // the next panel starts with the same numeric IDs. an old handle must not
  // reach the widget occupying its former slot
  d.view.emplace (*d.lua, automation::lua_desktop_host{ .browse = &d.browse });
  check (d.run (R"(
    local fresh=dt.new_widget("label"){label="new"}
    assert(not pcall(function() button.label="old" end))
    return fresh.label
  )") == "new");
  d.view.reset ();
  check (d.errors.empty (), d.errors.empty () ? "" : d.errors.front ());
}
}

int
main ()
{
  gtk_init ();
  try
    {
      desktop d;
      construction (d);
      callbacks (d);
      selection (d);
      ownership (d);
      closing (d);
    }
  catch (const std::exception &error)
    {
      std::fprintf (stderr, "%s\n", error.what ());
      return 1;
    }
}
