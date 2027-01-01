/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "tests/unit/DESK/steps.h"
#include "tests/unit/support/profile.h"
#include "ui/libs/print_settings.hpp"

#include <fstream>
#include <iostream>

using namespace dt::cases;
using namespace dt::printing;

namespace
{
const std::vector<printer> studio{
  { "studio",
    { {}, { "letter", 216, 279 } },
    { { "stationery", "plain" }, { "photographic-glossy", "glossy" } } },
  { "lab", { { "square", 210, 210 } }, { { "matte" } } },
  { "bare", { {} }, {} }
};

GtkWidget *
_field (GtkWidget *root, std::string_view title)
{
  auto *label
      = find (root,
              [title] (GtkWidget *w)
                {
                  return GTK_IS_LABEL (w)
                         && gtk_label_get_mnemonic_widget (GTK_LABEL (w))
                         && gtk_label_get_text (GTK_LABEL (w)) == title;
                });
  check (label);
  return gtk_label_get_mnemonic_widget (GTK_LABEL (label));
}

GtkCheckButton *
_lock (GtkWidget *root)
{
  auto *control = find (root,
                        [] (GtkWidget *w)
                          {
                            return GTK_IS_CHECK_BUTTON (w)
                                   && !g_strcmp0 (gtk_check_button_get_label (
                                                      GTK_CHECK_BUTTON (w)),
                                                  "link margins");
                          });
  check (control);
  return GTK_CHECK_BUTTON (control);
}

void
_ticket (const controls &panel, std::string_view queue, std::string_view paper,
         std::string_view medium,
         std::source_location at = std::source_location::current ())
{
  const auto plan = panel.read_layout ({}) ();
  const auto result = panel.destination ({ plan, "test layout", {}, {} });
  const auto found = result.options.find ("media-type");
  const auto type = found == result.options.end () ? "" : found->second;
  std::cerr << result.queue << ' ' << plan.setup.paper.name
            << " medium=" << type << '\n';
  check (result.queue == queue && result.options.at ("media") == paper
             && result.title == "test layout" && type == medium
             && (found != result.options.end ()) == !medium.empty (),
         at);
}
}

int
main ()
{
  profile paths;
  gtk_init ();
  action last = action::cancel;
  const auto changed = [&] (action a) { last = a; };
  const auto directory = paths.config / "darktable";
  const auto config = directory / "print-gtk4.ini";
  {
    const auto root
        = dt::gtk::hold (gtk_box_new (GTK_ORIENTATION_VERTICAL, 0));
    controls panel (GTK_BOX (root.get ()), {}, changed);
    panel.destinations ({});
    auto *top = GTK_SPIN_BUTTON (_field (root.get (), "top margin"));
    auto *other = _field (root.get (), "right margin");
    auto *lock = _lock (root.get ());
    gtk_spin_button_set_value (top, 30);
    const auto independent = panel.read_page ();
    const bool unlocked = !gtk_check_button_get_active (lock);
    check (last == action::preview);
    const auto &[t, r, b, l] = independent.inset;
    std::cerr << "top edit (mm): " << t << ' ' << r << ' ' << b << ' ' << l
              << '\n';

    panel.save ();
    g_autoptr (GKeyFile) file = g_key_file_new ();
    check (g_key_file_load_from_file (file, config.c_str (), G_KEY_FILE_NONE,
                                      nullptr));
    panel.destinations (studio);
    _ticket (panel, "studio", "iso_a4_210x297mm", "stationery");
    check (!g_key_file_has_key (file, "settings", "medium", nullptr));
    check (independent.inset == margins{ 30, 17, 17, 17 } && unlocked);
    check (measure (independent).printable == rect{ 17, 30, 176, 250 });
    gtk_check_button_set_active (lock, true);
    const auto linked = panel.read_page ();
    const auto &[lt, lr, lb, ll] = linked.inset;
    std::cerr << "link toggle (mm): " << lt << ' ' << lr << ' ' << lb << ' '
              << ll << '\n';
    check (linked.inset == margins{ 30, 30, 30, 30 } && last == action::preview
           && !gtk_widget_get_sensitive (other));
    check (measure (linked).printable == rect{ 30, 30, 150, 237 });
    gtk_spin_button_set_value (top, 31);
    check (panel.read_page ().inset == margins{ 31, 31, 31, 31 });
    gtk_drop_down_set_selected (GTK_DROP_DOWN (_field (root.get (), "paper")),
                                1);
    gtk_drop_down_set_selected (GTK_DROP_DOWN (_field (root.get (), "media")),
                                2);
    panel.save ();
  }
  {
    const auto root
        = dt::gtk::hold (gtk_box_new (GTK_ORIENTATION_VERTICAL, 0));
    controls panel (GTK_BOX (root.get ()), {}, changed, directory);
    panel.destinations (studio);
    _ticket (panel, "studio", "letter", "photographic-glossy");
    auto *lock = _lock (root.get ());
    check (gtk_check_button_get_active (lock)
           && panel.read_page ().inset == margins{ 31, 31, 31, 31 });
    auto *queue = GTK_DROP_DOWN (_field (root.get (), "printer"));
    gtk_drop_down_set_selected (queue, 2);
    _ticket (panel, "bare", "iso_a4_210x297mm", "");
    gtk_drop_down_set_selected (queue, 1);
    _ticket (panel, "lab", "square", "matte");
    gtk_drop_down_set_selected (GTK_DROP_DOWN (_field (root.get (), "media")),
                                0);
    gtk_check_button_set_active (lock, false);
    gtk_spin_button_set_value (
        GTK_SPIN_BUTTON (_field (root.get (), "right margin")), 19);
    panel.save ();
  }
  {
    const auto root
        = dt::gtk::hold (gtk_box_new (GTK_ORIENTATION_VERTICAL, 0));
    controls panel (GTK_BOX (root.get ()), {}, changed, directory);
    panel.destinations (studio);
    _ticket (panel, "lab", "square", "");
    check (!gtk_check_button_get_active (_lock (root.get ())));
    check (panel.read_page ().inset == margins{ 31, 19, 31, 31 });
  }
  std::ofstream (config)
      << "[settings]\nlink_margins=1\ntop=31\nright=19\nbottom=17\nleft=15\n";
  {
    const auto root
        = dt::gtk::hold (gtk_box_new (GTK_ORIENTATION_VERTICAL, 0));
    controls panel (GTK_BOX (root.get ()), {}, changed, directory);
    check (gtk_check_button_get_active (_lock (root.get ()))
           && panel.read_page ().inset == margins{ 31, 19, 17, 15 });
    gtk_check_button_set_active (_lock (root.get ()), false);
    check (panel.read_page ().inset == margins{ 31, 31, 31, 31 }
           && last == action::preview);
  }
}
