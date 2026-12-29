/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ops/highlights/settings.h"
#include "tests/unit/DESK/steps.h"
#include "tests/unit/INPUT/fixtures.h"
#include "tests/unit/OP_spektrafilm/fixture.h"
#include "tests/unit/RAW_LAYOUT/fixtures.h"
#include "tests/unit/support/edits.h"
#include "tests/unit/support/gtk_x11.h"
#include "tests/unit/support/profile.h"
#include "ui/gui/presets.hpp"
#include "ui/gui/shortcuts.hpp"
#include "ui/libs/file_jobs.hpp"
#include "ui/panels/operation_gui.hpp"

using namespace dt;
using namespace dt::cases;
using film = ops::spektrafilm_settings;

static const instance &
_film (const valid_edit &root)
{
  return step<film> (*root);
}

static void
_open (desktop &d, version_id id)
{
  check (d.open (id));
  wait (
      [&]
        {
          return d.editor () && d.editor ()->current () && !d.busy ()
                 && d.editor ()->current ()->document.version ().id == id;
        });
}

static void
_activation (desktop &d, asset_id pack)
{
  auto &room = *d.editor ();
  auto &panels = *room.panels ();
  auto &editor = room.current ()->document.editor;
  const auto initial = editor.current ();
  check (panels.toggle (film::name, {}));
  const auto dormant = panels.focused ().value ();
  wait (
      [&]
        {
          auto *stock = panels.field (dormant, "film");
          return stock && gtk_widget_get_mapped (stock);
        });
  check (editor.untouched () && !editor.control (dormant)->enabled);
  shortcuts::store (d, { { { inputs::kind::key, GDK_KEY_F8 },
                           { "", film::name, shortcut_effect::toggle } } });
  check (gtk_widget_grab_focus (room.canvas ()));
  send ("windowfocus --sync key F8");
  wait ([&] { return !d.busy () && editor.current () != initial; });
  const auto enabled = editor.current ();
  const auto id = _film (enabled).id;
  check (_film (enabled).enabled
         && _film (enabled).params.as<film> ().pack == pack);
  check (panels.focus (id));
  wait ([&] { return gtk_widget_get_mapped (panels.field (id, "film")); });
  check (editor.revisions ().size () == 2 && editor.selected () == 1);
  check (d.run ("undo"));
  run_for (.1);
  check (editor.current () == initial && editor.selected () == 0);
  check (d.run ("redo") && editor.current () == enabled);
  check (d.run ("undo") && editor.current () == initial);
  panels.show (panel_page::quick);
  const auto field = [&] (const char *key)
    {
      return find (room.page (panel_page::modules),
                   [key] (GtkWidget *w)
                     {
                       const auto *address = gtk::attached<field_address> (w);
                       return GTK_IS_DROP_DOWN (w) && address
                              && address->key == key
                              && gtk_widget_get_mapped (w);
                     });
    };
  wait ([&] { return field ("film") && field ("paper"); });
  auto stock = gtk::hold (field ("film"));
  const auto source = gtk::attached<field_address> (stock.get ())->id;
  gtk_test_widget_wait_for_draw (stock.get ());
  bauhaus::open_chooser (stock.get ());
  const auto popup = [&]
    {
      return find (
          stock.get (), [] (GtkWidget *w)
            { return GTK_IS_POPOVER (w) && gtk_widget_get_mapped (w); });
    };
  wait (popup);
  send ("key End");
  wait ([&] { return editor.current () != initial; });
  const auto slide = editor.current ();
  const auto chosen = _film (slide).params.as<film> ();
  check (_film (slide).id == source && chosen.scan_film
         && chosen.film == "slide" && chosen.pack == pack);
  check (field ("film") == stock.get () && popup ());
  send ("key Return");
  wait ([&] { return !popup (); });
  check (editor.revisions ().size () == 2
         && !gtk_widget_is_sensitive (field ("paper")));
  check (panels.reset (source));
  check (_film (editor.current ()).params
         == operation_values (film{ .pack = pack }));
  check (d.run ("undo") && editor.current () == slide);
  check (d.run ("redo")
         && _film (editor.current ()).params.as<film> ().film.empty ());
  check (d.run ("undo") && editor.current () == slide);
}

