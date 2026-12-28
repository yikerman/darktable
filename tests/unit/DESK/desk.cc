/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "catalog/backup.h"
#include "tests/unit/DESK/probe.h"
#include "tests/unit/DESK/steps.h"
#include "tests/unit/INPUT/fixtures.h"
#include "tests/unit/support/profile.h"
#include "ui/gui/welcome.hpp"
#include "ui/libs/file_jobs.hpp"

#include <semaphore>

using namespace dt;
using namespace dt::cases;

static std::vector<std::string>
_order (desk &d)
{
  std::vector<std::string> names;
  std::set<std::string> ids;
  for (const auto &p : d.panels ().entries ())
    {
      check (ids.insert (p.spec->name).second);
      names.push_back (std::string (p.shown ? "" : "-")
                       + (p.expanded ? "" : ">") + p.spec->name);
    }
  return names;
}

static void
_expect_fixture (desk &d, const std::vector<std::string> &order,
                 std::source_location site = std::source_location::current ())
{
  auto actual = _order (d);
  std::erase_if (actual, [&] (const std::string &name)
                   { return !std::ranges::contains (order, name); });
  check (actual == order, site);
}

static int
_sidebar (desk &d, const char *panel)
{
  return gtk_widget_get_width (gtk_widget_get_ancestor (
      d.panels ().widget (panel), GTK_TYPE_SCROLLED_WINDOW));
}

static void
_filters (desk &d)
{
  auto &room = *d.editor ();
  room.toggle_second ();
  wait (
      [&]
        {
          return room.view (true) && room.view (true)->accepted ()
                 && !d.busy ();
        });
  const auto before = room.view ()->accepted ();
  const auto second = room.view (true)->accepted ();
  check (before->request->options.filters == interpolation_filters{});
  d.run ("preferences");
  wait ([] { return window ("preferences"); });
  auto *dialog = GTK_WIDGET (window ("preferences"));
  const auto select =
      [&] (const char *title, unsigned count, unsigned initial, unsigned next)
    {
      auto *label = find (
          dialog,
          [&] (GtkWidget *w)
            {
              return GTK_IS_LABEL (w)
                     && !g_strcmp0 (gtk_label_get_text (GTK_LABEL (w)), title);
            });
      check (label);
      auto *box
          = GTK_DROP_DOWN (gtk_label_get_mnemonic_widget (GTK_LABEL (label)));
      check (g_list_model_get_n_items (gtk_drop_down_get_model (box)) == count
             && gtk_drop_down_get_selected (box) == initial);
      gtk_drop_down_set_selected (box, next);
    };
  select ("pixel interpolator (warp)", 3, 1, 2);
  select ("pixel interpolator (scaling)", 4, 3, 0);
  click (dialog, "apply");
  check (!room.view ()->current (before->id)
         && !room.view (true)->current (second->id));
  const interpolation_filters changed{ pixel_filter::lanczos2,
                                       pixel_filter::bilinear };
  check (preferred_filters (settings_store (d.settings ().file ()))
         == changed);
  wait ([&] { return !d.busy () && !window ("preferences"); });
  check (room.view ()->accepted ()->request->options.filters == changed
         && room.view (true)->accepted ()->request->options.filters
                == changed);
  check (before->request->options.filters == interpolation_filters{});
  settings_store invalid (d.settings ().file ());
  invalid.override (
      "plugins/lighttable/export/pixel_interpolator_warp=lanczos3");
  invalid.override ("plugins/lighttable/export/pixel_interpolator=unknown");
  check (preferred_filters (invalid) == interpolation_filters{});
  const auto saved = room.view ()->accepted ();
  d.change_settings (
      [] (settings_store &s)
        { s.set (warp_interpolator, int (pixel_filter::bilinear)); });
  d.change_settings (
      [] (settings_store &s)
        {
          s.set (warp_interpolator, int (pixel_filter::bicubic));
          s.set (scaling_interpolator, int (pixel_filter::lanczos3));
        });
  wait ([&] { return !d.busy (); });
  check (!room.view ()->current (saved->id)
         && room.view ()->accepted ()->request->options.filters
                == interpolation_filters{}
         && room.view (true)->accepted ()->request->options.filters
                == interpolation_filters{});
  room.toggle_second ();
}

