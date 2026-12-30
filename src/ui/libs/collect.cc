/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ui/libs/collect.hpp"
#include "ui/gui/metadata_tags.hpp"
#include "ui/gui/preferences.hpp"
#include "ui/gui/preferences_dialogs.hpp"
#include <algorithm>
#include <format>
#include <glib/gi18n.h>
#include <ranges>

namespace dt::collections
{
namespace
{
const setting<bool> single{
  "plugins/lighttable/collect", "single-click",
  N_ ("use single-click in the collections module")
};

enum roll_order
{
  import_time,
  folder_name,
  display_name
};
const setting<int> filmroll_order{
  "plugins/collect",
  "filmroll_sort",
  N_ ("sort film rolls by"),
  import_time,
  import_time,
  display_name,
  { { import_time, N_ ("import time"), "import time" },
    { folder_name, N_ ("folder name"), "folder name" },
    { display_name, N_ ("display name"), "display name" } }
};

const setting<bool> uncategorized_hidden{
  "plugins/lighttable/tagging", "no_uncategorized",
  N_ ("do not set the 'uncategorized' entry for tags")
};
const setting<int> tag_case{ "plugins/lighttable/tagging",
                             "case_sensitivity",
                             N_ ("tags case sensitivity"),
                             0,
                             0,
                             1,
                             { { 0, N_ ("insensitive"), "insensitive" },
                               { 1, N_ ("sensitive"), "sensitive" } } };

std::string
_tag_case (const settings_store &settings)
{
  return std::string (tag_case.choices.at (settings.get (tag_case)).key);
}

void
_set_tag_case (std::vector<collection_rule> &rules, const std::string &mode)
{
  for (auto &rule : rules)
    if (auto *test = std::get_if<collection_test> (&rule.condition))
      {
        if (test->property == property::tag)
          test->key = mode;
      }
    else
      _set_tag_case (std::get<std::vector<collection_rule>> (rule.condition),
                     mode);
}

constexpr std::array names{ N_ ("film roll"),
                            N_ ("folder"),
                            N_ ("filename"),
                            N_ ("camera"),
                            N_ ("lens"),
                            N_ ("aperture"),
                            N_ ("exposure"),
                            N_ ("focal length"),
                            N_ ("ISO"),
                            N_ ("capture date"),
                            N_ ("capture time"),
                            N_ ("import time"),
                            N_ ("modification time"),
                            N_ ("export time"),
                            N_ ("print time"),
                            N_ ("geotagging"),
                            N_ ("aspect ratio"),
                            N_ ("tag"),
                            N_ ("color label"),
                            N_ ("metadata"),
                            N_ ("grouping"),
                            N_ ("local copy"),
                            N_ ("history"),
                            N_ ("module"),
                            N_ ("module order"),
                            N_ ("range rating"),
                            N_ ("search"),
                            N_ ("rating"),
                            N_ ("white balance"),
                            N_ ("flash"),
                            N_ ("exposure program"),
                            N_ ("metering mode"),
                            N_ ("group"),
                            N_ ("exposure bias"),
                            N_ ("duplicates"),
                            N_ ("capture month"),
                            N_ ("image dimensions") };
constexpr std::array keys{ N_ ("title"),       N_ ("description"),
                           N_ ("creator"),     N_ ("publisher"),
                           N_ ("rights"),      N_ ("artist"),
                           N_ ("copyright"),   N_ ("notes"),
                           N_ ("version_name") };

int
_choice (const collection_test &test)
{
  if (test.property != property::metadata)
    return int (test.property);
  const auto it = std::ranges::find (keys, test.key);
  return it == keys.end () ? int (property::metadata)
                           : int (names.size () + (it - keys.begin ()));
}

std::string
_display (property p, const std::string &value, int levels)
{
  if (value.empty ())
    return p == property::tag ? _ ("not tagged") : _ ("not defined");
  if (p == property::film_roll)
    return roll_name (value, levels);
  if (p == property::color)
    {
      constexpr std::array labels{ N_ ("red"), N_ ("yellow"), N_ ("green"),
                                   N_ ("blue"), N_ ("purple") };
      return _ (labels.at (std::stoi (value)));
    }
  if (p == property::module)
    if (const auto *spec = find_operation (value))
      return _ (spec->label);
  return value;
}
}

std::string
roll_name (const std::string &path, int levels)
{
  auto start = path.size ();
  for (int i = 0; i < levels; ++i)
    {
      const auto separator = path.rfind ('/', start - 1);
      if (separator == path.npos || separator == 0)
        return path;
      start = separator;
    }
  return path.substr (start + 1);
}

std::vector<bauhaus::option>
properties ()
{
  std::vector<bauhaus::option> result;
  for (int i = 0; i < int (names.size ()); ++i)
    result.push_back ({ i, _ (names[i]) });
  for (int i = 0; i < int (keys.size ()); ++i)
    result.push_back ({ int (names.size ()) + i, _ (keys[i]) });
  return result;
}

std::string
caption (const collection_test &test)
{
  return test.property == property::metadata && !test.key.empty ()
             ? test.key
             : _ (names.at (int (test.property)));
}

GtkWidget *
button (GtkBox *box, const char *text, std::function<void ()> run)
{
  auto *widget = gtk_button_new_with_label (text);
  gtk_widget_set_focus_on_click (widget, false);
  gtk_box_append (box, widget);
  gtk::on (widget, "clicked", [run = std::move (run)] { run (); });
  return widget;
}

GtkBox *
line (GtkBox *parent)
{
  auto *box = gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 3);
  gtk_box_append (parent, box);
  return GTK_BOX (box);
}

