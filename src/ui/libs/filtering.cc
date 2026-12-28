/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ui/libs/collect.hpp"
#include <algorithm>
#include <cmath>
#include <format>
#include <glib/gi18n.h>
#include <random>

namespace dt::collections
{
namespace
{
constexpr std::array sort_names{ N_ ("filename"),     N_ ("capture time"),
                                 N_ ("import time"),  N_ ("modification time"),
                                 N_ ("export time"),  N_ ("print time"),
                                 N_ ("rating"),       N_ ("id"),
                                 N_ ("color label"),  N_ ("group"),
                                 N_ ("full path"),    N_ ("custom sort"),
                                 N_ ("title"),        N_ ("description"),
                                 N_ ("aspect ratio"), N_ ("shuffle") };
constexpr std::array color_names{
  N_ ("red"),  N_ ("yellow"), N_ ("green"),
  N_ ("blue"), N_ ("purple"), N_ ("all colors")
};

GtkWidget *
_icon (const char *label, painter paint)
{
  auto *button = icon_button (label, std::move (paint));
  auto *child = gtk_button_get_child (GTK_BUTTON (button));
  gtk_widget_set_valign (child, GTK_ALIGN_CENTER);
  gtk_widget_set_halign (child, GTK_ALIGN_CENTER);
  return button;
}

unsigned
_mask (const collection_test &t)
{
  if (t.value.empty ())
    return 0;
  return t.value.starts_with ("0x")
             ? unsigned (std::stoul (t.value, nullptr, 16))
             : 1U << std::clamp (std::stoi (t.value), 0, 4);
}

void
_change_color (controller &s, std::size_t index, int color, bool exclude)
{
  auto q = s.current ();
  auto &t = std::get<collection_test> (q.filters.at (index).condition);
  auto mask = _mask (t);
  if (color == 6)
    mask ^= 0x80000000U;
  else
    {
      const unsigned bits = color == 5 ? 31 : 1U << color;
      mask &= ~(bits << (exclude ? 0 : 12));
      mask ^= bits << (exclude ? 12 : 0);
    }
  t.value = (mask & 0x7fffffffU) ? std::format ("0x{:x}", mask) : "";
  s.apply (std::move (q));
}

struct filtering : std::enable_shared_from_this<filtering>
{
  std::shared_ptr<controller> state;
  GtkBox *box;
  GtkWidget *count = nullptr;
  bool toolbar;
  std::optional<browse_query> shown;
  std::uint64_t version = 0;
  bool
  bound () const
  {
    const auto &q = state->current ();
    return q.then.size () == shown->then.size ()
           && std::ranges::equal (
               q.filters, shown->filters,
               [] (const auto &a, const auto &b)
                 {
                   const auto *lhs
                       = std::get_if<collection_test> (&a.condition);
                   const auto *rhs
                       = std::get_if<collection_test> (&b.condition);
                   if (!lhs || !rhs)
                     return a == b;
                   return lhs->property == rhs->property
                          && lhs->key == rhs->key && a.pinned == b.pinned
                          && a.disabled == b.disabled;
                 });
  }
  std::map<std::size_t, GtkEditable *> searches;
  explicit filtering (desk &d, bool top)
      : state (session (d)),
        box (GTK_BOX (gtk_box_new (
            top ? GTK_ORIENTATION_HORIZONTAL : GTK_ORIENTATION_VERTICAL, 4))),
        toolbar (top)
  {
    if (top)
      {
        gtk_widget_add_css_class (GTK_WIDGET (box), "collection-tools");
        gtk_widget_set_valign (GTK_WIDGET (box), GTK_ALIGN_CENTER);
        gtk_widget_set_hexpand (GTK_WIDGET (box), true);
      }
    else
      {
        gtk_widget_set_margin_start (GTK_WIDGET (box), 10);
        gtk_widget_set_margin_end (GTK_WIDGET (box), 10);
        gtk_widget_set_margin_top (GTK_WIDGET (box), 5);
        gtk_widget_set_margin_bottom (GTK_WIDGET (box), 5);
      }
  }