static void
_registrations (GtkApplication *app, const cases::profile &paths)
{
  const auto a = paths.home / "a.tif", b = paths.home / "b.tif";
  write_chart (a);
  write_chart (b, 6);
  {
    cases::desktop d (app, paths.database);
    const auto settled = [&] { return !d.busy (); };
    check (probe.services == 1 && probe.applied == 1 && probe.built == 1);
    check (d.panels ().widget ("probe") && !d.panels ().widget ("second"));
    // the fragment replaced this part of the application
    check (!d.actions ().find ("culling"));
    import_files (d, { a, b });
    wait (settled);
    auto &browse = d.browse ();
    check (browse.size () == 2 && probe.updated > 1);
    d.panels ().expand ("second", true);
    check (probe.built == 2);

    // a key reaches the action with the selection
    const auto page = browse.page (0, 2);
    browse.select (page.cell (1));
    send ("windowfocus --sync");
    wait ([&] { return gtk_window_is_active (d.window ()); });
    gtk_widget_grab_focus (d.table ()->widget ());
    send ("key j");
    wait ([&] { return probe.photos.size () == 1; });
    check (probe.photos.front () == std::vector{ page.cell (1).id });
    click (GTK_WIDGET (d.window ()), "probe action");
    check (probe.photos.size () == 2);
    // tab hides the panels from the view, and moves the focus among the panels
    for (const char *answer : { "no", "yes" })
      {
        send ("windowfocus --sync");
        wait ([&] { return gtk_window_is_active (d.window ()); });
        gtk_widget_grab_focus (d.table ()->widget ());
        send ("key Tab");
        wait ([] { return window ("collapsing panels"); });
        check (!d.alone_shown ());
        click (GTK_WIDGET (window ("collapsing panels")), answer);
        wait ([] { return !window ("collapsing panels"); });
      }
    wait ([&]
            { return !gtk_widget_get_mapped (d.panels ().widget ("probe")); });
    send ("windowfocus --sync");
    wait ([&] { return gtk_window_is_active (d.window ()); });
    gtk_widget_grab_focus (d.table ()->widget ());
    send ("key Tab");
    wait ([&]
            { return gtk_widget_get_mapped (d.panels ().widget ("probe")); });
    check (d.panels ().reveal ("tagging"));
    wait ([&] { return button (d.panels ().widget ("tagging"), "new"); });
    auto *first = button (d.panels ().widget ("tagging"), "new");
    check (first && gtk_widget_grab_focus (first));
    send ("key Tab");
    wait ([&] { return gtk_window_get_focus (d.window ()) != first; });
    check (gtk_widget_get_mapped (d.panels ().widget ("probe")));
    d.run ("probe/fail");
    check (posted (d, "the probe failed") && !d.run ("probe/module"));

    // the preferences show the setting. a refused value changes nothing
    const auto preferences = [&] (int level)
      {
        d.run ("preferences");
        wait ([] { return window ("preferences"); });
        auto *dialog = window ("preferences");
        auto *label = find (GTK_WIDGET (dialog),
                            [] (GtkWidget *w)
                              {
                                return GTK_IS_LABEL (w)
                                       && !g_strcmp0 (
                                           gtk_label_get_text (GTK_LABEL (w)),
                                           "probe level");
                              });
        gtk_spin_button_set_value (
            GTK_SPIN_BUTTON (
                gtk_label_get_mnemonic_widget (GTK_LABEL (label))),
            level);
        click (GTK_WIDGET (dialog), "apply");
        return dialog;
      };
    const auto engine = d.engine ();
    preferences (4);
    wait ([] { return !window ("preferences"); });
    check (probe.applied == 2
           && settings_store (d.settings ().file ()).get (probe_level) == 4
           && d.engine () == engine);
    auto *refused = preferences (7);
    check (window ("preferences") && d.settings ().get (probe_level) == 4
           && probe.applied == 4);
    check (settings_store (d.settings ().file ()).get (probe_level) == 4);
    gtk_window_destroy (refused);

    // views. one that cannot open leaves the present one, one that has to stay
    // asks
    check (d.show ("probe") && d.view () == "probe" && probe.dropped == 2
           && probe.built == 3);
    check (!d.show ("refused") && d.view () == "probe"
           && posted (d, "the probe is not ready"));
    check (!d.show ("missing"));
    probe.stay = true;
    check (!d.show ("lighttable") && d.view () == "probe");
    auto *question = []
      {
        auto *windows = gtk_window_get_toplevels ();
        for (guint i = 0; i < g_list_model_get_n_items (windows); ++i)
          {
            g_autoptr (GtkWindow) w
                = GTK_WINDOW (g_list_model_get_item (windows, i));
            if (gtk_window_get_transient_for (w)
                && button (GTK_WIDGET (w), "leave without saving"))
              return w;
          }
        return static_cast<GtkWindow *> (nullptr);
      }();
    check (question);
    click (GTK_WIDGET (question), "leave without saving");
    wait ([&] { return d.view () == "lighttable"; });
    probe.stay = false;

    // the header and menu of a module
    check (d.open (page.cell (0).id));
    wait ([&] { return settled () && d.editor ()->current (); });
    _filters (d);
    d.run ("add_exposure");
    wait (settled);
    check (probe.headers > 0);
    const auto id = d.editor ()
                        ->current ()
                        ->document.editor.current ()
                        ->stack.front ()
                        .id;
    const auto entries = d.modules ().menu (id);
    check (entries.size () == 1 && entries.front ().label == "probe module");
    entries.front ().activate ();
    check (probe.module == id);

    // one that a script adds while its view is on screen
    auto added = d.panels ().add (
        { .name = "late",
          .label = "late",
          .views = {},
          .side = panel_side::left,
          .position = 0,
          .build = [] (desk &)
            { return panel_instance{ gtk_label_new ("late") }; } });
    check (d.panels ().widget ("late"));
    check (d.show ("lighttable"));
    wait ([&] { return !d.editor (); });
    check (d.panels ().widget ("late"));
    added.reset ();
    check (d.show ("darkroom") && !d.panels ().widget ("late"));
  }
  check (!probe.services && probe.built == probe.dropped);
}