void
clear (GtkBox *box)
{
  while (auto *child = gtk_widget_get_first_child (GTK_WIDGET (box)))
    gtk_box_remove (box, child);
}

browse_query
defaults ()
{
  using enum property;
  return { .sort = browse_sort::filename,
           .rules
           = { { collection_test{ film_roll, comparison::pattern, "%" } } },
           .filters
           = { { collection_test{ order }, rule_join::intersect, false, true },
               { collection_test{ color }, rule_join::intersect, false, true },
               { collection_test{ rating_range }, rule_join::intersect, false,
                 true } } };
}

controller::controller (desk &d) : owner (d)
{
  d.browse ().use_edits (decode_edit);
  g_autofree auto *key
      = g_uri_escape_string (d.store ().file ().c_str (), "/", true);
  catalog_key = key;
}

std::shared_ptr<controller>
session (desk &d)
{
  using weak = std::weak_ptr<controller>;
  if (auto *service = gtk::attached<weak> (d.window ()))
    if (auto current = service->lock ())
      return current;
  auto current = std::make_shared<controller> (d);
  gtk::attach<weak> (d.window (), current);
  return current;
}

const browse_query &
controller::current () const
{
  const auto &browse = owner.browse ();
  return loading && revision == browse.query_revision ()
             ? requested.queries[requested.order.back ()]
             : browse.filter ();
}

void
controller::toggle (bool browse_query::*field)
{
  auto next = current ();
  next.*field = !(next.*field);
  apply (std::move (next),
         loading && revision == owner.browse ().query_revision ()
             ? target
             : std::nullopt);
}

void
controller::apply (browse_query next, std::optional<version_id> anchor,
                   bool navigating)
{
  if (!navigating)
    forward.clear ();
  if (next.rules != current ().rules)
    ++navigation_revision;
  following_drop.reset ();
  visits route{ .queries = {}, .order = { 0 } };
  route.queries.push_back (std::move (next));
  request (std::move (route), anchor);
}

