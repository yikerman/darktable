/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "session/prepare_import.h"
#include "tests/unit/DESK/steps.h"
#include "tests/unit/INPUT/fixtures.h"
#include "tests/unit/support/press.h"
#include "tests/unit/support/profile.h"
#include "ui/libs/camera.hpp"
#include "ui/libs/print_settings.hpp"
#include <atomic>
#include <format>
#include <fstream>
#include <semaphore>

using namespace dt;
using namespace dt::cases;

static GtkWidget *
_field (GtkWidget *root, std::string_view name)
{
  auto *label
      = find (root,
              [=] (GtkWidget *w)
                {
                  if (GTK_IS_EXPANDER (w))
                    gtk_expander_set_expanded (GTK_EXPANDER (w), true);
                  return GTK_IS_LABEL (w)
                         && name == gtk_label_get_text (GTK_LABEL (w))
                         && gtk_label_get_mnemonic_widget (GTK_LABEL (w));
                });
  check (label);
  return gtk_label_get_mnemonic_widget (GTK_LABEL (label));
}

static void
_precision (const profile &paths)
{
  const auto icc = paths.output / "press.icc";
  const auto ink = press (true);
  std::ofstream (icc, std::ios::binary)
      .write (reinterpret_cast<const char *> (ink.bytes ().data ()),
              ink.bytes ().size ());
  auto host = gtk::hold (GTK_BOX (gtk_box_new (GTK_ORIENTATION_VERTICAL, 0)));
  printing::controls fields (host.get (), {}, [] (printing::action) {});
  check (fields.read_layout ({}) ().color.depth == precision::u8);
  auto *entry = GTK_EDITABLE (
      _field (GTK_WIDGET (host.get ()), "printer ICC profile"));
  gtk_editable_set_text (entry, icc.c_str ());
  check (fields.read_layout ({}) ().color.depth == precision::u16);
  auto *depth = GTK_DROP_DOWN (_field (GTK_WIDGET (host.get ()), "precision"));
  gtk_drop_down_set_selected (depth, 0);
  fields.save ();
  auto second
      = gtk::hold (GTK_BOX (gtk_box_new (GTK_ORIENTATION_VERTICAL, 0)));
  printing::controls restored (second.get (), {}, [] (printing::action) {});
  check (restored.read_layout ({}) ().color.depth == precision::u8);
}