static void
_layout (GtkApplication *app, const cases::profile &paths)
{
  std::vector<std::string> library, editor;
  int width;
  {
    cases::desktop d (app, paths.database);
    wait ([&] { return !d.busy (); });
    auto &panels = d.panels ();
    _expect_fixture (d,
                     std::vector<std::string>{
                         "darktable", ">import", "probe", "second", "tagging",
                         ">export" }); // expanded by the first test
    panels.move ("probe", 1);
    panels.expand ("probe", false);
    library = _order (d);
    _expect_fixture (d, std::vector<std::string>{ "darktable", ">import",
                                                  "second", ">probe",
                                                  "tagging", ">export" });
    auto *side = gtk_widget_get_ancestor (panels.widget ("tagging"),
                                          GTK_TYPE_SCROLLED_WINDOW);
    wait ([&] { return gtk_widget_get_width (side) > 0; });
    const int initial = _sidebar (d, "tagging");
    check (initial >= 174);
    graphene_rect_t bounds;
    check (
        gtk_widget_compute_bounds (side, GTK_WIDGET (d.window ()), &bounds));
    const auto scale = gtk_widget_get_scale_factor (side);
    auto move = [scale, bounds] (int delta)
      {
        return "mousemove --window %1 "
               + std::to_string (int (bounds.origin.x + 2 + delta) * scale)
               + " " + std::to_string (int (bounds.origin.y + 50) * scale);
      };
    send (move (0) + " mousedown 1 " + move (24) + " mouseup 1");
    wait ([&] { return _sidebar (d, "tagging") == initial - 24; });
    width = _sidebar (d, "tagging");

    // the resize can start a hover transition on the newly exposed button
    auto last = g_get_monotonic_time ();
    auto *clock = gtk_widget_get_frame_clock (GTK_WIDGET (d.window ()));
    const auto painting
        = g_signal_connect (clock, "paint",
                            G_CALLBACK (+[] (GdkFrameClock *, gint64 *at)
                                          { *at = g_get_monotonic_time (); }),
                            &last);
    constexpr auto quiet = 400 * G_TIME_SPAN_MILLISECOND;
    wait ([&] { return g_get_monotonic_time () - last >= quiet; });
    const auto settled = last;
    run_for (.5);
    g_signal_handler_disconnect (clock, painting);
    check (last == settled);

    check (d.open (*d.browse ().anchor ()));
    wait ([&] { return !d.busy (); });
    panels.show ("scopes", false);
    panels.move ("history", 1);
    d.show_side (panel_side::left, false);
    editor = _order (d);
    check (editor[0] == "-scopes"
           || std::ranges::find (editor, "-scopes") != editor.end ());
    check (d.show ("lighttable") && _order (d) == library
           && d.show ("darkroom") && _order (d) == editor);
    check (!d.side_visible (panel_side::left));
    d.hide_all (true);
    check (!gtk_widget_get_mapped (d.panels ().widget ("modules")));
    check (d.show ("lighttable")
           && gtk_widget_get_mapped (d.panels ().widget ("tagging")));
    gtk_window_close (d.window ());
    check (!d.window ());
  }
  {
    cases::desktop d (app, paths.database);
    wait (
        [&]
          {
            return !d.busy ()
                   && gtk_widget_get_mapped (d.panels ().widget ("tagging"));
          });
    check (_order (d) == library);
    wait ([&] { return _sidebar (d, "tagging") == width; });
    check (d.show ("darkroom") && _order (d) == editor
           && !d.side_visible (panel_side::left));
    d.show_side (panel_side::left, true);
    check (d.panels ().reveal ("scopes")
           && gtk_widget_get_visible (d.panels ().widget ("scopes")));
    check (d.panels ().reveal ("styles"));
    d.panels ().reset ();
    for (const auto &panel : d.panels ().entries ())
      if (std::ranges::contains (panel.spec->optional_views, "darkroom"))
        check (!panel.shown);
      else
        check (panel.shown == panel.spec->shown);
    // a panel nobody knew keeps its initial neighbor
    check (d.show ("lighttable"));
    auto added = d.panels ().add (
        { .name = "between",
          .label = "between",
          .views = {},
          .side = panel_side::right,
          .position = 40,
          .build
          = [] (desk &) { return panel_instance{ gtk_label_new ("") }; } });
    _expect_fixture (d, std::vector<std::string>{
                            "darktable", ">import", "second", ">probe",
                            "tagging", "between", ">export" });
  }
}