  void
  sort (GtkBox *row, std::size_t i)
  {
    auto q = *shown;
    sort_key current
        = i == 0 ? sort_key{ q.sort, q.descending } : q.then.at (i - 1);
    std::vector<bauhaus::option> options;
    for (auto id : { 0, 10, 14, 1, 2, 3, 4, 5, 6, 8, 12, 13, 9, 7, 11, 15 })
      options.push_back ({ id, _ (sort_names[id]) });
    const auto bound = bind_rows (*this);
    auto set = [bound, i] (std::optional<browse_sort> choice)
      {
        if (auto self = bound ())
          {
            auto q = self->state->current ();
            auto key
                = i == 0 ? sort_key{ q.sort, q.descending } : q.then[i - 1];
            if (choice)
              {
                if (i == q.then.size () && key.key != *choice)
                  q.previous = key;
                key.key = *choice;
                if (key.key == browse_sort::shuffle)
                  q.seed = std::random_device{}();
              }
            else
              key.descending = !key.descending;
            if (i == 0)
              {
                q.sort = key.key;
                q.descending = key.descending;
              }
            else
              q.then.at (i - 1) = key;
            self->state->apply (std::move (q));
          }
      };
    if (toolbar)
      gtk_box_append (row, gtk_label_new (_ ("sort by")));
    auto *drop = bauhaus::chooser (toolbar ? "" : _ ("sort by"), options,
                                   int (current.key),
                                   [set] (int id) { set (browse_sort (id)); });
    bauhaus::mute_scrolling (drop);
    gtk_widget_set_hexpand (drop, true);
    gtk_box_append (row, drop);
    auto *sort_order = _icon (_ ("sort order"),
                              [current] (const paint_context &ctx)
                                {
                                  auto *cr = ctx.cr;
                                  cairo_set_line_width (cr, 1.5);
                                  for (int k = 0; k < 3; ++k)
                                    {
                                      const int y = current.descending
                                                        ? 13 - k * 5
                                                        : 3 + k * 5;
                                      cairo_move_to (cr, 7, y);
                                      cairo_line_to (cr, 9 + k * 3, y);
                                    }
                                  cairo_move_to (cr, 3, 1);
                                  cairo_line_to (cr, 3, 15);
                                  cairo_move_to (cr, 0, 11);
                                  cairo_line_to (cr, 3, 15);
                                  cairo_line_to (cr, 6, 11);
                                  cairo_stroke (cr);
                                });
    gtk_box_append (row, sort_order);
    gtk::on (sort_order, "clicked", [set] { set ({}); });
    if (i)
      button (row, "x",
              [bound, i]
                {
                  if (auto self = bound ())
                    {
                      auto q = self->state->current ();
                      q.then.erase (q.then.begin () + i - 1);
                      self->state->apply (std::move (q));
                    }
                });
  }

  void
  edit (std::size_t i, collection_test t)
  {
    auto q = state->current ();
    q.filters.at (i).condition = std::move (t);
    state->apply (std::move (q));
  }

  void
  colors (GtkBox *row, std::size_t i, const collection_test &t)
  {
    const auto bound = bind_rows (*this);
    const auto mask = _mask (t);
    for (int k = 0; k < 6; ++k)
      {
        auto *w = _icon (_ (color_names[k]),
                         [k, mask] (const paint_context &ctx)
                           {
                             constexpr std::array<const char *, 6> inks{
                               "#ae3030", "#d2ac30", "#4cac47",
                               "#4385d2", "#ac39a1", "#a0a0a0"
                             };
                             GdkRGBA color;
                             gdk_rgba_parse (&color, inks[k]);
                             auto *cr = ctx.cr;
                             gdk_cairo_set_source_rgba (cr, &color);
                             const unsigned bits = k == 5 ? 31 : 1U << k;
                             cairo_set_line_width (cr, 1.2);
                             cairo_arc (cr, 8, 8, 7, 0, 2 * G_PI);
                             if (mask & bits)
                               cairo_fill (cr);
                             else
                               cairo_stroke (cr);
                             if (mask & (bits << 12))
                               {
                                 cairo_move_to (cr, 2, 14);
                                 cairo_line_to (cr, 14, 2);
                                 cairo_stroke (cr);
                               }
                           });
        gtk_widget_set_hexpand (w, false);
        gtk_box_append (row, w);
        gtk_widget_add_css_class (w, "flat");
        auto set = [bound, i, k] (bool exclude)
          {
            if (auto self = bound ())
              _change_color (*self->state, i, k, exclude);
          };
        gtk::on (w, "clicked", [set] { set (false); });
        bind_input (w, { .capture = true,
                         .press = [set] (pointer_sample p)
                           {
                             if (!(p.modifiers & GDK_CONTROL_MASK))
                               return false;
                             set (true);
                             return true;
                           } });
      }
    auto *join = _icon (_ ("intersection or union"),
                        [mask] (const paint_context &ctx)
                          {
                            cairo_set_line_width (ctx.cr, 1);
                            for (int x : { 5, 11 })
                              {
                                cairo_arc (ctx.cr, x, 8, 5, 0, 2 * G_PI);
                                cairo_stroke (ctx.cr);
                              }
                            if (mask & 0x80000000U)
                              {
                                cairo_arc (ctx.cr, 8, 8, 2, 0, 2 * G_PI);
                                cairo_fill (ctx.cr);
                              }
                          });
    gtk_box_append (row, join);
    gtk::on (join, "clicked",
             [bound, i]
               {
                 if (auto self = bound ())
                   _change_color (*self->state, i, 6, false);
               });
  }