void
controller::follow_rolls (std::span<const std::filesystem::path> rolls,
                          GtkWidget *surface, bool deselect)
{
  auto next = current ();
  const auto rule = [] (const std::filesystem::path &roll)
    {
      return std::vector<collection_rule>{ { collection_test{
          property::film_roll, comparison::equal, roll.string () } } };
    };
  const auto first = std::ranges::find_if (
      rolls, [&] (const auto &roll) { return next.rules != rule (roll); });
  if (first == rolls.end ())
    {
      if (deselect)
        owner.browse ().clear_selection ();
      return;
    }

  visits route;
  std::map<std::filesystem::path, std::size_t> index;
  const auto add = [&] (const std::filesystem::path &roll)
    {
      const auto [entry, inserted]
          = index.try_emplace (roll, route.queries.size ());
      if (inserted)
        {
          next.rules = rule (roll);
          route.queries.push_back (next);
        }
      route.order.push_back (entry->second);
    };
  add (*first);
  const auto second = std::find_if (first, rolls.end (), [&] (const auto &roll)
                                      { return roll != *first; });
  if (second != rolls.end ())
    {
      // two exact rolls erase initial selection and focus. recent retains
      // only the last visit to each roll after that
      add (*second);
      std::set<std::filesystem::path> seen;
      for (const auto &roll :
           std::span (second + 1, rolls.end ()) | std::views::reverse)
        if (seen.insert (roll).second)
          add (roll);
      std::reverse (route.order.begin () + 2, route.order.end ());
    }
  ++navigation_revision;
  following_drop.emplace (surface, deselect);
  request (std::move (route), {});
}

void
controller::request (visits next, std::optional<version_id> anchor)
{
  if (loading)
    loading->cancel ();
  requested = std::move (next);
  target = anchor;
  revision = owner.browse ().query_revision ();
  loading = owner.workers ().submit (
      [file = owner.store ().file (),
       queries = requested.queries] (std::stop_token stop)
        {
          auto db = catalog_store::read_only (file);
          std::vector<std::vector<browse_row>> rows;
          rows.reserve (queries.size ());
          for (const auto &query : queries)
            {
              check_canceled (stop);
              rows.push_back (collect (db, query, decode_edit));
            }
          return rows;
        },
      ready.remote ());
}

void
controller::publish ()
{
  auto done = take_finished (loading);
  if (!done)
    return;
  const auto drop = std::exchange (following_drop, {});
  auto rows = done->get ();
  if (revision != owner.browse ().query_revision ())
    return;
  if (drop)
    {
      if (!drop->surface || !gtk_widget_get_mapped (drop->surface.get ()))
        {
          request ({ { owner.browse ().filter () }, { 0 } }, {});
          return;
        }
      forward.clear ();
      if (drop->deselect)
        owner.browse ().clear_selection ();
    }
  std::vector<std::size_t> remaining (rows.size ());
  for (const auto i : requested.order)
    ++remaining[i];
  for (auto step = requested.order.begin (); step != requested.order.end ();
       ++step)
    {
      const auto i = *step;
      const auto before = owner.browse ().filter ();
      const auto &next = requested.queries[i];
      auto projected = --remaining[i] ? rows[i] : std::move (rows[i]);
      if (std::next (step) == requested.order.end ())
        owner.filter (next, std::move (projected), target);
      else
        owner.browse ().accept (next, std::move (projected));
      if (before != next)
        remember (before);
    }
}

static bool
_uses_edit (const collection_rule &rule)
{
  if (rule.disabled)
    return false;
  if (auto *t = std::get_if<collection_test> (&rule.condition))
    return (t->property == property::changed
            || t->property == property::history
            || t->property == property::module
            || t->property == property::order)
           && (!t->value.empty () || t->op == comparison::missing
               || t->op == comparison::present);
  return std::ranges::any_of (
      std::get<std::vector<collection_rule>> (rule.condition), _uses_edit);
}

bool
controller::refresh (bool saved)
{
  if (loading && revision == owner.browse ().query_revision ())
    request (requested, target);
  else
    {
      if (!saved || owner.editor ())
        return false;
      const auto &q = owner.browse ().filter ();
      if (q.sort == browse_sort::changed
          || (q.previous && q.previous->key == browse_sort::changed)
          || std::ranges::find (q.then, browse_sort::changed, &sort_key::key)
                 != q.then.end ()
          || std::ranges::any_of (q.rules, _uses_edit)
          || std::ranges::any_of (q.filters, _uses_edit))
        apply (q, {}, true);
    }
  return true;
}

