/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "catalog/catalog_facts.h"
#include "tests/unit/DESK/steps.h"
#include "tests/unit/INPUT/fixtures.h"
#include "tests/unit/support/gtk_x11.h"
#include "tests/unit/support/profile.h"
#include "ui/gui/shortcuts.hpp"
#include "ui/libs/file_jobs.hpp"

#include <format>

using namespace dt;
using namespace dt::cases;

static GtkWidget *
toolbar_button (desk &d, std::string_view name)
{
  auto *control
      = find (GTK_WIDGET (d.window ()),
              [name] (GtkWidget *w)
                {
                  const auto *target = gtk::attached<shortcut_target> (w);
                  return GTK_IS_BUTTON (w) && target && target->name == name;
                });
  check (control);
  return control;
}

static GtkWidget *
popup (GtkWidget *parent)
{
  return find (parent, [] (GtkWidget *w)
                 { return GTK_IS_POPOVER (w) && gtk_widget_get_mapped (w); });
}

static void
point (desk &d, GtkWidget *widget, const std::string &gesture = {})
{
  gtk_test_widget_wait_for_draw (widget);
  graphene_rect_t box;
  check (gtk_widget_compute_bounds (widget, GTK_WIDGET (d.window ()), &box));
  const auto scale = gtk_widget_get_scale_factor (widget);
  send (std::format ("mousemove --window %1 {} {} {}",
                     int ((box.origin.x + box.size.width / 2) * scale),
                     int ((box.origin.y + box.size.height / 2) * scale),
                     gesture));
}

static void
proof_navigation (desk &d, version_id a, version_id b)
{
  auto &room = *d.editor ();
  const auto current = [&] { return room.current ()->document.version ().id; };
  const auto proof = toolbar_button (d, "proof");
  const auto options = [&] { return popup (proof); };
  const auto rate = [&] (version_id image)
    { return read_facts (d.store (), image).rating; };

  point (d, room.canvas ());
  send ("key space");
  wait ([&] { return !d.busy () && current () == b; });
  send ("key BackSpace");
  wait ([&] { return !d.busy () && current () == a; });

  send ("key ctrl+s");
  wait ([&] { return options (); });
  auto *menu = find (options (),
                     [] (GtkWidget *w) { return GTK_IS_MENU_BUTTON (w); });
  check (menu);
  point (d, menu, "click 1");
  wait ([&] { return popup (menu); });
  send ("key Escape");
  wait ([&] { return !popup (menu); });
  check (options () && !room.proofing ());
  point (d, menu, "click 1");
  wait ([&] { return popup (menu); });
  click (options (), "Adobe RGB (compatible)");
  wait ([&] { return !d.busy () && room.proofing (); });
  check (options () && !popup (menu));
  point (d, room.canvas ());
  send ("key Escape");
  wait ([&] { return !options (); });
  send ("key space");
  wait ([&] { return !d.busy () && (current () == b || !room.proofing ()); });
  send ("key 4");
  wait ([&] { return rate (a) == 4 || rate (b) == 4; });
  check (rate (a) == 1 && rate (b) == 4 && current () == b
         && room.proofing ());
  const auto &device = room.view ()->accepted ()->frame->display->proof;
  check (device && device->settings.type == DT_COLORSPACE_ADOBERGB);

  send ("key ctrl+s");
  wait ([&] { return !d.busy () && !room.proofing (); });
  send ("key ctrl+s BackSpace");
  wait ([&] { return !d.busy () && current () == a && room.proofing (); });
}

