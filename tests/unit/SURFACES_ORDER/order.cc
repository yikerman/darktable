/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "session/prepare_import.h"
#include "tests/unit/DESK/steps.h"
#include "tests/unit/INPUT/fixtures.h"
#include "tests/unit/RECIPES/menu.h"
#include "tests/unit/support/gtk_x11.h"
#include "tests/unit/support/profile.h"

using namespace dt;
using namespace dt::cases;

static void
_choose (GtkWidget *row, const char *command)
{
  auto *button = gtk_widget_get_last_child (row);
  g_signal_emit_by_name (button, "clicked");
  auto *popup
      = find (button, [] (GtkWidget *w) { return GTK_IS_POPOVER_MENU (w); });
  check (popup && activate_preset (GTK_POPOVER (popup), command));
}

static bool
_label (GtkWidget *row, const char *text)
{
  return find (row,
               [text] (GtkWidget *w)
                 {
                   return GTK_IS_LABEL (w)
                          && !g_strcmp0 (gtk_label_get_text (GTK_LABEL (w)),
                                         text);
                 });
}

static void
_sidebars (desktop &d)
{
  auto &panels = d.panels ();
  auto *window = GTK_WIDGET (d.window ());
  const auto left = [window] (const char *name)
    {
      auto *heading = button (window, name);
      graphene_rect_t bounds;
      return heading && gtk_widget_compute_bounds (heading, window, &bounds)
             && bounds.size.width > 0
             && bounds.origin.x < gtk_widget_get_width (window) / 2;
    };
  gtk_test_widget_wait_for_draw (window);
  check (left ("tagging"));
  check (!button (window, "styles"));
  check (panels.reveal ("styles"));
  wait ([&] { return left ("styles"); });
  panels.expand ("styles", false);
  panels.show ("tagging", false);
  check (d.show ("lighttable"));
  wait ([&]
          { return button (window, "styles") && button (window, "tagging"); });
  check (!left ("tagging") && !left ("styles"));
  check (d.open (d.browse ().page (0, 1).rows.front ().id));
  wait (
      [&]
        { return !d.busy () && d.editor ()->current () && left ("styles"); });
  check (!button (window, "tagging"));
  panels.reset ();
  wait ([&] { return left ("tagging") && !button (window, "styles"); });
}

static void
_check_visit (desktop &d, const profile &paths, version_id first,
              GtkWidget *row)
{
  auto menu = gtk::hold (gtk_widget_get_last_child (row));
  auto reset = gtk::hold (gtk_widget_get_prev_sibling (menu.get ()));
  check (GTK_IS_BUTTON (reset.get ()) && GTK_IS_BUTTON (menu.get ()));

  const auto popup = [] (GtkWidget *w) { return GTK_IS_POPOVER_MENU (w); };
  wait ([&] { return !find (menu.get (), popup); });
  check (d.show ("lighttable"));
  wait ([&] { return !d.busy () && !d.editor (); });
  check (!gtk_widget_get_root (reset.get ())
         && !gtk_widget_get_root (menu.get ()));
  const auto file = paths.output / "order-second.tif";
  write_chart (file, 1, false);
  const auto second = import_photos (d.store (), d.events (),
                                     std::array{ prepare_import (file) })
                          .front ();
  check (second != first);
  wait ([&] { return !d.busy () && d.browse ().size () == 2; });
  check (d.open (second));
  wait ([&] { return !d.busy () && d.editor () && d.editor ()->current (); });

  auto &room = *d.editor ();
  const auto bound = room.current ();
  check (bound->document.version ().id == second);
  auto &editor = bound->document.editor;
  check (room.add_operation ("velvia") && room.add_operation ("exposure"));
  auto *live = d.panels ().widget ("ioporder");
  check (live && gtk_widget_get_mapped (live));
  auto *live_reset
      = gtk_widget_get_prev_sibling (gtk_widget_get_last_child (live));
  check (live_reset != reset.get ());
  wait ([&] { return _label (live, "default"); });
  const auto normal = editor.current ();
  _choose (live, "color first");
  wait ([&] { return _label (live, "color first"); });
  const auto custom = editor.current ();
  check (*custom != *normal);
  const auto count = editor.revisions ().size ();
  g_signal_emit_by_name (reset.get (), "clicked");
  if (*editor.current () != *custom || editor.revisions ().size () != count)
    g_error ("previous panel reset the next photo (history %zu to %zu)", count,
             editor.revisions ().size ());

  check (!find (menu.get (), popup));
  g_signal_emit_by_name (menu.get (), "clicked");
  check (!find (menu.get (), popup));
  check (_label (live, "color first"));

  g_signal_emit_by_name (live_reset, "clicked");
  check (*editor.current () == *normal
         && editor.revisions ().size () == count + 1);
  wait ([&] { return _label (live, "default"); });
  check (d.run ("undo") && *editor.current () == *custom);
  wait ([&] { return _label (live, "color first"); });
  check (d.run ("redo") && *editor.current () == *normal);
  wait ([&] { return _label (live, "default"); });

  check (d.show ("lighttable"));
  wait ([&] { return !d.busy () && !d.editor (); });
  g_signal_emit_by_name (reset.get (), "clicked");
  g_signal_emit_by_name (menu.get (), "clicked");
  check (!find (menu.get (), popup));
  check (d.open (first));
  wait (
      [&]
        {
          const auto *room = d.editor ();
          return !d.busy () && room && room->current ()
                 && room->current ()->document.version ().id == first;
        });
  auto *reopened = d.panels ().widget ("ioporder");
  check (reopened && gtk_widget_get_mapped (reopened)
         && _label (reopened, "default"));
}