namespace
{
struct list_preferences
{
  bool millis = false, hide_uncategorized = false;
  int levels = 1, order = import_time;
  std::string matching;
  bool operator== (const list_preferences &) const = default;
};

struct collection_values
{
  collection_counts counts;
  std::vector<std::string> ordered_rolls;
};

collection_values
_values (catalog_store &db, browse_query q, const collection_test &test,
         const list_preferences &prefs)
{
  if (test.property != property::film_roll || prefs.order != import_time)
    return { count_values (db, q, test.property,
                           test.property == property::tag ? prefs.matching
                                                          : test.key),
             {} };
  q.sort = browse_sort::imported;
  q.descending = false;
  q.then = { { browse_sort::id } };
  q.previous.reset ();
  collection_values result;
  for (const auto &row : collect (db, q, decode_edit))
    {
      auto path = row.path.parent_path ().string ();
      auto [entry, first] = result.counts.try_emplace (path, 0);
      ++entry->second;
      if (first)
        result.ordered_rolls.push_back (std::move (path));
    }
  return result;
}

struct panel : std::enable_shared_from_this<panel>
{
  std::shared_ptr<controller> state;
  desk &owner;
  GtkBox *box = GTK_BOX (gtk_box_new (GTK_ORIENTATION_VERTICAL, 4));
  GtkBox *fields = GTK_BOX (gtk_box_new (GTK_ORIENTATION_VERTICAL, 2));
  GtkListBox *list = GTK_LIST_BOX (gtk_list_box_new ());
  GtkWidget *back = nullptr, *next = nullptr;
  std::optional<job<collection_values>> pending;
  gtk::wakeup ready{ [this] { show (); } };
  std::uint64_t generation = 0;
  std::size_t active = 0;
  std::optional<std::size_t> focus;
  std::uint64_t version = 0, list_version = 0;
  browse_query
  query () const
  {
    auto q = state->current ();
    if (q.rules.empty ())
      q.rules = defaults ().rules;
    return q;
  }
  bool
  bound () const
  {
    return query ().rules == shown.rules;
  }
  std::string pivot;
  browse_query shown;
  list_preferences prefs;
  bool collapsed_uncategorized = false;
  std::set<std::string> collapsed;
  collection_values values;
  explicit panel (desk &d) : state (session (d)), owner (d)
  {
    gtk_widget_set_margin_start (GTK_WIDGET (box), 10);
    gtk_widget_set_margin_end (GTK_WIDGET (box), 10);
    gtk_widget_set_margin_top (GTK_WIDGET (box), 5);
    gtk_widget_set_margin_bottom (GTK_WIDGET (box), 5);
    gtk_widget_add_css_class (GTK_WIDGET (list), "collection-list");
    gtk_box_append (box, GTK_WIDGET (fields));
    auto *scroll = gtk_scrolled_window_new ();
    gtk_scrolled_window_set_policy (GTK_SCROLLED_WINDOW (scroll),
                                    GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
    gtk_scrolled_window_set_child (GTK_SCROLLED_WINDOW (scroll),
                                   GTK_WIDGET (list));
    gtk_widget_set_size_request (scroll, -1, 208);
    gtk_box_append (box, scroll);
  }

  void
  setup ()
  {
    const auto weak = weak_from_this ();
    auto *buttons = line (box);
    back = button (buttons, "<",
                   [weak]
                     {
                       if (auto self = weak.lock ())
                         self->state->go (0);
                     });
    next = button (buttons, ">",
                   [weak]
                     {
                       if (auto self = weak.lock ())
                         self->state->go (0, true);
                     });
    auto *history
        = button (buttons, _ ("history"),
                  [weak]
                    {
                      if (auto self = weak.lock ())
                        self->state->history (GTK_WIDGET (self->box));
                    });
    for (auto *w : { back, next, history })
      gtk_widget_set_hexpand (w, true);
    gtk_list_box_set_activate_on_single_click (list, false);
  }

  collection_test
  test () const
  {
    return std::get<collection_test> (shown.rules.at (active).condition);
  }
  void
  load (std::size_t index)
  {
    if (active != index)
      pivot.clear ();
    active = index;
    ++list_version;
    gtk_list_box_remove_all (list);
    auto t = test ();
    auto q = shown;
    if (q.rules[index].mode != rule_join::unite)
      q.rules.erase (q.rules.begin () + index);
    q.filters.clear ();
    if (pending)
      pending->cancel ();
    pending = owner.workers ().submit (
        [file = owner.store ().file (), q = std::move (q), t,
         preferences = prefs] (std::stop_token stop)
          {
            check_canceled (stop);
            auto db = catalog_store::read_only (file);
            return _values (db, q, t, preferences);
          },
        ready.remote ());
  }
  void
  show ()
  {
    auto done = take_finished (pending);
    if (!done || generation != owner.browse ().generation ())
      return;
    values = done->get ();
    render ();
  }

  void
  choose (const std::string &path, bool parent, GdkModifierType mods)
  {
    auto q = query ();
    auto t = test ();
    const auto p = t.property;
    const bool shift = mods & GDK_SHIFT_MASK, ctrl = mods & GDK_CONTROL_MASK;
    if (ctrl && shift && (p == property::folder || p == property::film_roll))
      t.property
          = p == property::folder ? property::film_roll : property::folder;
    t.op = path.empty () ? comparison::missing : comparison::equal;
    t.value = path;
    t.upper.clear ();
    if (p == property::tag)
      t.key = prefs.matching;
    if (parent
        && (p == property::folder || p == property::tag
            || p == property::geotagging))
      t.op = ctrl    ? comparison::descendants
             : shift ? comparison::equal
                     : comparison::subtree;
    else if (shift && !pivot.empty ()
             && (p == property::day
                 || (p >= property::aperture && p <= property::printed)
                 || p == property::rating || p == property::aspect_ratio))
      {
        t.op = comparison::between;
        t.upper = pivot;
        if (fact_number (path) && fact_number (pivot)
                ? fact_number (path) > fact_number (pivot)
                : path > pivot)
          std::swap (t.upper, t.value);
      }
    else
      pivot = path;
    q.rules[active].condition = t;
    state->apply (std::move (q));
  }

  void
  render ()
  {
    gtk_list_box_remove_all (list);
    const auto t = test ();
    const auto p = t.property;
    const bool date = p >= property::day && p <= property::printed;
    const char separator = p == property::folder ? '/'
                           : p == property::tag || p == property::geotagging
                               ? '|'
                           : date ? ':'
                                  : 0;
    collection_counts nodes;
    std::set<std::string> parents;
    for (auto [text, count] : values.counts)
      {
        auto path = (date && !prefs.millis && text.size () > 19)
                        ? text.substr (0, 19)
                        : text;
        nodes[path] += count;
        if (separator)
          for (auto end = path.find (separator, 1); end != path.npos;
               end = path.find (separator, end + 1))
            {
              auto prefix = path.substr (0, end);
              parents.insert (prefix);
              nodes[prefix] += count;
            }
      }
    const auto bound = [panel = bind_rows (*this), version = ++list_version]
      {
        auto self = panel ();
        return self && self->list_version == version ? self : nullptr;
      };
    const auto make_row = [&] (const std::string &path, bool uncategorized)
      {
        if (separator
            && std::ranges::any_of (
                collapsed, [&] (const auto &parent)
                  { return path.starts_with (parent + separator); }))
          return;
        auto *box = GTK_BOX (gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 2));
        const auto depth
            = separator ? std::ranges::count (path, separator) : 0;
        gtk_widget_set_margin_start (GTK_WIDGET (box),
                                     (int (depth) + int (uncategorized)) * 10);
        const bool parent = parents.contains (path);
        if (parent)
          button (box, collapsed.contains (path) ? ">" : "v",
                  [bound, path]
                    {
                      if (auto self = bound ())
                        {
                          if (!self->collapsed.erase (path))
                            self->collapsed.insert (path);
                          self->render ();
                        }
                    });
        auto label = _display (p, path, prefs.levels);
        if (depth && !date)
          label = path.substr (path.rfind (separator) + 1);
        auto *text = gtk_label_new (
            std::format ("{} ({})", label, nodes.at (path)).c_str ());
        gtk_label_set_xalign (GTK_LABEL (text), 0);
        gtk_label_set_ellipsize (GTK_LABEL (text), PANGO_ELLIPSIZE_MIDDLE);
        gtk_widget_set_hexpand (text, true);
        gtk_box_append (box, text);
        gtk_list_box_append (list, GTK_WIDGET (box));
        auto *row = gtk_widget_get_parent (GTK_WIDGET (box));
        gtk_widget_set_tooltip_text (row, path.c_str ());
        if (path == t.value
            || (p == property::tag && prefs.matching == "insensitive"
                && g_ascii_strcasecmp (path.c_str (), t.value.c_str ()) == 0))
          gtk_list_box_select_row (list, GTK_LIST_BOX_ROW (row));
        auto select = [bound, path, parent] (pointer_sample point)
          {
            if (auto self = bound ())
              self->choose (path, parent, point.modifiers);
          };
        const auto once = [bound]
          {
            auto self = bound ();
            return self && self->owner.settings ().get (single);
          };
        bind_input (
            row,
            { .secondary =
                  [bound, path, row, p] (pointer_sample)
                {
                  if (auto self = bound ();
                      self
                      && (p == property::film_roll || p == property::folder))
                    film_menu (self->owner, row, path, p == property::folder);
                },
              .key =
                  [select] (guint key, GdkModifierType mods)
                {
                  if (key != GDK_KEY_Return)
                    return false;
                  select ({ .x = 0, .y = 0, .modifiers = mods });
                  return true;
                },
              .double_click =
                  [select, once] (pointer_sample point)
                {
                  if (!once ())
                    select (point);
                },
              .press =
                  [select, once] (pointer_sample point)
                {
                  if (once ())
                    select (point);
                  return false;
                } });
      };

    auto paths = values.ordered_rolls;
    if (paths.empty ())
      for (const auto &[path, count] : nodes)
        paths.push_back (path);
    if (p == property::film_roll && prefs.order != import_time)
      std::ranges::stable_sort (
          paths,
          [&] (const std::string &a, const std::string &b)
            {
              if (prefs.order == display_name)
                return g_ascii_strcasecmp (
                           roll_name (a, prefs.levels).c_str (),
                           roll_name (b, prefs.levels).c_str ())
                       < 0;
              return g_ascii_strcasecmp (a.c_str (), b.c_str ()) < 0;
            });
    const auto loose = [&] (const std::string &path)
      {
        return p == property::tag && !prefs.hide_uncategorized
               && !path.empty () && !path.contains ('|')
               && !parents.contains (path);
      };
    bool have_group = false;
    for (const auto &path : paths)
      if (!loose (path))
        make_row (path, false);
      else if (!have_group)
        {
          have_group = true;
          auto *group = GTK_BOX (gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 2));
          button (group, collapsed_uncategorized ? ">" : "v",
                  [bound]
                    {
                      if (auto self = bound ())
                        {
                          self->collapsed_uncategorized
                              = !self->collapsed_uncategorized;
                          self->render ();
                        }
                    });
          gtk_box_append (group, gtk_label_new (_ ("uncategorized")));
          gtk_list_box_append (list, GTK_WIDGET (group));
          gtk_list_box_row_set_selectable (
              GTK_LIST_BOX_ROW (gtk_widget_get_parent (GTK_WIDGET (group))),
              false);
          if (!collapsed_uncategorized)
            for (const auto &tag : paths | std::views::filter (loose))
              make_row (tag, true);
        }
  }

