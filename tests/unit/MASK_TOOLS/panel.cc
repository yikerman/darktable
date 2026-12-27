/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ops/exposure/settings.h"
#include "tests/unit/INPUT/fixtures.h"
#include "tests/unit/support/edits.h"
#include "tests/unit/support/profile.h"
#include "ui/views/darkroom.hpp"

#include <source_location>

using namespace dt;
namespace
{
void
check (bool ok, std::source_location at = std::source_location::current ())
{
  if (!ok)
    g_error ("mask controls failed at %u", at.line ());
}
void
wait (auto ready, std::source_location at = std::source_location::current ())
{
  const auto end = g_get_monotonic_time () + 5 * G_TIME_SPAN_SECOND;
  while (!ready () && g_get_monotonic_time () < end)
    {
      while (g_main_context_iteration (nullptr, false))
        {
        }
      g_usleep (1000);
    }
  check (ready (), at);
}
GtkWidget *
find (GtkWidget *w, std::string_view name)
{
  if (name == gtk_widget_get_name (w))
    return w;
  for (auto *child = gtk_widget_get_first_child (w); child;
       child = gtk_widget_get_next_sibling (child))
    if (auto *found = find (child, name))
      return found;
  return nullptr;
}
}

int
main ()
{
  cases::profile paths;
  g_autoptr (GtkApplication) app = gtk_application_new (
      "org.darktable.test.mask-tools", G_APPLICATION_NON_UNIQUE);
  check (g_application_register (G_APPLICATION (app), nullptr, nullptr));
  catalog_store store (paths.database);
  edit_events events;
  work_queue workers{ 2 };
  const auto file = paths.output / "range.tif";
  cases::write_chart (file);
  const auto id = import_source (store, events, file);
  auto saved = document_session::open (store, id);
  auto image = *saved.editor.current ();
  constexpr instance_id op{ 5 };
  image.stack = { { op, exposure_settings{ 1 } } };
  saved.editor.apply (cases::valid (image));
  check (saved.save (store, events));

  int status;
  check (g_spawn_command_line_sync ("xdotool mousemove 0 0", nullptr, nullptr,
                                    &status, nullptr)
         && !status);
  darkroom room (app, store, events, workers);
  check (room.open (id));
  wait ([&] { return room.current () && !room.busy (); });
  auto &editor = room.current ()->document.editor;
  auto *window = GTK_WIDGET (room.window ());
  auto control = [&] (const char *name) { return find (window, name); };
  auto button = [&] (const char *name)
    {
      auto *w = control (name);
      check (w && gtk_widget_get_sensitive (w));
      g_signal_emit_by_name (w, "clicked");
      while (g_main_context_iteration (nullptr, false))
        {
        }
    };
  room.panels ()->show (panel_page::masks);
  wait ([&] { return control ("mask-channel-R"); });
  button ("mask-channel-R");
  wait ([&] { return control ("mask-pick-input") && !room.busy (); });
  check (!control ("mask-pick-output") && control ("mask-boost"));
  const auto after_add = editor.current ();
  button ("mask-output-toggle");
  wait ([&] { return control ("mask-pick-output"); });
  const auto both = editor.current ();
  check (both != after_add);
  room.history (false);
  wait (
      [&]
        {
          return editor.current () == after_add
                 && !control ("mask-pick-output");
        });
  room.history (true);
  wait (
      [&]
        { return editor.current () == both && control ("mask-pick-output"); });
  auto *boost = bauhaus::entry (control ("mask-boost"));
  check (gtk_spin_button_get_value (boost) == 0);
  const auto count = editor.revisions ().size ();
  gtk_spin_button_set_value (boost, 4);
  wait (
      [&]
        {
          return !editor.dragging ()
                 && editor.revisions ().size () == count + 1;
        });
  wait ([&] { return !room.busy () && !room.current ()->document.dirty (); });
  const auto root = document_session::open (store, id).editor.current ();
  const auto &masks = root->masks;
  const auto &group
      = std::get<mask_group> (masks.at (*root->stack.front ().coverage).value);
  const auto &value
      = std::get<parametric> (masks.at (group.members.back ().child).value);
  check (value.boost == 4 && value.view == range_view::both);
  room.history (false);
  wait (
      [&]
        {
          return editor.current () == both
                 && gtk_spin_button_get_value (
                        bauhaus::entry (control ("mask-boost")))
                        == 0;
        });
  button ("mask-channel-hz");
  wait ([&] { return !control ("mask-boost"); });
  check (control ("mask-pick-input") && !control ("mask-pick-output"));
}