int
main (int argc, char **)
{
  profile paths;
  g_autoptr (GtkApplication) app = gtk_application_new (
      "org.darktable.test.handoff", G_APPLICATION_NON_UNIQUE);
  check (g_application_register (G_APPLICATION (app), nullptr, nullptr));
  if (argc > 1)
    {
      _precision (paths);
      return 0;
    }
  std::binary_semaphore release{ 0 };
  std::atomic<unsigned> calls = 0;
  std::atomic<bool> available = false;
  printing::service printer{
    [&] (std::stop_token)
      {
        ++calls;
        release.acquire ();
        if (!available)
          return std::vector<printing::printer>{};
        return std::vector<printing::printer>{ { std::string (140, 'x'),
                                                 { { "small", 76.2, 101.6 } },
                                                 {},
                                                 75,
                                                 true } };
      },
    [] (const printing::ticket &, const pinned_asset &,
        std::stop_token) -> handoff_status
      { g_error ("printing a proof was not requested"); }
  };
  const auto simulated = handoff_part (printer);
  const auto all = desktop_parts ();
  std::vector<const part *> parts (all.begin (), all.end ());
  std::ranges::replace (parts, &dt::parts::handoff, &simulated);
  view_spec::enter late;
  const part delayed{ .views = { { "delayed", "delayed", 91,
                                   [&] (desk &, view_spec::enter enter)
                                     {
                                       late = std::move (enter);
                                       return true;
                                     } } } };
  parts.push_back (&delayed);
  settings_store config (paths.config / "darktable" / "desktop-gtk4.ini");
  config.override ("ui/welcomed=1");
  config.override ("backup/days=0");
  auto fail = [] (desk &) -> view_instance
    { throw std::invalid_argument ("late refusal"); };
  {
    desk d (app, { paths.database, config, parts });
    const auto settle = [&] { wait ([&] { return !d.busy (); }, 10); };
    settle ();
    const auto print = d.actions ().match ({ GDK_KEY_p }, d.view ());
    check (print && print->name == "view/print");
    check (!d.show ("print") && d.view () == "lighttable" && !calls);
    if (!printing::pdf_available ())
      return 0;
    const auto first = paths.output / "a.tif", second = paths.output / "b.tif";
    write_chart (first);
    write_chart (second, 3);
    auto ids = import_photos (
        d.store (), d.events (),
        std::array{ prepare_import (first), prepare_import (second) });
    settle ();
    const auto choose = [&] (unsigned index)
      {
        check (d.browse ().select ({ d.browse ().generation (), ids[index] }));
      };
    choose (0);
    check (d.open (ids.front ()));
    settle ();
    auto *editor = d.editor ();
    const auto selected = editor->current ();
    check (d.show ("print"));
    wait ([&] { return calls == 1; });
    check (!editor->leaving () && d.view () == "darkroom");
    release.release ();
    settle ();
    check (d.editor () == editor && editor->current () == selected
           && posted (d, "no printers found"));
    check (d.show ("delayed"));
    late (fail);
    check (d.editor () == editor && !editor->leaving ()
           && editor->current () == selected && posted (d, "late refusal"));
    check (!late (fail));
    check (d.show ("lighttable"));
    settle ();
    available = true;
    auto lookup = [&]
      {
        const auto count = calls.load ();
        check (d.show ("print"));
        wait ([&] { return calls == count + 1; });
      };
    lookup ();
    check (d.show ("lighttable"));
    release.release ();
    settle ();
    check (d.view () == "lighttable");
    lookup ();
    choose (1);
    release.release ();
    settle ();
    check (d.view () == "lighttable");
    lookup ();
    check (d.open (ids.back ()));
    release.release ();
    settle ();
    check (d.view () == "darkroom"
           && d.editor ()->current ()->document.version ().id == ids.back ());
    check (d.show ("lighttable"));
    settle ();
    choose (1);
    send ("windowfocus --sync key p");
    wait ([&] { return calls == 5; });
    release.release ();
    settle ();
    check (d.view () == "print" && calls == 5);
    check (d.panels ().widget ("filmstrip")
           && d.panels ().reveal ("print_settings"));
    wait ([&] { return gtk_widget_get_mapped (d.view_tools ()); });
    auto *window = GTK_WIDGET (d.window ());
    check (d.table ());
    wait ([&] { return d.table ()->picture (ids[0]); });
    auto *other = GTK_WIDGET (d.table ()->picture (ids[0]));
    gtk_test_widget_wait_for_draw (other);
    graphene_rect_t bounds;
    check (gtk_widget_compute_bounds (other, window, &bounds));
    const auto scale = gtk_widget_get_scale_factor (other);
    auto pointer = [&] (unsigned button)
      {
        send (std::format (
            "windowfocus --sync mousemove --window %1 {} {} click {}",
            int ((bounds.origin.x + bounds.size.width / 2) * scale),
            int ((bounds.origin.y + bounds.size.height / 2) * scale), button));
      };
    const auto start = bounds.origin.x;
    pointer (4);
    wait (
        [&]
          {
            return gtk_widget_compute_bounds (other, window, &bounds)
                   && bounds.origin.x > start;
          });
    check (d.browse ().anchor () == ids[1]);
    pointer (1);
    wait ([&] { return d.browse ().anchor () == ids[0] && !d.busy (); });
    check (d.view () == "print"
           && d.browse ().selection () == std::set{ ids[0] });
    auto *entry = GTK_EDITABLE (_field (window, "printer ICC profile"));
    auto *intent = GTK_DROP_DOWN (_field (window, "intent"));
    auto *button = cases::button (window, "softproof");
    check (button && !gtk_widget_is_sensitive (button));
    const auto icc = paths.output / "press.icc";
    const auto ink = press (true);
    {
      std::ofstream output (icc, std::ios::binary);
      std::ranges::copy (ink.bytes (),
                         std::ostreambuf_iterator<char> (output));
    }
    gtk_editable_set_text (entry, icc.c_str ());
    gtk_drop_down_set_selected (intent, DT_INTENT_RELATIVE_COLORIMETRIC);
    gtk_drop_down_set_selected (GTK_DROP_DOWN (_field (window, "profile")), 1);
    settle ();
    check (gtk_widget_is_sensitive (button));
    auto *tools = d.view_tools ();
    gtk_test_widget_wait_for_draw (tools);
    auto *scroll = GTK_SCROLLED_WINDOW (
        gtk_widget_get_ancestor (tools, GTK_TYPE_SCROLLED_WINDOW));
    auto *width = gtk_scrolled_window_get_hadjustment (scroll);
    check (gtk_adjustment_get_upper (width)
           <= gtk_adjustment_get_page_size (width));
    click (gtk_widget_get_parent (GTK_WIDGET (entry)), "browse");
    wait (
        []
          {
            auto *chooser = cases::window ("printer ICC profile");
            auto *open
                = chooser ? gtk_window_get_default_widget (chooser) : nullptr;
            return open && gtk_widget_is_sensitive (open);
          });
    d.panels ().reset ();
    wait ([] { return !cases::window ("printer ICC profile"); });
    check (d.view_tools () == tools && d.panels ().reveal ("print_settings"));
    wait ([&] { return gtk_widget_get_mapped (tools); });
    check (gtk_editable_get_text (entry) == icc.string ());
    std::filesystem::remove (icc);
    click (window, "softproof");
    settle ();
    check (d.editor ()
           && d.editor ()->current ()->document.version ().id == ids[0]
           && d.editor ()->proofing ());
    const auto &frame = *d.editor ()->view ()->accepted ()->frame;
    check (frame.delivery.settings.type == DT_COLORSPACE_SRGB
           && frame.display->proof && frame.display->proof->settings.bpc
           && frame.display->proof->profile->id () == ink.id ()
           && !frame.display->paper
           && posted (d, "softproof uses the image settings"));
    check (d.run ("proof") && !d.editor ()->proofing ());
    check (d.run ("proof") && d.editor ()->proofing ());
    settle ();
    check (d.show ("delayed"));
    d.close ();
    wait ([&] { return !d.window (); });
  }
  check (!late (fail));
}