  void
  menu (GtkWidget *anchor, std::size_t index)
  {
    std::vector<menu_action> actions;
    const auto bound = bind_rows (*this);
    const auto mode = [&] (const char *name, rule_join join)
      {
        actions.push_back (
            { name, [bound, index, join]
                {
                  if (auto self = bound ())
                    {
                      auto q = self->query ();
                      if (index + 1 == q.rules.size ())
                        q.rules.push_back (
                            { collection_test{ property::film_roll }, join });
                      else
                        q.rules[index + 1].mode = join;
                      self->focus = index + 1;
                      self->state->apply (std::move (q));
                    }
                } });
      };
    actions.push_back ({ _ ("clear this rule"), [bound, index]
                           {
                             if (auto self = bound ())
                               {
                                 auto q = self->query ();
                                 q.rules.erase (q.rules.begin () + index);
                                 if (q.rules.empty ())
                                   q.rules = defaults ().rules;
                                 q.rules.front ().mode = rule_join::intersect;
                                 self->state->apply (std::move (q));
                               }
                           } });
    if (index + 1 < shown.rules.size ())
      {
        mode (_ ("change to: and"), rule_join::intersect);
        mode (_ ("change to: or"), rule_join::unite);
        mode (_ ("change to: except"), rule_join::exclude);
      }
    else if (index + 1 < 10)
      {
        mode (_ ("narrow down search"), rule_join::intersect);
        mode (_ ("add more images"), rule_join::unite);
        mode (_ ("exclude images"), rule_join::exclude);
      }
    actions.push_back ({ _ ("presets"), [bound]
                           {
                             if (auto self = bound ())
                               self->owner.panels ().menu (
                                   "collect", GTK_WIDGET (self->box));
                           } });
    popup_menu (anchor, std::move (actions));
  }