  void
  rating (GtkBox *row, std::size_t i, const collection_test &t)
  {
    const auto bound = bind_rows (*this);
    auto *stars = drawing_area (
        _ ("range rating"), toolbar ? 119 : 147, 25,
        [t] (const paint_context &ctx)
          {
            auto *cr = ctx.cr;
            auto lo = fact_number (t.value).value_or (-1),
                 hi = t.op == comparison::between
                          ? fact_number (t.upper).value_or (5)
                      : t.value.empty () ? 5
                                         : lo;
            for (int k = -1; k <= 5; ++k)
              {
                const double x = (k + 1.5) * ctx.width / 7,
                             y = ctx.height * .5;
                if (k >= lo && k <= hi)
                  {
                    cairo_set_source_rgba (cr, .9, .9, .9, .13);
                    cairo_rectangle (cr, x - ctx.width / 14., 0,
                                     ctx.width / 7., ctx.height);
                    cairo_fill (cr);
                  }
                gdk_cairo_set_source_rgba (cr, &ctx.color);
                cairo_set_line_width (cr, 1.2);
                if (k < 0)
                  {
                    cairo_arc (cr, x, y, 7, 0, 2 * G_PI);
                    cairo_move_to (cr, x - 4, y - 4);
                    cairo_line_to (cr, x + 4, y + 4);
                    cairo_move_to (cr, x - 4, y + 4);
                    cairo_line_to (cr, x + 4, y - 4);
                  }
                else
                  {
                    for (int j = 0; j < 10; ++j)
                      {
                        double a = j * G_PI / 5, r = j % 2 ? 3.5 : 8;
                        cairo_line_to (cr, x + std::sin (a) * r,
                                       y - std::cos (a) * r);
                      }
                    cairo_close_path (cr);
                    if (!k)
                      {
                        cairo_move_to (cr, x - 8, y);
                        cairo_line_to (cr, x + 8, y);
                      }
                  }
                cairo_stroke (cr);
              }
          });
    gtk_box_append (row, stars);
    auto set = [bound, i] (int a, int b)
      {
        if (auto self = bound ())
          self->edit (i, { property::rating_range,
                           a == b ? comparison::equal : comparison::between,
                           std::to_string (std::min (a, b)),
                           std::to_string (std::max (a, b)) });
      };
    bind_input (stars,
                { .drag =
                      [set, stars, first = 0] (drag_phase phase,
                                               pointer_sample p) mutable
                    {
                      const int k = std::clamp (
                          int (7 * p.x / gtk_widget_get_width (stars)) - 1, -1,
                          5);
                      if (phase == drag_phase::begin)
                        first = k;
                      if (phase == drag_phase::end)
                        set (first, k);
                    },
                  .double_click =
                      [bound, i] (pointer_sample)
                    {
                      if (auto self = bound ())
                        self->edit (i, { property::rating_range });
                    } });
  }

