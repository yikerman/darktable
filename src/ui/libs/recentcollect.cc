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
_label (const browse_query &q, history_part part)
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
          append (caption (*t) + " " + rule_text (*t));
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
_decode (const std::string &text)
{
  std::istringstream in (text);
  std::vector<visit> visits;
  while (!(in >> std::ws).eof ())
    {
      version_id id{};
      std::string query;
      if (visits.size () >= 10 || !(in >> id.value >> std::quoted (query)))
        throw std::invalid_argument ("invalid collection history");
      auto &v = visits.emplace_back (decode_collection (query), std::nullopt);
      if (id.value)
        v.anchor = id;
    }
  return visits;
}
}

void
controller::restore ()
{
  const auto read = [&] (const char *name)
    { return owner.settings ().text (name, catalog_key); };
  const auto saved = read ("collections");
  owner.filter (saved.empty () ? defaults () : decode_collection (saved));
  owner.browse ().restore_history (_decode (read ("collections/history")));
  prior_filters = _decode (read ("collections/filters"));
  prior_sorts = _decode (read ("collections/sorts"));
}

void
controller::remember (const browse_query &before)
{
  const auto &after = owner.browse ().filter ();
  const auto save = [&] (const char *name, const std::string &value)
    { owner.settings ().set_text (name, catalog_key, value); };
  save ("collections", encode_collection (after));
  save ("collections/history", _encode (owner.browse ().history ()));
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
controller::history (GtkWidget *anchor, history_part part)
{
  std::vector<menu_action> menu;
  const auto history
      = part == history_part::collection ? owner.browse ().history ()
        : part == history_part::sort ? std::span<const visit> (prior_sorts)
                                     : std::span<const visit> (prior_filters);
  for (const auto &item : history)
    menu.push_back ({ _label (item.query, part), [this, item, part]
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
  menu.push_back (
      { _ ("presets"), [this, anchor] { presets (owner, anchor); } });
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

void
presets (desk &d, GtkWidget *anchor)
{
  std::vector<menu_action> menu;
  menu.push_back ({ _ ("initial setting"), [&d]
                      {
                        auto q = session (d)->current ();
                        using enum property;
                        q.filters.clear ();
                        for (auto p : { rating_range, color, search })
                          q.filters.push_back ({ collection_test{ p },
                                                 rule_join::intersect, false,
                                                 true });
                        q.sort = browse_sort::capture_time;
                        q.descending = false;
                        q.then.clear ();
                        q.previous.reset ();
                        session (d)->apply (std::move (q));
                      } });
  const auto preset = [&] (const char *name, property field, const char *value)
    {
      menu.push_back ({ name, [&d, field, value]
                          {
                            auto q = session (d)->current ();
                            reset_filters (q, parse_rule (field, value));
                            if (field == property::imported
                                || field == property::time)
                              {
                                q.sort = field == property::imported
                                             ? browse_sort::imported
                                             : browse_sort::capture_time;
                                q.descending = false;
                                q.then.clear ();
                                q.previous.reset ();
                              }
                            session (d)->apply (std::move (q));
                          } });
    };
  preset (_ ("square"), property::aspect_ratio, "[1;1]");
  preset (_ ("landscape"), property::aspect_ratio, ">=1.01");
  preset (_ ("portrait"), property::aspect_ratio, "<=0.99");
  const auto day = "[-0000:00:01 00:00:00;now]",
             month = "[-0000:00:30 00:00:00;now]";
  preset (_ ("imported: last 24h"), property::imported, day);
  preset (_ ("imported: last 30 days"), property::imported, month);
  preset (_ ("taken: last 24h"), property::time, day);
  preset (_ ("taken: last 30 days"), property::time, month);
  for (const auto &[name, value] : saved_settings (d.store (), "collections"))
    menu.push_back ({ name, [&d, value]
                        { session (d)->apply (decode_collection (value)); } });
  menu.push_back (
      { _ ("store new preset..."), [&d, anchor]
          {
            auto *popup = GTK_POPOVER (gtk_popover_new ());
            gtk_widget_set_parent (GTK_WIDGET (popup), anchor);
            auto *box = GTK_BOX (gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 4));
            gtk_popover_set_child (popup, GTK_WIDGET (box));
            auto *entry = gtk_entry_new ();
            gtk_entry_set_placeholder_text (GTK_ENTRY (entry),
                                            _ ("preset name"));
            gtk_box_append (box, entry);
            auto save = [weak = std::weak_ptr (session (d)), entry, popup,
                         q = encode_collection (session (d)->current ())]
              {
                const std::string name
                    = gtk_editable_get_text (GTK_EDITABLE (entry));
                if (auto s = weak.lock (); s && !name.empty ())
                  {
                    save_setting (s->owner.store (), "collections", name, q);
                    gtk_popover_popdown (popup);
                  }
              };
            button (box, _ ("save"), save);
            gtk::on (entry, "activate", save);
            gtk::on (popup, "closed",
                     [popup] { gtk_widget_unparent (GTK_WIDGET (popup)); });
            gtk_popover_popup (popup);
            gtk_widget_grab_focus (entry);
          } });
  popup_menu (anchor, std::move (menu));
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