static void
_jobs (GtkApplication *app, const cases::profile &paths)
{
  cases::desktop d (app, paths.database);
  wait ([&] { return !d.busy (); });
  std::counting_semaphore<2> started{ 0 }, release{ 0 };
  std::vector<std::pair<int, bool>> finished;
  const auto start = [&] (const char *name, int n)
    {
      return d.jobs ().start (
          name,
          [&, n] (std::stop_token stop, job_progress &progress)
            {
              progress (1, 4);
              started.release ();
              if (n == 1)
                while (!stop.stop_requested ())
                  std::this_thread::yield ();
              else
                release.acquire ();
              check_canceled (stop);
              return n;
            },
          [&] (std::optional<int> value, bool canceled) -> job_report
            {
              finished.emplace_back (value.value_or (0), canceled);
              return { canceled ? "stopped" : "done",
                       severity::note,
                       { "one detail" } };
            });
    };
  start ("first job", 1);
  start ("second job", 2);
  started.acquire ();
  started.acquire ();
  check (d.jobs ().entries ().size () == 2
         && d.jobs ().entries ()[1].fraction == .25);
  auto *bar = find (GTK_WIDGET (d.window ()),
                    [] (GtkWidget *w)
                      {
                        return GTK_IS_PROGRESS_BAR (w)
                               && !g_strcmp0 (gtk_progress_bar_get_text (
                                                  GTK_PROGRESS_BAR (w)),
                                              "first job");
                      });
  check (bar);
  g_signal_emit_by_name (gtk_widget_get_next_sibling (bar), "clicked");
  wait ([&] { return d.jobs ().entries ().size () == 1; });
  check (finished == std::vector<std::pair<int, bool>>{ { 0, true } }
         && d.jobs ().entries ()[0].label == "second job"
         && !d.jobs ().entries ()[0].canceling);
  release.release ();
  wait ([&] { return !d.jobs ().busy (); });
  check (finished.back () == std::pair (2, false) && posted (d, "stopped")
         && posted (d, "done") && posted (d, "one detail"));

  d.jobs ().start (
      "broken job", [] (std::stop_token, job_progress &) -> int
        { throw std::runtime_error ("no luck"); },
      [] (std::optional<int>, bool) -> job_report { return { "never" }; });
  wait ([&] { return !d.jobs ().busy (); });
  check (posted (d, "broken job - no luck") && !posted (d, "never"));

  d.run ("backup");
  wait ([&] { return !d.jobs ().busy (); });
  check (posted (d, "catalog backed up"));
  const auto copies = list_backups (paths.database);
  check (copies.size () == 1);
  auto copy = catalog_store::read_only (copies.front ().file);
  browse_session photos;
  photos.refresh (copy);
  check (photos.size () == d.browse ().size ());
}

static void
_catalogs (GtkApplication *app, const cases::profile &paths)
{
  {
    cases::desktop d (app, paths.database);
    wait ([&] { return !d.busy (); });
    d.browse ().select (d.browse ().page (0, 1).cell (0));
    d.filter ({ .hide_rejected = true });
    d.report ("only here");
    check (d.browse ().size () == 2);
  }
  const auto other = paths.home / "other" / "catalog.db";
  std::filesystem::create_directory (other.parent_path ());
  {
    cases::desktop d (app, other);
    wait ([&] { return !d.busy (); });
    check (!d.browse ().size () && !d.browse ().anchor ()
           && d.browse ().selection ().empty ()
           && !d.browse ().filter ().hide_rejected && !posted (d, "only here")
           && !d.jobs ().busy ());
    check (std::filesystem::exists (other));
  }
  cases::desktop d (app, paths.database);
  check (d.browse ().size () == 2);
}