  void
  control (GtkBox *row, std::size_t i, const collection_test &t)
  {
    const auto bound = bind_rows (*this);
    if (t.property == property::color)
      return colors (row, i, t);
    if (t.property == property::rating_range)
      return rating (row, i, t);
    if (t.property == property::order)
      {
        auto *drop = bauhaus::chooser (
            "",
            { { 0, _ ("all images") },
              { 1, _ ("custom") },
              { 2, _ ("v5.0") },
              { 3, _ ("none") } },
            t.op == comparison::missing ? 3
            : t.value.empty ()          ? 0
            : t.value == "custom"       ? 1
                                        : 2,
            [bound, i] (int choice)
              {
                if (auto self = bound ())
                  self->edit (i, { property::order,
                                   choice == 3 ? comparison::missing
                                               : comparison::equal,
                                   choice == 1   ? "custom"
                                   : choice == 2 ? "v5.0"
                                                 : "" });
              });
        gtk_widget_set_hexpand (drop, true);
        gtk_box_append (row, drop);
        return;
      }
    const bool search = t.property == property::search;
    auto *entry = search ? gtk_search_entry_new () : gtk_entry_new ();
    if (search)
      {
        searches[i] = GTK_EDITABLE (entry);
        gtk_search_entry_set_placeholder_text (GTK_SEARCH_ENTRY (entry),
                                               _ ("search"));
        gtk_search_entry_set_search_delay (GTK_SEARCH_ENTRY (entry), 350);
        gtk::on (entry, "stop-search", [] (GtkSearchEntry *entry)
                   { gtk_editable_set_text (GTK_EDITABLE (entry), ""); });
      }
    else
      gtk_entry_set_placeholder_text (GTK_ENTRY (entry), caption (t).c_str ());
    gtk_editable_set_width_chars (GTK_EDITABLE (entry), 7);
    gtk_editable_set_text (GTK_EDITABLE (entry), rule_text (t).c_str ());
    gtk_widget_set_hexpand (entry, true);
    gtk_box_append (row, entry);
    auto apply = [bound, i, t, entry]
      {
        if (auto self = bound ())
          {
            const auto &current = self->state->current ();
            auto next = parse_rule (
                t.property, gtk_editable_get_text (GTK_EDITABLE (entry)),
                t.key);
            if (i < current.filters.size ()
                && std::get<collection_test> (current.filters[i].condition)
                       != next)
              self->edit (i, std::move (next));
          }
      };
    gtk::on (entry, "activate", apply);
    if (search)
      gtk::on (entry, "search-changed", apply);
  }

