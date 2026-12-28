/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "catalog/revision.h"
#include "tests/unit/DESK/steps.h"
#include "tests/unit/INPUT/fixtures.h"
#include "tests/unit/RECIPES/menu.h"
#include "tests/unit/support/gtk_x11.h"
#include "tests/unit/support/profile.h"
#include "ui/libs/collect.hpp"
#include "ui/libs/file_jobs.hpp"
#include <format>

using namespace dt;
using namespace dt::cases;

int
main ()
{
  cases::profile paths;
  g_log_set_writer_func (dt::cases::popup_log, nullptr, nullptr);
  g_set_application_name ("darktable");
  auto *app = gtk_application_new ("org.darktable.test.collect",
                                   G_APPLICATION_NON_UNIQUE);
  check (g_application_register (G_APPLICATION (app), nullptr, nullptr));
  {
    cases::desktop d (app, paths.database);
    send ("mousemove 1260 950");
    std::filesystem::create_directory (paths.home / "other");
    const auto a = paths.home / "a.tif", b = paths.home / "other" / "b.tif";
    write_chart (a, 1);
    write_chart (b, 2);
    import_files (d, { a, b });
    auto &browse = d.browse ();
    wait ([&] { return !d.busy () && browse.size () == 2; });
    const auto page = browse.page (0, 2);
    auto first = page.cell (0).id, second = page.cell (1).id;
    check (browse.filter () == collections::defaults ());
    check (d.panels ().widget ("filter") && d.panels ().widget ("timeline"));
    check (!d.panels ().widget ("collect")
           && !d.panels ().widget ("filtering"));
    change_facts (
        d.store (), d.events (), std::array{ first },
        { .rating = 4,
          .labels = { { 0, true } },
          .metadata = { { "capture_time", "2024-06-01T10:15:20" } } });
    change_facts (
        d.store (), d.events (), std::array{ second },
        { .metadata = { { "capture_time", "2023-01-01T00:02:03" } } });
    check (browse.select ({ browse.generation (), second }));
    auto frozen = browse.freeze ();
    auto service = collections::session (d);
    auto pending = collections::defaults ();
    pending.rules = { { parse_rule (collection_property::search, "a.tif") } };
    service->apply (pending);
    change_facts (d.store (), d.events (), std::array{ second },
                  { .rating = 2 });
    wait ([&] { return !service->loading; });
    check (browse.size () == 1 && browse.anchor () == first);
    auto basic = collections::defaults ();
    basic.rules = { { parse_rule (collection_property::history, "basic") } };
    service->apply (basic);
    wait ([&] { return !service->loading; });
    check (browse.size () == 2);
    check (d.open (first));
    wait ([&] { return d.editor ()->current () && !d.busy (); });
    check (d.panels ().widget ("filter"));
    const auto target = [&] (version_id id)
      {
        wait (
            [&]
              {
                return !service->loading && !d.busy () && d.editor ()
                       && d.editor ()->current ()
                       && d.editor ()->current ()->document.version ().id
                              == id;
              });
        check (d.targets ().versions == std::vector{ id });
      };
    auto none = basic;
    none.filters.back ().condition
        = parse_rule (collection_property::rating_range, "5");
    service->apply (none);
    target (first);
    check (browse.size () == 0 && !browse.anchor ());
    check (d.run ("next"));
    target (first);
    service->apply (basic);
    target (first);
    check (browse.anchor () == first);
    auto only_second = basic;
    only_second.filters.back ().condition
        = parse_rule (collection_property::rating_range, "2");
    service->apply (only_second);
    target (first);
    check (browse.size () == 1 && browse.anchor () == second
           && !browse.position (first));
    check (d.run ("next"));
    target (second);
    service->apply (basic);
    target (second);
    auto only_first = basic;
    only_first.filters.back ().condition
        = parse_rule (collection_property::rating_range, "4");
    service->apply (only_first);
    target (second);
    check (d.run ("previous"));
    target (first);
    service->apply (basic);
    target (first);
    service->apply (only_second);
    target (first);
    check (d.run ("previous"));
    target (second);
    service->apply (basic);
    target (second);
    service->apply (only_first);
    target (second);
    check (d.run ("next"));
    target (first);
    service->apply (basic);
    target (first);
    check (d.run ("add_exposure"));
    wait ([&] { return !d.busy (); });
    check (d.show ("lighttable"));
    wait ([&] { return !d.editor () && !service->loading; });
    check (browse.size () == 1 && browse.anchor () == second);
    const auto old = *find_version (d.store (), first);
    const auto image = load_revision (d.store (), *old.head);
    service->apply (collections::defaults ());
    // let the query take its snapshot without dispatching its GTK completion
    const auto deadline = g_get_monotonic_time () + 5 * G_TIME_SPAN_SECOND;
    while (service->loading->status () != job_status::completed
           && g_get_monotonic_time () < deadline)
      g_usleep (1000);
    check (service->loading->status () == job_status::completed);
    const auto saved = save_revision (d.store (), d.events (), old, image.root,
                                      image.resources);
    wait ([&] { return !service->loading && browse.size () == 2; });
    check (saved && browse.page (0, 1).rows[0].head == saved);
    const auto extra = duplicate_version (d.store (), d.events (), first);
    check (d.open (extra));
    target (extra);
    service->apply (only_second);
    target (extra);
    check (d.run ("add_exposure"));
    wait ([&] { return !d.busy (); });
    check (d.editor ()->save ());
    wait ([&] { return !d.editor ()->current ()->document.dirty (); });
    target (extra);
    check (remove_version (d.store (), d.events (), extra));
    target (second);
    check (d.show ("lighttable"));
    wait ([&] { return !d.editor () && !service->loading; });
    service->apply (collections::defaults ());
    wait ([&] { return !service->loading && browse.size () == 2; });
    check (browse.select ({ browse.generation (), second }));
    check (d.panels ().reveal ("collect"));
    auto *panel = d.panels ().widget ("collect");
    auto *entry
        = cases::find (panel, [] (GtkWidget *w) { return GTK_IS_ENTRY (w); });
    check (entry);
    wait (
        [&]
          {
            return cases::find (panel, [] (GtkWidget *w)
                                  { return GTK_IS_LIST_BOX_ROW (w); });
          });
    const auto choose = [&] (GtkWidget *parent, unsigned item)
      {
        auto *menu = cases::find (parent,
                                  [] (GtkWidget *w)
                                    {
                                      return GTK_IS_POPOVER_MENU (w)
                                             && gtk_widget_get_mapped (w);
                                    });
        check (menu);
        check (
            gtk_widget_activate_action (menu, "prompt.activate", "u", item));
      };
    auto roll = collections::defaults ();
    roll.rules = { { collection_test{ collection_property::film_roll,
                                      comparison::equal,
                                      a.parent_path ().string () } } };
    service->apply (roll);
    wait ([&] { return browse.size () == 1; });
    run_for (.08);
    auto *more = cases::find (
        panel,
        [] (GtkWidget *w)
          {
            return GTK_IS_BUTTON (w)
                   && !g_strcmp0 (gtk_button_get_icon_name (GTK_BUTTON (w)),
                                  "pan-down-symbolic");
          });
    check (more != nullptr);
    g_signal_emit_by_name (more, "clicked");
    choose (panel, 2);
    wait ([&] { return browse.size () == 2; });
    wait (
        [&]
          {
            return cases::find (panel,
                                [&] (GtkWidget *w)
                                  {
                                    return GTK_IS_LIST_BOX_ROW (w)
                                           && !g_strcmp0 (
                                               gtk_widget_get_tooltip_text (w),
                                               b.parent_path ().c_str ());
                                  });
          });
    service->apply (collections::defaults ());
    wait ([&] { return !service->loading; });
    check (browse.select ({ browse.generation (), second }));
    check (d.run ("filtering/color/0"));
    wait ([&] { return browse.size () == 1; });
    check (browse.anchor () == first
           && frozen.versions == std::vector{ second });
    check (d.run ("collect/back"));
    wait ([&] { return browse.size () == 2; });
    check (browse.anchor () == second);
    check (d.panels ().reveal ("filtering"));
    run_for (.4);
    auto *filters = d.panels ().widget ("filtering");
    for (const auto *label :
         { "remove this rule", "enable or disable this rule" })
      {
        auto *button = cases::find (
            filters, [=] (GtkWidget *w)
              { return !g_strcmp0 (gtk_widget_get_tooltip_text (w), label); });
        check (button && !gtk_widget_get_sensitive (button));
      }
    click (filters, "new sort");
    wait ([&] { return browse.filter ().then.size () == 1; });
    wait ([&] { return button (filters, "x"); });
    auto stale = gtk::hold (button (filters, "x"));
    click (filters, "x");
    click (filters, "x");
    wait ([&] { return browse.filter ().then.empty (); });
    click (filters, "new sort");
    wait (
        [&]
          {
            return browse.filter ().then.size () == 1 && button (filters, "x");
          });
    g_signal_emit_by_name (stale.get (), "clicked");
    check (!service->loading);
    click (filters, "x");
    wait ([&] { return browse.filter ().then.empty (); });
    auto s = collections::session (d);
    auto *time = d.panels ().widget ("timeline");
    if (gtk_widget_get_scale_factor (time) == 1)
      {
        graphene_rect_t bounds;
        check (gtk_widget_compute_bounds (time, GTK_WIDGET (d.window ()),
                                          &bounds));
        const auto move = [&] (int x)
          {
            return std::format (
                "mousemove --window %1 {} {} ", int (bounds.origin.x) + x,
                int (bounds.origin.y + bounds.size.height / 2));
          };
        send (move (5) + "click 1 mousemove 1260 950");
        wait ([&]
                { return browse.size () == 1 && browse.anchor () == second; });
        check (d.run ("collect/back"));
        wait ([&] { return browse.size () == 2; });
        run_for (.4);
        send (move (5) + "mousedown 1 " + move (178)
              + "mouseup 1 mousemove 1260 950");
        wait ([&] { return !browse.size (); });
        const auto &interval = std::get<collection_test> (
            browse.filter ().rules.back ().condition);
        check (interval.value == "2022:01" && interval.upper == "2022:06");
        check (d.run ("collect/back"));
        wait ([&] { return browse.size () == 2; });
      }
    for (auto join : { rule_join::unite, rule_join::exclude })
      {
        auto q = collections::defaults ();
        q.rules.push_back (
            { parse_rule (collection_property::day, "2023"), join });
        s->apply (q);
        wait ([&] { return !s->loading; });
        check (d.run ("timeline/start") && d.run ("timeline/stop"));
        wait ([&] { return !s->loading; });
        check (browse.filter ().rules.size () == 3
               && browse.filter ().rules[1] == q.rules[1]);
      }
    auto landscape = collections::defaults ();
    landscape.filters.push_back (
        { parse_rule (collection_property::aspect_ratio, "<1"),
          rule_join::intersect, false, true });
    landscape.filters[1].condition
        = parse_rule (collection_property::color, "0");
    s->apply (landscape);
    wait ([&] { return !s->loading; });
    const auto preset = [&] (GtkWidget *anchor, const char *label)
      {
        auto *menu = cases::find (anchor,
                                  [] (GtkWidget *w)
                                    {
                                      return GTK_IS_POPOVER_MENU (w)
                                             && gtk_widget_get_mapped (w);
                                    });
        check (menu && activate_preset (GTK_POPOVER (menu), label));
      };
    d.panels ().menu ("filter", filters);
    preset (filters, "landscape");
    wait ([&] { return !s->loading; });
    const auto &after = browse.filter ().filters;
    check (after.size () == 4 && after[3].pinned);
    check (std::get<collection_test> (after[1].condition).value.empty ());
    check (std::get<collection_test> (after[3].condition)
           == parse_rule (collection_property::aspect_ratio, ">=1.01"));
    auto *title = button (GTK_WIDGET (d.window ()), "collection filters");
    check (title);
    auto *header = gtk_widget_get_parent (gtk_widget_get_parent (title));
    auto *actions = gtk_widget_get_last_child (header);
    check (GTK_IS_BUTTON (actions));
    g_signal_emit_by_name (actions, "clicked");
    preset (header, "reset");
    wait ([&] { return !s->loading; });
    check (browse.filter ().filters.size () == 4
           && browse.filter ().filters[3].pinned);
    check (std::get<collection_test> (browse.filter ().filters[3].condition)
           == collection_test{ collection_property::aspect_ratio });
    s->apply (collections::defaults ());
    wait ([&] { return !s->loading; });
    change_facts (d.store (), d.events (), std::array{ second },
                  { .rating = 4 });
    const auto sort = [&] (unsigned index)
      {
        auto *drop = cases::find (
            filters,
            [] (GtkWidget *w)
              {
                return GTK_IS_DROP_DOWN (w)
                       && g_list_model_get_n_items (
                              gtk_drop_down_get_model (GTK_DROP_DOWN (w)))
                              == 16;
              });
        check (drop);
        gtk_drop_down_set_selected (GTK_DROP_DOWN (drop), index);
        wait ([&] { return !s->loading; });
      };
    sort (3);
    check (browse.filter ().sort == browse_sort::capture_time);
    sort (8);
    check (browse.filter ().sort == browse_sort::rating
           && browse.page (0, 1).rows[0].id == second);
    auto pinned = s->current ();
    pinned.filters = { { collection_test{ collection_property::search },
                         rule_join::intersect, false, true } };
    s->apply (pinned);
    const auto search = [&] (const char *which)
      {
        return cases::find (d.panels ().widget (which),
                            [] (GtkWidget *w)
                              {
                                return GTK_IS_SEARCH_ENTRY (w)
                                       && gtk_widget_get_mapped (w);
                              });
      };
    wait ([&] { return search ("filter") && search ("filtering"); });
    gtk_editable_set_text (GTK_EDITABLE (search ("filter")), "a.tif");
    wait ([&] { return browse.size () == 1 && browse.anchor () == first; });
    wait (
        [&]
          {
            return !g_strcmp0 (
                gtk_editable_get_text (GTK_EDITABLE (search ("filtering"))),
                "a.tif");
          });
    gtk_editable_set_text (GTK_EDITABLE (search ("filtering")), "");
    wait ([&] { return browse.size () == 2; });
    for (const auto *value : { "a.tif", "b.tif" })
      {
        auto q = s->current ();
        q.rules = { { parse_rule (collection_property::search, value) } };
        s->apply (std::move (q));
      }
    wait ([&] { return browse.size () == 1 && browse.anchor () == second; });
    check (!browse.current (page.cell (0)));
    check (d.run ("collect/history"));
    run_for (.1);
    send ("key Escape");
    run_for (.2);
    d.settings ().save ();
  }
  {
    cases::desktop d (app, paths.database);
    wait ([&] { return d.browse ().size () == 1; });
    auto &browse = d.browse ();
    check (browse.page (0, 1).rows.front ().filename == "b.tif");
    auto session = collections::session (d);
    check (!session->prior_filters.empty () && !session->prior_sorts.empty ());
    check (browse.history ().size () > 1);
    check (d.run ("collect/back"));
    wait ([&] { return !session->loading; });
    check (browse.size () == 2 && browse.filter ().sort == browse_sort::rating
           && browse.filename (*browse.anchor ()) == "a.tif");
    const auto restore = [&] (collections::history_part part)
      {
        auto *toolbar = d.panels ().widget ("filter");
        session->history (toolbar, part);
        auto *menu = cases::find (toolbar,
                                  [] (GtkWidget *w)
                                    {
                                      return GTK_IS_POPOVER_MENU (w)
                                             && gtk_widget_get_mapped (w);
                                    });
        check (menu);
        check (gtk_widget_activate_action (menu, "prompt.activate", "u", 0u));
        wait ([&] { return !session->loading; });
      };
    const auto q = browse.filter ();
    restore (collections::history_part::sort);
    check (browse.filter ().sort == browse_sort::capture_time
           && browse.filter ().filters == q.filters);
    restore (collections::history_part::filters);
    check (browse.filter ().sort == browse_sort::capture_time
           && browse.filter ().filters != q.filters && browse.size () == 1
           && browse.filename (*browse.anchor ()) == "a.tif");
    session->apply (collections::defaults ());
  }
  {
    cases::desktop d (app, paths.home / "fresh.db");
    wait ([&] { return !d.busy (); });
    check (d.browse ().size () == 0 && d.browse ().history ().empty ());
    check (d.browse ().filter () == collections::defaults ());
  }
  g_object_unref (app);
}