  void
  update ()
  {
    const auto &browse = owner.browse ();
    gtk_widget_set_sensitive (back, !browse.history ().empty ());
    gtk_widget_set_sensitive (next, !state->forward.empty ());
    const auto &settings = owner.settings ();
    const list_preferences next{ settings.get (labels::show_milliseconds),
                                 settings.get (uncategorized_hidden),
                                 settings.get (folder_levels),
                                 settings.get (filmroll_order),
                                 _tag_case (settings) };
    if (generation == browse.generation () && prefs == next)
      return;
    generation = browse.generation ();
    prefs = next;
    auto q = browse.filter ();
    if (q.rules.empty ())
      q.rules = defaults ().rules;
    if (q.rules != shown.rules)
      {
        ++version;
        clear (fields);
        auto bound = bind_rows (*this);
        for (std::size_t i = 0; i < q.rules.size (); ++i)
          {
            const auto *t
                = std::get_if<collection_test> (&q.rules[i].condition);
            if (!t)
              continue;
            auto *row = line (fields);
            auto *drop = bauhaus::chooser (
                "", properties (), _choice (*t),
                [bound, i] (int choice)
                  {
                    if (auto self = bound ())
                      {
                        auto q = self->query ();
                        const bool meta = choice >= int (names.size ());
                        q.rules[i].condition = collection_test{
                          meta ? property::metadata : property (choice),
                          comparison::equal,
                          {},
                          {},
                          meta ? keys[choice - names.size ()]
                          : choice == int (property::metadata) ? "title"
                                                               : ""
                        };
                        self->focus = i;
                        self->pivot.clear ();
                        self->state->apply (std::move (q));
                      }
                  });
            bauhaus::mute_scrolling (drop);
            gtk_widget_set_size_request (drop, 150, -1);
            gtk_box_append (row, drop);
            auto *entry = gtk_entry_new ();
            gtk_editable_set_width_chars (GTK_EDITABLE (entry), 5);
            gtk_widget_set_hexpand (entry, true);
            gtk_editable_set_text (GTK_EDITABLE (entry),
                                   rule_text (*t).c_str ());
            gtk_editable_set_position (GTK_EDITABLE (entry), -1);
            gtk_box_append (row, entry);
            gtk::on (entry, "activate",
                     [bound, i] (GtkEntry *entry)
                       {
                         if (auto self = bound ())
                           {
                             auto q = self->query ();
                             auto &t = std::get<collection_test> (
                                 q.rules[i].condition);
                             t = parse_rule (
                                 t.property,
                                 gtk_editable_get_text (GTK_EDITABLE (entry)),
                                 t.property == property::tag
                                     ? self->prefs.matching
                                     : t.key);
                             self->focus = i;
                             self->state->apply (std::move (q));
                           }
                       });
            gtk::on (entry, "state-flags-changed",
                     [bound, i] (GtkWidget *w)
                       {
                         if (auto self = bound ();
                             self && self->active != i
                             && gtk_widget_get_state_flags (w)
                                    & GTK_STATE_FLAG_FOCUS_WITHIN)
                           self->load (i);
                       });
            auto *more = gtk_button_new_from_icon_name ("pan-down-symbolic");
            gtk::on (more, "clicked",
                     [bound, i, more]
                       {
                         if (auto self = bound ())
                           self->menu (more, i);
                       });
            gtk_box_append (row, more);
          }
      }
    shown = std::move (q);
    active = std::min (focus.value_or (active), shown.rules.size () - 1);
    focus.reset ();
    if (std::holds_alternative<collection_test> (
            shown.rules[active].condition))
      load (active);
  }
};

