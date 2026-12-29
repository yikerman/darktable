/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "catalog/retention.h"
#include "library.h"
#include "session/jobs/export_batch.h"
#include "tests/unit/DESK/steps.h"
#include "ui/libs/collect.hpp"

#include <format>

using namespace dt;
using namespace dt::cases;
using namespace dt::cases::library;

namespace
{
void
_settle (desk &d)
{
  wait ([&] { return !d.busy () && !collections::session (d)->loading; }, 10);
}

std::string
_at (desk &d, GtkWidget *widget, double fraction = .5)
{
  auto *host = GTK_WIDGET (d.window ());
  gtk_test_widget_wait_for_draw (widget);
  graphene_rect_t bounds;
  check (gtk_widget_compute_bounds (widget, host, &bounds));
  const auto scale = gtk_widget_get_scale_factor (widget);
  const auto x = bounds.origin.x + fraction * bounds.size.width;
  const auto y = bounds.origin.y + .5 * bounds.size.height;
  auto *hit = gtk_widget_pick (host, x, y, GTK_PICK_DEFAULT);
  check (hit && (hit == widget || gtk_widget_is_ancestor (hit, widget)));
  return std::format ("mousemove --window %1 {} {} ", int (x * scale),
                      int (y * scale));
}

void
_filter (desk &d, const album &photos)
{
  auto *stars
      = find (d.panels ().widget ("filter"),
              [] (GtkWidget *w)
                {
                  if (!GTK_IS_DRAWING_AREA (w))
                    return false;
                  g_autofree auto *mismatch
                      = gtk_test_accessible_check_property (
                          GTK_ACCESSIBLE (w), GTK_ACCESSIBLE_PROPERTY_LABEL,
                          "range rating", -1);
                  return !mismatch;
                });
  check (stars);
  send (_at (d, stars, 5.5 / 7) + "mousedown 1 " + _at (d, stars, 6.5 / 7)
        + "mouseup 1");
  wait ([&] { return d.browse ().size () == 2; });
  _settle (d);
  check (d.run ("select/all") && d.targets ().versions == photos.copies ());
}

void
_style (desk &d, const album &photos)
{
  check (d.panels ().reveal ("styles"));
  auto *panel = d.panels ().widget ("styles");
  wait ([&] { return button (panel, "apply"); });
  auto *list = GTK_LIST_BOX (
      find (panel, [] (GtkWidget *w) { return GTK_IS_LIST_BOX (w); }));
  auto choose = [&]
    {
      auto *row = gtk_list_box_get_row_at_index (list, 0);
      check (row && !gtk_list_box_get_row_at_index (list, 1));
      gtk_list_box_select_row (list, row);
    };
  choose ();
  click (panel, "apply");
  _settle (d);
  photos.expect (d.store (), 4, 5, 1);
  check (d.run ("catalog/undo"));
  photos.expect (d.store (), 4, 5);
  check (d.run ("catalog/redo"));
  photos.expect (d.store (), 4, 5, 1);
  _settle (d);
  choose ();
  click (panel, "remove");
  wait ([] { return window ("delete style?"); });
  click (GTK_WIDGET (window ("delete style?")), "yes");
  _settle (d);
  check (style_names (d.store ()).empty ());
}

void
_edit (desk &d, const album &photos)
{
  check (d.open (photos.a.copy));
  _settle (d);
  const auto first = d.editor ()->current ();
  check (first && first->document.version ().id == photos.a.copy);
  auto &editor = first->document.editor;
  const auto before = editor.accepted ();
  const auto id = before->stack.front ().id;
  const auto count = editor.revisions ().size ();
  check (d.editor ()->panels ()->focus (id));
  _settle (d);
  auto *slider = d.editor ()->exposure_slider (id);
  gtk_spin_button_set_value (bauhaus::entry (slider), 2);
  const auto accepted = editor.accepted ();
  check (editor.revisions ().size () == count + 1 && accepted != before);
  check (d.run ("undo") && editor.accepted () == before);
  check (d.run ("redo") && editor.accepted () == accepted);
  _settle (d);
  auto *track = bauhaus::track (d.editor ()->exposure_slider (id));
  wait ([&] { return gtk_widget_get_mapped (track); });
  send (_at (d, track) + "mousedown 1 mousemove_relative -- -35 0");
  wait ([&] { return editor.dragging () && editor.current () != accepted; });
  check (d.open (photos.b.copy));
  check (!editor.dragging () && editor.current () == accepted
         && editor.revisions ().size () == count + 1);
  _settle (d);
  send ("mouseup 1 " + _at (d, d.editor ()->canvas ()));
  _settle (d);
  const auto second = d.editor ()->current ();
  check (second && second->document.version ().id == photos.b.copy
         && second->document.editor.untouched ());
  check (d.show ("lighttable"));
  wait ([&] { return !d.editor (); });
  _settle (d);
  photos.expect (d.store (), 4, 5, 2);
}

void
_export (desk &d, const album &photos, const fs::path &folder)
{
  auto settings = default_export (export_format::pfm);
  settings.pattern = (folder / "$(IMAGE.ID)").string ();
  d.settings ().set_text ("plugins/lighttable/export", "current",
                          encode_export (settings));
  auto &b = d.browse ();
  check (b.select ({ b.generation (), photos.a.copy }));
  check (
      b.select ({ b.generation (), photos.b.copy }, selection_mode::toggle));
  check (d.targets ().versions == photos.copies () && d.run ("export"));
  check (b.select ({ b.generation (), photos.a.copy }));
  _settle (d);
}

album
_workflow (GtkApplication *app, const profile &paths, const originals &files)
{
  desktop d (app, paths.database);
  _settle (d);
  const auto scale = gtk_widget_get_scale_factor (GTK_WIDGET (d.window ()));
  send (std::format ("windowfocus --sync windowsize %1 {} {} mousemove 10 10",
                     1260 * scale, 935 * scale));
  d.settings ().set_text ("ui_last", "import_last_directory",
                          files.a.parent_path ().string ());
  check (d.run ("import"));
  wait ([] { return window ("add to library"); });
  auto *dialog = GTK_WIDGET (window ("add to library"));
  wait (
      [&]
        {
          return find (dialog,
                       [] (GtkWidget *w)
                         {
                           return GTK_IS_LABEL (w)
                                  && !g_strcmp0 (
                                      gtk_label_get_text (GTK_LABEL (w)),
                                      "2 images out of 2 selected");
                         });
        });
  click (dialog, "add to library");
  auto &b = d.browse ();
  wait ([&] { return b.size () == 2; });
  _settle (d);
  check (d.run ("select/all") && d.run ("image/duplicate"));
  wait ([&] { return b.size () == 4; });
  _settle (d);
  album photos (d.store (), files);
  check (d.run ("catalog/undo"));
  check (!find_version (d.store (), photos.a.copy)
         && !find_version (d.store (), photos.b.copy));
  check (d.run ("catalog/redo"));
  _settle (d);
  check (b.select ({ b.generation (), photos.a.copy }));
  check (
      b.select ({ b.generation (), photos.b.copy }, selection_mode::toggle));
  check (d.targets ().versions == photos.copies () && d.run ("rate/4"));
  photos.expect (d.store (), 4, 4);
  check (d.run ("catalog/undo"));
  photos.expect (d.store (), 1, 1);
  check (d.run ("catalog/redo"));
  check (b.select ({ b.generation (), photos.b.copy }) && d.run ("rate/5"));
  _settle (d);
  photos.expect (d.store (), 4, 5);
  _filter (d, photos);
  _style (d, photos);
  _edit (d, photos);

  const auto selected = paths.output / "selected";
  _export (d, photos, selected);
  photos.delivered (d.store (), selected);
  const auto last = read_activity (d.store (), photos.a.copy).exported;
  fs::rename (files.a, files.away);
  photos.offline (d.store (), files);
  const auto partial = paths.output / "partial";
  _export (d, photos, partial);
  check (posted (d, "1 / 2 delivered"));
  photos.delivered (d.store (), partial, false);
  check (read_activity (d.store (), photos.a.copy).exported == last);
  d.close ();
  wait ([&] { return !d.window (); });
  return photos;
}
}