static void
_chooser (GtkApplication *app, const cases::profile &paths)
{
  const auto config = paths.config / "chooser.ini";
  const auto other = paths.home / "other" / "catalog.db";
  std::filesystem::path chosen;
  {
    settings_store settings (config);
    settings.override ("ui/welcomed=1");
    settings.override ("backup/days=0");
    remember_catalog (settings, paths.home / "gone.db");
    remember_catalog (settings, other);
    remember_catalog (settings, paths.database);
    remember_catalog (settings, other);
    check (known_catalogs (settings) == std::vector{ other, paths.database });
    desk d (app, { other, settings, desktop_parts (),
                   [&] (std::filesystem::path path) { chosen = path; } });
    d.run ("catalogs");
    wait ([] { return window ("choose a catalog"); });
    click (GTK_WIDGET (window ("choose a catalog")), paths.database.c_str ());
    check (chosen == paths.database && !window ("choose a catalog"));
  }
  // the overrides of a run are not stored
  settings_store settings (config);
  check (settings.text ("ui", "welcomed").empty ()
         && known_catalogs (settings).size () == 2);
  bool dismissed = false;
  choose_catalog (
      app, nullptr, settings, [] (const auto &) { check (false); },
      [&] { dismissed = true; });
  wait ([] { return window ("choose a catalog"); });
  gtk_window_close (window ("choose a catalog"));
  check (dismissed);

  // a file nobody can read is set aside, and its defaults hold until then
  const auto broken = paths.config / "broken.ini";
  g_file_set_contents (broken.c_str (), "no group = 1\n", -1, nullptr);
  settings_store odd (broken);
  check (!odd.problem ().empty () && odd.get (probe_level) == 3);
  odd.save ();
  check (!odd.problem ().empty ());
  odd.set (probe_level, 5);
  const auto finish = odd.final_save ();
  finish ();
  odd.set_text ("second", "catalog", "next");
  odd.save ();
  check (
      !settings_store (broken.string () + ".unreadable").problem ().empty ());
  check (std::filesystem::exists (broken.string () + ".unreadable")
         && settings_store (broken).get (probe_level) == 5);
  g_file_set_contents (broken.c_str (),
                       "[probe]\nlevel=77\n[other]\nkey=kept\n", -1, nullptr);
  settings_store range (broken);
  check (range.get (probe_level) == 3);
  try
    {
      range.set (probe_level, 10);
      check (false);
    }
  catch (const std::invalid_argument &)
    {
    }
  settings_store second (broken);
  second.set (probe_level, 6);
  second.save ();
  range.set_text ("layout", "width", "900");
  range.save ();
  settings_store merged (broken);
  check (merged.get (probe_level) == 6
         && merged.text ("layout", "width") == "900"
         && merged.text ("other", "key") == "kept");
}

// due only without a recent copy, and asked for once
static void
_first_start (GtkApplication *app, const cases::profile &paths)
{
  const auto config = paths.config / "fresh.ini";
  const auto catalog = paths.home / "fresh" / "catalog.db";
  std::filesystem::create_directory (catalog.parent_path ());
  for (int round = 0; round < 2; ++round)
    {
      settings_store settings (config);
      desk d (app, { catalog, settings, desktop_parts () });
      wait ([&] { return !d.busy (); });
      auto *dialog = window ("welcome to darktable");
      check (bool (dialog) == !round);
      if (dialog)
        click (GTK_WIDGET (dialog), "_close");
      check (list_backups (catalog).size () == 1);
    }
}

int
main ()
{
  cases::profile paths;
  g_set_application_name ("darktable");
  auto *app = gtk_application_new ("org.darktable.test.desk",
                                   G_APPLICATION_NON_UNIQUE);
  check (g_application_register (G_APPLICATION (app), nullptr, nullptr));
  _registrations (app, paths);
  _layout (app, paths);
  _jobs (app, paths);
  _catalogs (app, paths);
  _chooser (app, paths);
  _first_start (app, paths);
  while (g_main_context_iteration (nullptr, false))
    {
    }
  check (!gtk_application_get_windows (app));
  g_object_unref (app);
}
