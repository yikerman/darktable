/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "catalog/catalog_schema/sql.h"
#include "ops/exposure/settings.h"
#include "tests/unit/DESK/steps.h"
#include "tests/unit/INPUT/fixtures.h"
#include "tests/unit/support/gtk_x11.h"
#include "tests/unit/support/profile.h"
#include "ui/libs/image.hpp"
#include "ui/views/preview.hpp"

#include <format>

using namespace dt;
using namespace dt::cases;

namespace
{
GtkWidget *
_row (desk &d, int number)
{
  auto *list = d.panels ().widget ("duplicate");
  if (!list)
    return nullptr;
  auto *row
      = find (list, [] (GtkWidget *widget) { return GTK_IS_GRID (widget); });
  while (row && number-- > 0)
    row = gtk_widget_get_next_sibling (row);
  return row;
}

GtkWidget *
_control (desk &d, int number, const char *tooltip)
{
  auto *widget = find (
      _row (d, number),
      [=] (GtkWidget *w)
        {
          return GTK_IS_BUTTON (w)
                 && !g_strcmp0 (gtk_widget_get_tooltip_text (w), tooltip);
        });
  check (widget);
  return widget;
}

GtkWidget *
_tile (desk &d, int number)
{
  return gtk_grid_get_child_at (GTK_GRID (_row (d, number)), 0, 0);
}

GdkPaintable *
_paintable (GtkWidget *root)
{
  auto *picture
      = find (root, [] (GtkWidget *w)
                { return GTK_IS_PICTURE (w) && gtk_widget_get_mapped (w); });
  return picture ? gtk_picture_get_paintable (GTK_PICTURE (picture)) : nullptr;
}

void
_pointer (desk &d, int number, const std::string &action)
{
  auto *tile = _tile (d, number);
  int interval;
  g_object_get (gtk_widget_get_settings (tile), "gtk-double-click-time",
                &interval, nullptr);
  run_for ((interval + 20) / 1000.);
  gtk_test_widget_wait_for_draw (tile);
  graphene_rect_t bounds;
  check (gtk_widget_compute_bounds (tile, GTK_WIDGET (d.window ()), &bounds));
  const auto scale = gtk_widget_get_scale_factor (tile);
  send (std::format ("mousemove --window %1 {} {} {}",
                     int ((bounds.origin.x + bounds.size.width / 2) * scale),
                     int ((bounds.origin.y + bounds.size.height / 2) * scale),
                     action));
}

void
_shown (desk &d, version_id id, int number,
        std::source_location site = std::source_location::current ())
{
  wait (
      [&]
        {
          const auto current = d.editor ()->current ();
          return !d.busy () && current && current->document.version ().id == id
                 && _row (d, number)
                 && gtk_widget_has_css_class (_tile (d, number), "selected")
                 && _paintable (_tile (d, number));
        },
      12, site);
}

void
_drag (bound_image &image, float ev)
{
  auto &editor = image.document.editor;
  const auto id = editor.current ()->stack.back ().id;
  const auto token
      = image.actions.begin (editor.id (), id, exposure_field::ev).value ();
  check (image.actions.send (editor.id (),
                             set_exposure{ id, exposure_field::ev, ev, token })
         == action_result::changed);
  check (editor.dragging () && editor.accepted () != editor.current ());
}

float
_ev (desk &d, version_id id)
{
  const auto edit = document_session::open (d.store (), id).editor.current ();
  return edit->stack.back ().params.as<exposure_settings> ().ev;
}

constexpr auto copy
    = "create a duplicate of this image with same history stack";
constexpr auto remove_version_button = "delete this duplicate";

void
_exercise (GtkApplication *app, const profile &paths)
{
  desktop d (app, paths.database);
  const auto path = paths.home / "a.tif", other = paths.home / "b.tif";
  write_chart (path);
  std::filesystem::copy_file (path, other);
  const auto first = import_source (d.store (), d.events (), path);
  const auto separate = import_source (d.store (), d.events (), other);
  check (first != separate);
  d.filter ({ .group_sources = true });
  check (d.open (first));
  check (d.panels ().reveal ("duplicate"));
  send ("windowfocus --sync windowsize %1 1240 920 mousemove 0 0");
  auto *body = GTK_REVEALER (
      gtk_widget_get_parent (d.panels ().widget ("duplicate")));
  wait ([&] { return gtk_revealer_get_child_revealed (body); });
  _shown (d, first, 0);
  check (
      !_row (d, 1)
      && !gtk_widget_get_sensitive (_control (d, 0, remove_version_button)));

  auto *caption = gtk_grid_get_child_at (GTK_GRID (_row (d, 0)), 1, 1);
  gtk_widget_grab_focus (caption);
  gtk_editable_set_text (GTK_EDITABLE (caption), "warm");
  gtk_widget_grab_focus (_control (d, 0, copy));
  const auto name
      = [&] { return effective_metadata (d.store (), first)["version_name"]; };
  wait ([&] { return name () == "warm"; });
  check (d.history ().undo () && name ().empty ());
  wait ([&] { return !*gtk_editable_get_text (GTK_EDITABLE (caption)); });
  check (d.history ().redo () && name () == "warm");
  check (d.run ("add_exposure"));
  wait ([&] { return !d.busy (); });
  auto image = d.editor ()->current ();
  _drag (*image, 1);
  const auto edited = image->document.editor.current ();
  g_signal_emit_by_name (_control (d, 0, copy), "clicked");
  const auto ids = [&] { return location_versions (d.store (), path); };
  wait ([&] { return ids ().size () == 2; });
  const auto second = ids ().back ();
  _shown (d, second, 1);
  check (!image->document.editor.dragging ()
         && image->document.editor.accepted () == edited);
  check (_ev (d, first) == 1 && _ev (d, second) == 1);
  check (find_version (d.store (), first)->head
         == find_version (d.store (), second)->head);
  check (d.browse ().anchor () == first && d.browse ().edit_target () == second
         && !d.browse ().position (second));

  check (d.run ("flip/right"));
  wait ([&] { return !d.busy (); });
  auto *overlay = GTK_WIDGET (d.editor ()->canvas_overlay ());
  _pointer (d, 0, "mousedown 1");
  wait ([&] { return _paintable (overlay); });
  check (d.editor ()->current ()->document.version ().id == second);
  check (gdk_paintable_get_intrinsic_width (_paintable (overlay))
             == chart_region.height
         && gdk_paintable_get_intrinsic_height (_paintable (overlay))
                == chart_region.width);
  send ("mouseup 1");
  wait ([&] { return !_paintable (overlay); });
  check (d.run ("undo"));
  wait ([&] { return !d.busy (); });
  const auto old = gtk::hold (_paintable (_tile (d, 1)));
  d.set_monitor (bind_target ({ DT_COLORSPACE_LIN_REC2020, "",
                                DT_INTENT_RELATIVE_COLORIMETRIC, 0,
                                DT_HDR_REFERENCE_WHITE_NITS }));
  wait (
      [&]
        {
          auto *t = _paintable (_tile (d, 1));
          return t && t != old.get ();
        });
  g_autoptr (GdkColorState) color = gdk_color_state_get_rec2100_linear ();
  check (gdk_color_state_equal (
      gdk_texture_get_color_state (GDK_TEXTURE (_paintable (_tile (d, 1)))),
      color));

  image = d.editor ()->current ();
  _drag (*image, 2);
  _pointer (d, 0, "click --repeat 2 --delay 60 1");
  _shown (d, first, 0);
  check (_ev (d, first) == 1 && _ev (d, second) == 2);
  check (!image->document.editor.dragging ()
         && image->document.editor.revisions ().size () == 2);
  check (!_paintable (overlay));
  g_signal_emit_by_name (_control (d, 1, copy), "clicked");
  wait ([&] { return ids ().size () == 3; });
  const auto third = ids ().back ();
  _shown (d, third, 2);
  check (_ev (d, third) == 2);
  check (d.run ("duplicate/original"));
  wait ([&] { return ids ().size () == 4; });
  const auto clean = ids ().back ();
  _shown (d, clean, 3);
  check (d.editor ()->current ()->document.editor.current ()->stack.empty ());
  check (d.history ().undo ());
  _shown (d, first, 0);
  check (ids ().size () == 3 && d.history ().redo ());
  wait ([&] { return _row (d, 3); });

  g_signal_emit_by_name (_control (d, 1, remove_version_button), "clicked");
  wait ([] { return window ("delete duplicate?"); });
  click (GTK_WIDGET (window ("delete duplicate?")), "no");
  check (ids ().size () == 4);
  g_signal_emit_by_name (_control (d, 0, remove_version_button), "clicked");
  wait ([] { return window ("delete duplicate?"); });
  click (GTK_WIDGET (window ("delete duplicate?")), "no");
  _shown (d, second, 1);
  check (ids ().size () == 4 && _ev (d, first) == 1);
  check (d.open (first));
  _shown (d, first, 0);
  g_signal_emit_by_name (_control (d, 0, remove_version_button), "clicked");
  wait ([] { return window ("delete duplicate?"); });
  click (GTK_WIDGET (window ("delete duplicate?")), "yes");
  _shown (d, second, 0);
  check (!find_version (d.store (), first) && _ev (d, second) == 2);
  check (d.history ().undo ());
  _shown (d, second, 1);
  check (_ev (d, first) == 1);
  d.settings ().set (ask_delete, false);
  g_signal_emit_by_name (_control (d, 2, remove_version_button), "clicked");
  wait ([&] { return !_row (d, 3); });
  check (!find_version (d.store (), third));
  check (std::filesystem::exists (path) && std::filesystem::exists (other)
         && location_versions (d.store (), other) == std::vector{ separate });

  // a rating filter can also hide the target without changing the collection
  change_facts (d.store (), d.events (), std::array{ first }, { .rating = 5 });
  d.filter ({ .minimum_rating = 5 });
  _shown (d, second, 1);
  check (d.browse ().anchor () == first && !d.browse ().position (second));
  const auto query = d.browse ().filter ();
  check (d.show ("lighttable"));
  wait ([&] { return !d.editor (); });
  check (d.browse ().filter () == query
         && d.browse ().edit_target () == first);
  check (d.open (first));
  _shown (d, first, 0);
  _pointer (d, 1, "click --repeat 2 --delay 60 1");
  _shown (d, second, 1);
  check (d.browse ().filter () == query && d.browse ().size () == 1);

  // a failed save must not clone an older revision or change the edit target
  sqlite3 *db = nullptr;
  check (sqlite3_open (paths.database.c_str (), &db) == SQLITE_OK);
  check (sqlite3_exec (db,
                       "CREATE TRIGGER failed BEFORE INSERT ON revisions "
                       "BEGIN SELECT RAISE(ABORT,'full'); END",
                       nullptr, nullptr, nullptr)
         == SQLITE_OK);
  image = d.editor ()->current ();
  _drag (*image, 3);
  check (d.run ("duplicate/duplicate"));
  wait ([&] { return !d.editor ()->save_error ().empty (); });
  check (ids ().size () == 3 && d.editor ()->current () == image
         && image->document.unsaved ());
  check (d.open (first));
  wait (
      [&]
        {
          return !d.editor ()->requested ()
                 && d.browse ().edit_target () == second;
        });
  check (d.editor ()->current () == image && image->document.unsaved ());
  check (sqlite3_exec (db, "DROP TRIGGER failed", nullptr, nullptr, nullptr)
         == SQLITE_OK);
  sqlite3_close (db);
  check (d.run ("duplicate/duplicate"));
  wait ([&] { return ids ().size () == 4; });
  const auto final = ids ().back ();
  _shown (d, final, 3);
  check (_ev (d, second) == 3 && _ev (d, final) == 3);
  g_signal_emit_by_name (_control (d, 3, remove_version_button), "clicked");
  _shown (d, clean, 2);

  // a concurrent writer and the recovered edit must both survive deletion
  _pointer (d, 1, "click --repeat 2 --delay 60 1");
  _shown (d, second, 1);
  image = d.editor ()->current ();
  _drag (*image, 4);
  const auto other_edit = read_document (d.store (), first);
  check (save_revision (d.store (), d.events (), image->document.version (),
                        other_edit.root, other_edit.resources)
             .has_value ());
  g_signal_emit_by_name (_control (d, 1, remove_version_button), "clicked");
  wait ([&]
          { return posted (d, "the duplicate changed and was not deleted"); });
  check (ids ().size () == 4 && _ev (d, second) == 1);
  const auto recovered = ids ().back ();
  _shown (d, recovered, 3);
  check (_ev (d, recovered) == 4);
  auto &browse = d.browse ();
  check (
      d.actions ().match ({ GDK_KEY_d, GDK_CONTROL_MASK }, "lighttable")->name
      == "image/duplicate");
  d.filter ({});
  check (browse.hover (browse_cell{ browse.generation (), separate }));
  check (d.shortcut (GDK_KEY_d, GDK_CONTROL_MASK));
  check (location_versions (d.store (), other).size () == 2);
  check (browse.edit_target () == recovered && d.history ().undo ());
  d.settings ().set (prefer_hover, false);
  check (browse.hover (browse_cell{ browse.generation (), separate }));
  check (d.shortcut (GDK_KEY_d, GDK_CONTROL_MASK));
  wait ([&] { return ids ().size () == 5; });
  check (_ev (d, ids ().back ()) == 4 && browse.edit_target () == recovered);
  check (d.shortcut (GDK_KEY_d,
                     GdkModifierType (GDK_CONTROL_MASK | GDK_SHIFT_MASK)));
  check (ids ().size () == 6
         && !find_version (d.store (), ids ().back ())->head);
  check (browse.edit_target () == recovered && d.history ().undo ()
         && d.history ().undo () && ids ().size () == 4);
  d.close ();
  wait ([&] { return !d.window (); });
}
}

int
main ()
{
  profile paths;
  g_log_set_writer_func (popup_log, nullptr, nullptr);
  g_set_application_name ("darktable");
  g_autoptr (GtkApplication) app = gtk_application_new (
      "org.darktable.test.versions", G_APPLICATION_NON_UNIQUE);
  check (g_application_register (G_APPLICATION (app), nullptr, nullptr));
  _exercise (app, paths);
}
