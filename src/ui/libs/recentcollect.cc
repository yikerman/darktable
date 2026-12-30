/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "catalog/catalog_source.h"
#include "ui/libs/collect.hpp"
#include <algorithm>
#include <format>
#include <glib/gi18n.h>
#include <iomanip>
#include <sstream>

namespace dt::collections
{
void
controller::go (std::size_t index, bool next)
{
  auto &browse = owner.browse ();
  if (next)
    {
      if (forward.empty ())
        return;
      auto visit = forward.back ();
      forward.pop_back ();
      apply (std::move (visit.query), visit.anchor, true);
    }
  else
    {
      while (index < browse.history ().size ()
             && std::ranges::any_of (
                 forward, [&] (const auto &item)
                   { return item.query == browse.history ()[index].query; }))
        ++index;
      if (index >= browse.history ().size ())
        return;
      forward.push_back ({ browse.filter (), browse.anchor () });
      const auto &where = browse.history ()[index];
      apply (where.query, where.anchor, true);
    }
}

namespace
{
using visit = browse_session::visit;

void
_sort (browse_query &to, const browse_query &from)
{
  to.sort = from.sort;
  to.descending = from.descending;
  to.then = from.then;
  to.previous = from.previous;
  to.seed = from.seed;
}

std::string
_label (const browse_query &q, history_part part, int levels)
{
  std::string label;
  const auto append = [&] (const std::string &value)
    {
      if (!label.empty ())
        label += " - ";
      label += value;
    };
  const auto rules = [&] (const auto &list)
    {
      for (const auto &rule : list)
        if (const auto *t = std::get_if<collection_test> (&rule.condition);
            t && !rule.disabled && !rule_text (*t).empty ())
          append (caption (*t) + " "
                  + (t->property == property::film_roll
                         ? roll_name (rule_text (*t), levels)
                         : rule_text (*t)));
    };
  if (part == history_part::collection)
    rules (q.rules);
  if (part != history_part::sort)
    rules (q.filters);
  if (part != history_part::filters)
    {
      const auto add = [&] (sort_key key)
        {
          append (std::format ("{} ({})", sort_name (key.key),
                               key.descending ? _ ("DESC") : _ ("ASC")));
        };
      add ({ q.sort, q.descending });
      for (const auto &key : q.then)
        add (key);
    }
  return label.empty () ? _ ("all images") : label;
}

std::string
_encode (std::span<const visit> visits)
{
  std::ostringstream out;
  for (const auto &v : visits)
    out << v.anchor.value_or (version_id{}).value << ' '
        << std::quoted (encode_collection (v.query)) << ' ';
  return out.str ();
}

std::vector<visit>
_decode (const std::string &text, std::size_t maximum = 10)
{
  std::istringstream in (text);
  std::vector<visit> visits;
  while (!(in >> std::ws).eof ())
    {
      version_id id{};
      std::string query;
      if (visits.size () >= maximum
          || !(in >> id.value >> std::quoted (query)))
        throw std::invalid_argument ("invalid collection history");
      auto &v = visits.emplace_back (decode_collection (query), std::nullopt);
      if (id.value)
        v.anchor = id;
    }
  return visits;
}
}

void
controller::restore (const std::optional<desk::opening> &initial)
{
  const auto read = [&] (const char *name)
    { return owner.settings ().text (name, catalog_key); };
  const auto saved = read ("collections");
  const auto before = saved.empty () ? defaults () : decode_collection (saved);
  auto next = before;
  if (initial)
    next.rules = { { collection_test{ property::film_roll, comparison::equal,
                                      initial->roll.string () } } };
  // a single file may fail. keep the saved roll and expose no action targets
  const bool pending = initial && initial->view == desk::opening::darkroom;
  if (pending)
    owner.filter (next, {}, {});
  else
    owner.filter (before);
  owner.browse ().restore_history (
      _decode (read ("collections/history"), history_depth.maximum));
  if (owner.browse ().history ().size ()
      > std::size_t (owner.settings ().get (history_depth)))
    keep_history ();
  prior_filters = _decode (read ("collections/filters"));
  prior_sorts = _decode (read ("collections/sorts"));
  if (!pending && next != before)
    {
      owner.filter (std::move (next));
      remember (before);
    }
}

void
controller::remember (const browse_query &before)
{
  const auto &after = owner.browse ().filter ();
  const auto save = [&] (const char *name, const std::string &value)
    { owner.settings ().set_text (name, catalog_key, value); };
  save ("collections", encode_collection (after));
  keep_history ();
  const auto keep = [&] (const char *name, std::vector<visit> &visits,
                         browse_query last, const browse_query &next)
    {
      if (last == next)
        return;
      std::erase_if (visits, [&] (const visit &v)
                       { return v.query == next || v.query == last; });
      visits.insert (visits.begin (), { std::move (last), {} });
      if (visits.size () > 10)
        visits.pop_back ();
      save (name, _encode (visits));
    };
  keep ("collections/filters", prior_filters, { .filters = before.filters },
        { .filters = after.filters });
  browse_query last, next;
  _sort (last, before);
  _sort (next, after);
  keep ("collections/sorts", prior_sorts, std::move (last), next);
}

void
controller::keep_history ()
{
  auto &browse = owner.browse ();
  auto visits = browse.history ();
  const auto maximum = std::size_t (owner.settings ().get (history_depth));
  if (visits.size () > maximum)
    {
      browse.restore_history ({ visits.begin (), visits.begin () + maximum });
      visits = browse.history ();
    }
  owner.settings ().set_text ("collections/history", catalog_key,
                              _encode (visits));
}

void
controller::history (GtkWidget *anchor, history_part part)
{
  std::vector<menu_action> menu;
  const auto history
      = part == history_part::collection
            ? owner.browse ().history ().first (std::min (
                  owner.browse ().history ().size (),
                  std::size_t (owner.settings ().get (history_depth))))
        : part == history_part::sort ? std::span<const visit> (prior_sorts)
                                     : std::span<const visit> (prior_filters);
  const auto levels = owner.settings ().get (folder_levels);
  for (const auto &item : history)
    menu.push_back ({ _label (item.query, part, levels), [this, item, part]
                        {
                          if (part == history_part::collection)
                            {
                              forward.push_back (
                                  { owner.browse ().filter (),
                                    owner.browse ().anchor () });
                              apply (item.query, item.anchor, true);
                              return;
                            }
                          auto q = current ();
                          if (part == history_part::sort)
                            _sort (q, item.query);
                          else
                            q.filters = item.query.filters;
                          apply (std::move (q));
                        } });
  menu.push_back ({ _ ("presets"), [this, anchor, part]
                      {
                        owner.panels ().menu (part == history_part::collection
                                                  ? "collect"
                                                  : "filtering",
                                              anchor);
                      } });
  popup_menu (anchor, std::move (menu));
}

void
reset_filters (browse_query &q, std::optional<collection_test> preset)
{
  std::erase_if (q.filters, [] (const auto &rule) { return !rule.pinned; });
  for (auto &rule : q.filters)
    if (auto *t = std::get_if<collection_test> (&rule.condition))
      {
        if (preset && t->property == preset->property && t->key == preset->key)
          {
            *t = std::move (*preset);
            preset.reset ();
          }
        else
          *t = parse_rule (t->property, "", t->key);
        rule.mode = rule_join::intersect;
        rule.disabled = false;
      }
  if (preset)
    q.filters.push_back ({ std::move (*preset) });
}

std::vector<action_spec>
actions ()
{
  const std::vector<std::string> views{ "lighttable", "map", "print" };
  std::vector<action_spec> result{
    { "collect/history",
      N_ ("history"),
      [] (const action_call &c)
        {
          auto &d = c.host;
          auto *widget = d.panels ().widget ("filter");
          if (widget)
            session (d)->history (widget);
        },
      views,
      { { GDK_KEY_k, GDK_CONTROL_MASK } } },
    { "collect/back",
      N_ ("jump back to previous collection"),
      [] (const action_call &c) { session (c.host)->go (0); },
      views,
      { { GDK_KEY_k, GdkModifierType (GDK_CONTROL_MASK | GDK_SHIFT_MASK) } } },
    { .name = "collect/filmroll",
      .label = N_ ("jump to film roll"),
      .run =
          [] (const action_call &c)
        {
          auto collection = session (c.host);
          if (auto path
              = version_location (c.host.store (), c.photos.versions.front ()))
            {
              auto q = collection->current ();
              q.rules = { { collection_test{
                  property::film_roll, comparison::equal,
                  path->parent_path ().string () } } };
              collection->apply (std::move (q));
            }
        },
      .keys = { { GDK_KEY_j, GDK_CONTROL_MASK } },
      .enabled
      = [] (const action_call &c) { return !c.photos.versions.empty (); } },
    { "timeline/start",
      N_ ("start selection"),
      [] (const action_call &c) { timeline_mark (c.host, true); },
      { "lighttable" },
      { { GDK_KEY_bracketleft } } },
    { "timeline/stop",
      N_ ("stop selection"),
      [] (const action_call &c) { timeline_mark (c.host, false); },
      { "lighttable" },
      { { GDK_KEY_bracketright } } }
  };
  for (int i = 0; i < 5; ++i)
    result.push_back ({ "filtering/color/" + std::to_string (i),
                        N_ ("color label"),
                        [i] (const action_call &c)
                          { toggle_color (c.host, i); },
                        views,
                        { { guint (GDK_KEY_F1 + i), GDK_SHIFT_MASK } } });
  return result;
}
}