  void
  update ()
  {
    const auto &browse = state->owner.browse ();
    auto q = browse.filter ();
    if (shown && shown->filters.size () == q.filters.size ())
      for (const auto &[i, entry] : searches)
        if (auto *test
            = std::get_if<collection_test> (&q.filters[i].condition);
            test && test->property == property::search)
          {
            auto &before
                = std::get<collection_test> (shown->filters.at (i).condition);
            if (before != *test)
              {
                before = *test;
                if (rule_text (*test) != gtk_editable_get_text (entry))
                  gtk_editable_set_text (entry, rule_text (*test).c_str ());
              }
          }
    if (!shown || shown->filters != q.filters || shown->sort != q.sort
        || shown->then != q.then || shown->descending != q.descending)
      {
        ++version;
        const auto bound = bind_rows (*this);
        shown = q;
        searches.clear ();
        clear (box);
        if (toolbar)
          {
            auto *pref = _icon (_ ("filter preferences"),
                                [] (const paint_context &ctx)
                                  {
                                    auto *cr = ctx.cr;
                                    cairo_set_line_width (cr, 1.2);
                                    cairo_move_to (cr, 1, 1);
                                    cairo_line_to (cr, 15, 1);
                                    cairo_line_to (cr, 10, 8);
                                    cairo_line_to (cr, 10, 15);
                                    cairo_line_to (cr, 6, 13);
                                    cairo_line_to (cr, 6, 8);
                                    cairo_close_path (cr);
                                    cairo_stroke (cr);
                                  });
            gtk_box_append (box, pref);
            gtk::on (pref, "clicked",
                     [bound, pref]
                       {
                         if (auto self = bound ())
                           self->state->owner.panels ().menu ("filter", pref);
                       });
            gtk_box_append (box, gtk_label_new (_ ("filter")));
          }
        for (std::size_t i = 0; i < q.filters.size (); ++i)
          {
            const auto &rule = q.filters[i];
            auto *test = std::get_if<collection_test> (&rule.condition);
            if (!test || (toolbar && !rule.pinned))
              continue;
            auto *group = box;
            if (!toolbar)
              {
                group = GTK_BOX (gtk_box_new (GTK_ORIENTATION_VERTICAL, 0));
                gtk_widget_add_css_class (GTK_WIDGET (group),
                                          "collection-filter");
                gtk_box_append (box, GTK_WIDGET (group));
                auto *heading = line (group);
                auto *mode = bauhaus::chooser (
                    "",
                    { { 0, _ ("and") },
                      { 1, _ ("or") },
                      { 2, _ ("and not") } },
                    int (rule.mode),
                    [bound, i] (int id)
                      {
                        if (auto self = bound ())
                          {
                            auto q = self->state->current ();
                            q.filters.at (i).mode = rule_join (id);
                            self->state->apply (std::move (q));
                          }
                      });
                bauhaus::mute_scrolling (mode);
                gtk_widget_set_sensitive (mode, i != 0);
                gtk_box_append (heading, mode);
                auto *label = gtk_label_new (caption (*test).c_str ());
                gtk_label_set_ellipsize (GTK_LABEL (label),
                                         PANGO_ELLIPSIZE_END);
                gtk_widget_set_hexpand (label, true);
                gtk_box_append (heading, label);
                auto action = [bound, i] (int kind)
                  {
                    if (auto self = bound ())
                      {
                        auto q = self->state->current ();
                        auto &r = q.filters.at (i);
                        if (kind == 0)
                          {
                            q.filters.erase (q.filters.begin () + i);
                            if (!q.filters.empty ())
                              q.filters.front ().mode = rule_join::intersect;
                          }
                        else if (kind == 1)
                          {
                            r.pinned = !r.pinned;
                            r.disabled = false;
                          }
                        else
                          r.disabled = !r.disabled;
                        self->state->apply (std::move (q));
                      }
                  };
                const auto tool = [&] (const char *label, const char *icon,
                                       int kind, bool active)
                  {
                    auto *button = gtk_button_new_from_icon_name (icon);
                    gtk_widget_add_css_class (button, "flat");
                    gtk_widget_set_tooltip_text (button, label);
                    gtk_widget_set_opacity (button, active ? 1 : .5);
                    gtk_widget_set_sensitive (button,
                                              kind == 1 || !rule.pinned);
                    gtk_box_append (heading, button);
                    gtk::on (button, "clicked",
                             [action, kind] { action (kind); });
                  };
                tool (_ ("remove this rule"), "window-close-symbolic", 0,
                      true);
                tool (_ ("pin this rule to the top toolbar"),
                      "view-pin-symbolic", 1, rule.pinned);
                tool (_ ("enable or disable this rule"),
                      "system-shutdown-symbolic", 2, !rule.disabled);
              }
            auto *row = line (group);
            gtk_widget_set_sensitive (GTK_WIDGET (row), !rule.disabled);
            if (!toolbar
                && (test->property == property::color
                    || test->property == property::rating_range))
              gtk_widget_set_halign (GTK_WIDGET (row), GTK_ALIGN_CENTER);
            control (row, i, *test);
            if (toolbar)
              gtk_widget_set_valign (GTK_WIDGET (row), GTK_ALIGN_CENTER);
          }
        if (!toolbar)
          {
            auto *buttons = line (box);
            auto *add = gtk_button_new_with_label (_ ("new rule"));
            gtk_widget_set_hexpand (add, true);
            gtk_widget_set_sensitive (add, q.filters.size () < 10);
            gtk_box_append (buttons, add);
            gtk::on (
                add, "clicked",
                [bound, add]
                  {
                    std::vector<menu_action> menu;
                    for (auto option : properties ())
                      {
                        if (option.id > int (property::dimensions))
                          continue;
                        menu.push_back (
                            { option.label, [bound, p = property (option.id)]
                                {
                                  if (auto self = bound ())
                                    {
                                      auto q = self->state->current ();
                                      q.filters.push_back ({ collection_test{
                                          p,
                                          comparison::equal,
                                          {},
                                          {},
                                          p == property::metadata ? "title"
                                                                  : "" } });
                                      self->state->apply (std::move (q));
                                    }
                                } });
                      }
                    popup_menu (add, std::move (menu));
                  });
            button (buttons, _ ("history"),
                    [bound]
                      {
                        if (auto self = bound ())
                          self->state->history (GTK_WIDGET (self->box),
                                                history_part::filters);
                      });
          }
        sort (line (box), 0);
        if (toolbar)
          {
            count = gtk_label_new (nullptr);
            gtk_label_set_ellipsize (GTK_LABEL (count),
                                     PANGO_ELLIPSIZE_MIDDLE);
            gtk_box_append (box, count);
          }
        else
          {
            for (std::size_t i = 0; i < q.then.size (); ++i)
              sort (line (box), i + 1);
            auto *buttons = line (box);
            auto *add
                = button (buttons, _ ("new sort"),
                          [bound]
                            {
                              if (auto self = bound ())
                                {
                                  auto q = self->state->current ();
                                  q.then.push_back ({ browse_sort::filename });
                                  self->state->apply (std::move (q));
                                }
                            });
            gtk_widget_set_hexpand (add, true);
            gtk_widget_set_sensitive (add, q.then.size () < 9);
            button (buttons, _ ("history"),
                    [bound]
                      {
                        if (auto self = bound ())
                          self->state->history (GTK_WIDGET (self->box),
                                                history_part::sort);
                      });
          }
      }
    if (count)
      gtk_label_set_text (
          GTK_LABEL (count),
          std::format ("{} / {}", browse.selection ().size (), browse.size ())
              .c_str ());
  }
};

constexpr std::string_view filters_only = "filters-only ";
constexpr std::string_view filters_and_sort = "filters-and-sort ";

panel_presets
_presets (const std::shared_ptr<controller> &state)
{
  using enum property;
  browse_query initial{
    .sort = browse_sort::capture_time,
    .filters
    = { { collection_test{ rating_range }, rule_join::intersect, false, true },
        { collection_test{ color }, rule_join::intersect, false, true },
        { collection_test{ search }, rule_join::intersect, false, true } }
  };
  std::map<std::string, std::string> builtins{
    { _ ("initial setting"), encode_collection (initial) }
  };
  const auto add = [&] (const char *name, property field, const char *value,
                        std::optional<browse_sort> sort = {})
    {
      const browse_query q{ .sort = sort.value_or (browse_sort::id),
                            .filters = { { parse_rule (field, value) } } };
      builtins.emplace (name,
                        std::string (sort ? filters_and_sort : filters_only)
                            + encode_collection (q));
    };
  add (_ ("square"), aspect_ratio, "[1;1]");
  add (_ ("landscape"), aspect_ratio, ">=1.01");
  add (_ ("portrait"), aspect_ratio, "<=0.99");
  constexpr auto last_day = "[-0000:00:01 00:00:00;now]";
  constexpr auto last_month = "[-0000:00:30 00:00:00;now]";
  add (_ ("imported: last 24h"), imported, last_day, browse_sort::imported);
  add (_ ("imported: last 30 days"), imported, last_month,
       browse_sort::imported);
  add (_ ("taken: last 24h"), time, last_day, browse_sort::capture_time);
  add (_ ("taken: last 30 days"), time, last_month, browse_sort::capture_time);
  return { .kind = "filtering",
           .capture =
               [state]
             {
               const auto &q = state->current ();
               return encode_collection ({ .sort = q.sort,
                                           .descending = q.descending,
                                           .filters = q.filters,
                                           .then = q.then,
                                           .seed = q.seed,
                                           .previous = q.previous });
             },
           .apply =
               [state] (const std::string &value)
             {
               std::string_view text = value;
               const bool keep_sort = text.starts_with (filters_only);
               const bool keep_pins
                   = keep_sort || text.starts_with (filters_and_sort);
               if (keep_pins)
                 text.remove_prefix (
                     (keep_sort ? filters_only : filters_and_sort).size ());
               auto preset = decode_collection (text);
               auto q = state->current ();
               if (keep_pins)
                 {
                   if (preset.filters.size () != 1
                       || !std::holds_alternative<collection_test> (
                           preset.filters.front ().condition))
                     throw std::invalid_argument ("invalid filter preset");
                   reset_filters (q, std::get<collection_test> (std::move (
                                         preset.filters.front ().condition)));
                 }
               else
                 q.filters = std::move (preset.filters);
               if (!keep_sort)
                 {
                   q.sort = preset.sort;
                   q.descending = preset.descending;
                   q.then = std::move (preset.then);
                   q.seed = preset.seed;
                   q.previous = preset.previous;
                 }
               state->apply (std::move (q));
             },
           .builtins = std::move (builtins) };
}
}

std::string
sort_name (browse_sort key)
{
  return _ (sort_names.at (int (key)));
}

void
toggle_color (desk &d, int color, bool exclude)
{
  auto s = session (d);
  auto q = s->current ();
  for (std::size_t i = 0; i < q.filters.size (); ++i)
    if (auto *test = std::get_if<collection_test> (&q.filters[i].condition);
        test && test->property == property::color)
      return _change_color (*s, i, color, exclude);
}

panel_instance
filters (desk &d, bool toolbar)
{
  auto f = std::make_shared<filtering> (d, toolbar);
  return { GTK_WIDGET (f->box), f, [view = f.get ()] { view->update (); },
           [state = f->state]
             {
               auto q = state->current ();
               reset_filters (q);
               q.sort = browse_sort::filename;
               q.then.clear ();
               q.previous.reset ();
               q.descending = false;
               state->apply (std::move (q));
             },
           _presets (f->state) };
}
}