int
main ()
{
  profile paths;
  const originals files (paths);
  g_set_application_name ("darktable");
  g_autoptr (GtkApplication) app = gtk_application_new (
      "org.darktable.test.workflow", G_APPLICATION_NON_UNIQUE);
  check (g_application_register (G_APPLICATION (app), nullptr, nullptr));
  const auto photos = _workflow (app, paths, files);
  collect_unreachable (paths.database, {});
  desktop d (app, paths.database);
  _settle (d);
  photos.offline (d.store (), files);
  const auto scale = gtk_widget_get_scale_factor (GTK_WIDGET (d.window ()));
  send (std::format ("mousemove {} {}", 1279 * scale, 959 * scale));
  check (d.open (photos.a.copy));
  wait ([&] { return posted (d, "file `a.tif' is not available"); });
  check (!d.editor ()->current ());
  fs::rename (files.away, files.a);
  wait ([&] { return d.editor ()->current () && !d.busy (); }, 10);
  check (d.editor ()->current ()->document.version ().id == photos.a.copy);
  check (d.show ("lighttable"));
  wait ([&] { return !d.editor (); });
  _settle (d);
  const auto folder = paths.output / "restored";
  _export (d, photos, folder);
  photos.delivered (d.store (), folder);

  check (d.run ("rate/5"));
  auto closed = false;
  const auto listener = d.events ().subscribe (
      [&] (const edit_event &event)
        {
          check (std::get<catalog_change> (event).versions
                 == std::vector{ photos.a.copy });
          check (d.events ().publishing () && d.window ());
          d.close ();
          closed = !d.window ();
        });
  check (d.run ("catalog/undo") && closed);
  photos.expect (d.store (), 4, 5, 2);
}