constexpr std::string_view rules_preset = "rules ";

panel_presets
_presets (const std::shared_ptr<controller> &state)
{
  return {
    .kind = "collections",
    .capture =
        [state]
      {
        const auto &q = state->current ();
        const auto legacy = encode_collection (q);
        for (const auto &[name, value] :
             saved_settings (state->owner.store (), "collections"))
          if (value == legacy)
            return legacy;
        return std::string (rules_preset)
               + encode_collection ({ .rules = q.rules });
      },
    .apply =
        [state] (const std::string &value)
      {
        std::string_view text = value;
        if (!text.starts_with (rules_preset))
          {
            state->apply (decode_collection (text));
            return;
          }
        auto q = state->current ();
        q.rules = decode_collection (text.substr (rules_preset.size ())).rules;
        _set_tag_case (q.rules, _tag_case (state->owner.settings ()));
        if (std::ranges::any_of (
                q.rules,
                [] (const collection_rule &rule)
                  {
                    const auto *t
                        = std::get_if<collection_test> (&rule.condition);
                    return t && t->property == property::rating;
                  }))
          for (auto &rule : q.filters)
            if (auto *t = std::get_if<collection_test> (&rule.condition))
              *t = parse_rule (t->property, "", t->key);
        state->apply (std::move (q));
      }
  };
}