int
main ()
{
  profile paths;
  g_set_prgname ("darktable");
  g_set_application_name ("darktable");
  g_autoptr (GtkApplication) app = gtk_application_new (
      "org.darktable.test.moduleorder", G_APPLICATION_NON_UNIQUE);
  check (g_application_register (G_APPLICATION (app), nullptr, nullptr));
  g_log_set_writer_func (popup_log, nullptr, nullptr);
  desktop d (app, paths.database);
  const auto file = paths.output / "order.tif";
  write_chart (file);
  const auto photo = import_photos (d.store (), d.events (),
                                    std::array{ prepare_import (file) })
                         .front ();
  wait ([&] { return !d.busy () && d.browse ().size () == 1; });
  check (d.open (photo));
  wait ([&] { return !d.busy () && d.editor ()->current (); });
  _sidebars (d);
  auto &room = *d.editor ();
  auto *row = d.panels ().widget ("ioporder");
  check (row && gtk_widget_get_mapped (row) && _label (row, "module order"));
  const auto bound = room.current ();
  auto &editor = bound->document.editor;
  check (room.add_operation ("velvia") && room.add_operation ("exposure"));
  const auto normal = editor.current ();
  check (normal->stack.size () == 2
         && normal->stack[0].params.name == "exposure");
  const auto exposure = normal->stack[0].id, velvia = normal->stack[1].id;
  check (bound->actions.send (editor.id (), reorder{ velvia, exposure })
         == action_result::changed);
  const auto custom = editor.current ();
  wait ([&] { return _label (row, "custom"); });
  _choose (row, "store new preset...");
  wait ([&] { return window ("edit preset"); });
  auto *dialog = GTK_WIDGET (window ("edit preset"));
  auto *entry = find (dialog, [] (GtkWidget *w) { return GTK_IS_ENTRY (w); });
  check (entry);
  gtk_editable_set_text (GTK_EDITABLE (entry), "color first");
  click (dialog, "save");
  wait ([&] { return _label (row, "color first"); });
  _choose (row, "reset");
  check (*editor.current () == *normal);
  const auto count = editor.revisions ().size ();
  _choose (row, "color first");
  check (*editor.current () == *custom
         && editor.revisions ().size () == count + 1);
  check (d.run ("undo") && *editor.current () == *normal);
  wait ([&] { return _label (row, "default"); });
  check (d.run ("redo") && *editor.current () == *custom);
  wait ([&] { return _label (row, "color first"); });
  _choose (row, "reset");
  constexpr mask_id shape{ 19 };
  check (
      bound->actions.send (
          editor.id (),
          set_masks{
              exposure,
              shape,
              { { shape, { exposure, ellipse{ { .4f, .5f }, .1f, .2f } } } } })
      == action_result::changed);
  check (bound->actions.send (editor.id (), set_masks{ velvia, shape })
         == action_result::changed);
  const auto before = editor.current ();
  _choose (row, "color first");
  check (editor.current () == before);
  wait ([&] { return posted (d, "a mask comes after its reader"); });
  _check_visit (d, paths, photo, row);
  d.close ();
  wait ([&] { return !d.window (); });
}