int
main ()
{
  profile paths;
  g_set_prgname ("darktable");
  g_set_application_name ("darktable");
  g_autoptr (GtkApplication) app = gtk_application_new (
      "org.darktable.test.film", G_APPLICATION_NON_UNIQUE);
  check (g_application_register (G_APPLICATION (app), nullptr, nullptr));
  g_log_set_writer_func (popup_log, nullptr, nullptr);
  g_object_set (gtk_settings_get_default (), "gtk-enable-animations", false,
                nullptr);
  desktop d (app, paths.database, paths.config / "film.ini",
             [] (settings_store &settings)
               {
                 settings.set (workflow_choice,
                               int (pixel_workflow::spektrafilm));
               });
  const auto dir = paths.home / "data" / "darktable" / "spektrafilm";
  const auto old = paths.output / "unbound.dng",
             raw = paths.output / "raw.dng", rgb = paths.output / "rgb.tif";
  write_bayer (old);
  write_sensor (raw, { input_kind::bayer }, [] (int x, int y)
                  { return x > 30 && y > 30 ? 1.f : .015625f; });
  write_chart (rgb);
  import_files (d, { old });
  wait ([&] { return !d.busy () && d.browse ().size () == 1; });
  const auto unbound = d.browse ().page (0, 1).rows.front ().id;
  const auto before = read_document (d.store (), unbound);
  check (!_film (before.root).params.as<film> ().pack);
  write_film (dir);
  const auto pack = ops::film::pin (dir);
  import_files (d, { rgb, raw });
  wait ([&] { return !d.busy () && d.browse ().size () == 3; });
  const auto locate = [&] (const std::filesystem::path &path)
    {
      for (const auto &row : d.browse ().page (0, 3).rows)
        if (version_location (d.store (), row.id) == path)
          return row.id;
      throw std::runtime_error ("missing imported photograph");
    };
  const auto chart = locate (rgb), camera = locate (raw);
  const auto imported = read_document (d.store (), camera);
  check (_film (imported.root).params.as<film> ().pack == pack.id ()
         && imported.resources.assets.at (pack.id ()) == pack);
  _open (d, chart);
  _activation (d, pack.id ());
  std::ofstream (dir / "pack.json", std::ios::app) << "\n";
  const auto replacement = ops::film::pin (dir);
  check (replacement != pack);
  _open (d, camera);
  const auto image = d.editor ()->current ();
  const auto &editor = image->document.editor;
  const auto id = _film (editor.current ()).id;
  check (d.editor ()->panels ()->focus (id));
  wait (
      [&]
        {
          auto *stock = d.editor ()->panels ()->field (id, "film");
          return stock && gtk_widget_get_mapped (stock);
        });
  check (editor.untouched () && *editor.current () == *imported.root
         && image->actions.film_pack
         && image->actions.film_pack->file == pack);
  auto stale = gtk::hold (d.editor ()->panels ()->field (id, "film"));
  _open (d, unbound);
  gtk_drop_down_set_selected (GTK_DROP_DOWN (stale.get ()), 1);
  const auto previous = d.editor ()->current ();
  const auto &prior = previous->document.editor;
  const auto target = _film (prior.current ()).id;
  check (d.editor ()->panels ()->focus (target));
  run_for (.1);
  // this camera's only automatic change disables highlight reconstruction
  auto observed = *before.root;
  step<ops::highlights_settings> (observed).enabled = false;
  check (prior.revisions ().size () == 2
         && *prior.revisions ().front () == *before.root
         && *prior.current () == observed && editor.untouched ());
  check (d.editor ()->add_operation ("exposure"));
  check (!_film (prior.current ()).params.as<film> ().pack && d.run ("undo"));
  const auto enable = [&] (bool on)
    {
      check (previous->actions.send (prior.id (), set_enabled{ target, on })
             == action_result::changed);
    };
  enable (false);
  enable (true);
  check (_film (prior.current ()).params.as<film> ().pack == pack.id ());
  check (d.run ("undo") && d.run ("undo"));
  run_for (.1);
  check (*prior.current () == observed);
  set_workflow (d.store (), pixel_workflow::spektrafilm, false, "feed0001");
  _open (d, chart);
  check (d.editor ()->current ()->actions.film_pack->file == replacement);
  std::filesystem::remove_all (dir);
  const auto saved
      = _film (d.editor ()->current ()->document.editor.current ())
            .params.as<film> ();
  check (saved.pack == pack.id () && saved.film == "slide");
  _open (d, camera);
  check (d.editor ()->current ()->document.editor.untouched ());
  d.close ();
  wait ([&] { return !d.window (); });
  check (find_version (d.store (), camera)->head == imported.version.head);
  check (_film (read_document (d.store (), chart).root).params
         == operation_values (saved));
}