static void
toolbar_focus (desk &d)
{
  auto &room = *d.editor ();
  auto *canvas = room.canvas ();
  auto *warning = toolbar_button (d, "overexposed");
  auto *proof = toolbar_button (d, "proof");
  const auto focus = [&] { return gtk_window_get_focus (d.window ()); };

  check (gtk_widget_grab_focus (proof));
  point (d, warning, "click 3");
  wait ([&] { return popup (warning); });
  auto *first = focus ();
  check (first && gtk_widget_is_ancestor (first, popup (warning)));
  send ("key Tab");
  wait (
      [&]
        {
          return focus () && focus () != first
                 && gtk_widget_is_ancestor (focus (), popup (warning));
        });
  send ("key Escape");
  wait ([&] { return !popup (warning); });
  check (focus () == proof);
  const auto photo = room.current ();
  send ("key space");
  wait ([&] { return !d.busy () && !room.proofing (); });
  check (room.current () == photo);
  send ("key Tab");
  wait ([&] { return focus () && focus () != proof; });
  check (!window ("collapsing panels"));
  auto *tab = focus ();
  d.show_options ("proof");
  wait ([&] { return popup (proof); });
  send ("key Escape");
  wait ([&] { return !popup (proof); });
  check (focus () == tab);

  auto *search = find (d.panels ().widget ("modulegroups"),
                       [] (GtkWidget *w) { return GTK_IS_SEARCH_ENTRY (w); });
  check (search && gtk_widget_grab_focus (canvas));
  d.show_options ("proof");
  wait ([&] { return popup (proof); });
  point (d, search, "click 1");
  wait ([&] { return !popup (proof); });
  if (!focus () || !gtk_widget_is_ancestor (focus (), search))
    point (d, search, "click 1");
  wait ([&] { return focus () && gtk_widget_is_ancestor (focus (), search); });
  send ("key space 4");
  wait (
      [&]
        {
          return std::string_view (
                     gtk_editable_get_text (GTK_EDITABLE (search)))
                 == " 4";
        });
  gtk_editable_set_text (GTK_EDITABLE (search), "");

  check (gtk_widget_grab_focus (canvas));
  d.show_options ("proof");
  wait ([&] { return popup (proof); });
  auto prior = gtk::hold (popup (proof));
  d.show_options ("overexposed");
  wait ([&] { return popup (warning); });
  check (!gtk_widget_get_parent (prior.get ()));
  gtk_popover_popdown (GTK_POPOVER (prior.get ()));
  check (popup (warning));
  send ("key Escape");
  wait ([&] { return !popup (warning); });
  check (focus () == canvas);

  d.show_options ("proof");
  wait ([&] { return popup (proof); });
  auto retained = gtk::hold (popup (proof));
  gtk_widget_set_visible (proof, false);
  wait ([&] { return !gtk_widget_get_parent (retained.get ()); });
  check (focus () == canvas);
  gtk_widget_set_visible (proof, true);
  auto launcher = gtk::hold (proof);
  check (gtk_widget_grab_focus (proof));
  d.show_options ("overexposed");
  wait ([&] { return popup (warning); });
  gtk_widget_set_visible (proof, false);
  send ("key Escape");
  wait ([&] { return !popup (warning); });
  check (focus () != launcher.get () && focus () != warning);
  send ("key space");
  wait ([&] { return !d.busy () && room.current () != photo; });
  send ("key BackSpace");
  wait (
      [&]
        {
          return !d.busy ()
                 && room.current ()->document.version ().id
                        == photo->document.version ().id;
        });

  check (gtk_widget_grab_focus (canvas));
  d.show_options ("overexposed");
  wait ([&] { return popup (warning); });
  auto rebuilt = gtk::hold (popup (warning));
  const auto change
      = d.actions ().add ({ "test", "test", [] (const action_call &) {} });
  check (!gtk_widget_get_parent (rebuilt.get ()) && focus () == canvas);
}

static void
remap_and_close (desk &d, version_id b)
{
  auto &room = *d.editor ();
  const auto mapped = d.actions ().assign (
      { { inputs::kind::key, GDK_KEY_F9, 0, 0 }, { "next" } });
  shortcuts::store (d, mapped);
  check (gtk_widget_grab_focus (room.canvas ()));
  auto *proof = toolbar_button (d, "proof");
  d.show_options ("proof");
  wait ([&] { return popup (proof); });
  send ("key Escape F9");
  wait (
      [&]
        {
          const auto image = room.current ();
          return !d.busy () && image && image->document.version ().id == b;
        });

  check (d.run ("proof") && d.run ("second_window"));
  auto *other = room.window (true);
  check (other);
  send ("search --onlyvisible --name '^second preview$' windowfocus --sync "
        "key ctrl+s");
  wait ([&] { return !d.busy () && !room.proofing (); });
  send ("windowfocus --sync");
  wait ([&] { return gtk_window_is_active (d.window ()); });
  d.show_options ("proof");
  wait ([&] { return popup (proof); });
  auto retained = gtk::hold (popup (proof));
  auto *menu = find (retained.get (),
                     [] (GtkWidget *w) { return GTK_IS_MENU_BUTTON (w); });
  check (menu);
  gtk_menu_button_popup (GTK_MENU_BUTTON (menu));
  wait ([&] { return popup (menu); });
  gtk_window_close (d.window ());
  wait ([&] { return !d.window (); });
  check (!gtk_widget_get_parent (retained.get ()));
  gtk_popover_popdown (GTK_POPOVER (retained.get ()));
}

int
main ()
{
  cases::profile paths;
  g_log_set_writer_func (cases::popup_log, nullptr, nullptr);
  g_set_application_name ("darktable");
  auto *app = gtk_application_new ("org.darktable.test.proof-focus",
                                   G_APPLICATION_NON_UNIQUE);
  check (g_application_register (G_APPLICATION (app), nullptr, nullptr));
  const auto a = paths.home / "a.tif", b = paths.home / "b.tif";
  write_chart (a);
  write_chart (b, 6);
  {
    cases::desktop d (app, paths.database);
    import_files (d, { a, b });
    wait ([&] { return !d.busy () && d.browse ().size () == 2; });
    const auto page = d.browse ().page (0, 2);
    check (d.browse ().select (page.cell (0)) && d.open (page.cell (0).id));
    send ("windowfocus --sync");
    wait ([&] { return !d.busy () && gtk_window_is_active (d.window ()); });
    proof_navigation (d, page.cell (0).id, page.cell (1).id);
    toolbar_focus (d);
    remap_and_close (d, page.cell (1).id);
  }
  g_object_unref (app);
}