void
_preferences (desk &d)
{
  files::form form (d.window (), _ ("collections settings"));
  auto save = edit_settings (form.body,
                             { &history_depth, &folder_levels, &filmroll_order,
                               &tag_case, &uncategorized_hidden, &single,
                               &labels::show_milliseconds },
                             d.settings ());
  form.accept (_ ("save"),
               [&d, save]
                 {
                   const auto &settings = d.settings ();
                   const auto previous_case = _tag_case (settings);
                   d.change_settings (save);
                   auto state = session (d);
                   state->keep_history ();
                   const auto mode = _tag_case (settings);
                   if (mode != previous_case)
                     {
                       auto q = state->current ();
                       _set_tag_case (q.rules, mode);
                       if (q != state->current ())
                         state->apply (std::move (q), d.browse ().anchor (),
                                       true);
                     }
                 });
}

panel_instance
_build (desk &d)
{
  auto p = std::make_shared<panel> (d);
  p->setup ();
  return { GTK_WIDGET (p->box), p, [view = p.get ()] { view->update (); },
           [s = p->state]
             {
               auto q = s->current ();
               q.rules = defaults ().rules;
               s->apply (std::move (q));
             },
           _presets (p->state) };
}
}
}

namespace dt::parts
{
using namespace collections;
extern const part collect{
  .panels
  = { { .name = "collect",
        .label = N_ ("collections"),
        .views = { "lighttable", "map", "print" },
        .side = panel_side::left,
        .position = 10,
        .build = _build,
        .expanded = false,
        .resettable = true,
        .help = "module-reference/utility-modules/shared/collections/",
        .preferences = _preferences },
      { .name = "filtering",
        .label = N_ ("collection filters"),
        .views = { "lighttable", "map", "print" },
        .side = panel_side::left,
        .position = 20,
        .build = [] (desk &d) { return filters (d, false); },
        .expanded = false,
        .resettable = true,
        .help
        = "module-reference/utility-modules/shared/collection-filters/" },
      { .name = "filter",
        .label = N_ ("filter"),
        .views = {},
        .side = panel_side::top_toolbar,
        .position = 0,
        .build = [] (desk &d) { return filters (d, true); },
        .heading = false },
      { .name = "timeline",
        .label = N_ ("timeline"),
        .views = { "lighttable" },
        .side = panel_side::bottom,
        .position = 1002,
        .build = timeline,
        .heading = false } },
  .actions = actions (),
  .settings = { { "collections",
                  N_ ("collections"),
                  { &single, &labels::show_milliseconds } } },
  .start =
      [] (desk &d)
    {
      auto s = session (d);
      s->restore (d.opened ().initial);
      d.on_refresh (
          [weak = std::weak_ptr (s)] (bool saved)
            {
              auto state = weak.lock ();
              return state && state->refresh (saved);
            });
      return s;
    }
};
}
