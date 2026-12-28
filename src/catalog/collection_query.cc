/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "catalog/collection_query.h"
#include "catalog/catalog_schema/locations.h"
#include "catalog/catalog_schema/sql.h"
#include "catalog/map_regions.h"
#include "catalog/photo_groups.h"

#include <algorithm>
#include <charconv>
#include <deque>
#include <format>
#include <iomanip>
#include <sstream>

namespace dt
{
namespace
{
using property = collection_property;
using enum comparison;

bool
_numeric (property p)
{
  return p == property::rating || p == property::rating_range
         || p == property::exposure || p == property::iso
         || p == property::focal_length || p == property::aperture
         || p == property::aspect_ratio || p == property::exposure_bias
         || p == property::month || p == property::group_id;
}

bool
_date (property p)
{
  return p >= property::day && p <= property::printed;
}

std::string
_fact (std::string_view key, bool number = false)
{
  return std::format (
      "(SELECT {} FROM photo_metadata WHERE version=v.id AND key={})",
      number ? "number" : "value", key);
}

std::string
_aspect ()
{
  return "(" + _fact ("'width'", true) + "/" + _fact ("'height'", true) + ")";
}

// a version has one visible location even if its bytes occur in several rolls
constexpr auto _location
    = " FROM version_history v LEFT JOIN locations l ON l.path=v.location ";
const std::string _labels
    = "(SELECT sum(1 << label) FROM version_labels WHERE version=v.id)";
const std::string _leader
    = "(SELECT leader FROM photo_groups WHERE id=v.photo_group)";
const std::string _rating = "(CASE WHEN v.rejected THEN -1 ELSE v.rating END)";
const std::string _folder
    = "(CASE WHEN l.folder='/' THEN '/' ELSE rtrim(l.folder,'/') END)";
const std::string _capture
    = "strftime('%Y:%m:%d %H:%M:%f'," + _fact ("'capture_time'") + ")";

std::string
_field (property p, std::string_view key)
{
  using enum collection_property;
  switch (p)
    {
    case film_roll:
    case folder:
      return _folder;
    case filename:
      return "l.filename";
    case camera:
      return "nullif(trim(coalesce(" + _fact ("'make'")
             + ",'') || ' ' || coalesce(" + _fact ("'model'") + ",'')),'')";
    case lens:
      return _fact ("'lens'");
    case aperture:
      return "round(" + _fact ("'aperture'", true) + ",1)";
    case exposure:
      return _fact ("'exposure'", true);
    case focal_length:
      return _fact ("'focal_length'", true);
    case iso:
      return _fact ("'iso'", true);
    case day:
      return "substr(" + _capture + ",1,10)";
    case time:
      return _capture;
    case imported:
    case changed:
    case exported:
    case printed:
      {
        constexpr std::array cols{ "imported", "changed", "exported",
                                   "printed" };
        return std::format (
            "strftime('%Y:%m:%d %H:%M:%f',v.{}/1000.0,'unixepoch')",
            cols[int (p) - int (imported)]);
      }
    case geotagging:
      return _fact ("'gps'");
    case aspect_ratio:
      return _aspect ();
    case tag:
      return "t.name";
    case color:
      return "c.label";
    case metadata:
      return _fact (key);
    case grouping:
      return "(CASE WHEN v.id=" + _leader
             + " THEN 'leader' ELSE 'group member' END)";
    case local_copy:
      return "(CASE WHEN EXISTS(SELECT 1 FROM locations WHERE source=v.source "
             "AND offline) THEN 'copied locally' ELSE 'not copied locally' "
             "END)";
    case history:
      return "(CASE WHEN v.edited THEN 'altered' WHEN v.automatic THEN 'auto "
             "applied' ELSE 'basic' END)";
    case module:
    case order:
      return "(SELECT edit FROM revisions WHERE id=v.head)";
    case rating_range:
    case rating:
      return _rating;
    case search:
      return "s.value";
    case white_balance:
      return _fact ("'white_balance'");
    case flash:
      return _fact ("'flash'");
    case exposure_program:
      return _fact ("'exposure_program'");
    case metering_mode:
      return _fact ("'metering_mode'");
    case group_id:
      return _leader;
    case exposure_bias:
      return "round(" + _fact ("'exposure_bias'", true) + ",2)";
    case duplicates:
      return "(CASE WHEN EXISTS (SELECT 1 FROM versions d WHERE d.removed=0 "
             "AND d.source=v.source AND d.location IS v.location AND "
             "d.id<v.id) THEN 'duplicates only' "
             "WHEN EXISTS (SELECT 1 FROM versions d WHERE d.removed=0 AND "
             "d.source=v.source AND d.location IS v.location AND d.id>v.id) "
             "THEN 'images with duplicates' "
             "END)";
    case month:
      return "cast(substr(" + _capture + ",6,2) AS INTEGER)";
    case dimensions:
      return "(" + _fact ("'width'") + "||'x'||" + _fact ("'height'") + ")";
    }
  throw std::invalid_argument ("invalid collection property");
}

std::string
_sort (sort_key key, std::uint32_t seed)
{
  using enum browse_sort;
  const std::string direction = key.descending ? " DESC" : " ASC";
  switch (key.key)
    {
    case filename:
      return "l.filename" + direction;
    case capture_time:
      return _capture + direction;
    case imported:
      return "v.imported" + direction;
    case changed:
      return "v.changed" + direction;
    case exported:
      return "v.exported" + direction;
    case printed:
      return "v.printed" + direction;
    case rating:
      return _rating + direction;
    case id:
      return "v.id" + direction;
    case color:
      return "(SELECT max(label) FROM version_labels WHERE version=v.id)"
             + std::string (key.descending ? " ASC" : " DESC");
    case group:
      return _leader + direction + ", v.id!=" + _leader + ", v.id";
    case path:
      return "l.folder" + direction + ", l.filename" + direction;
    case custom:
      return "v.sequence" + direction;
    case title:
      return _fact ("'title'") + direction;
    case description:
      return _fact ("'description'") + direction;
    case aspect_ratio:
      return _aspect () + direction;
    case shuffle:
      return std::format ("((((v.id % 2147483647)*{} + {}) % 2147483647) * "
                          "48271 % 2147483647)",
                          1 + (seed * 2654435761U + 123456789U) % 2147483646,
                          seed)
             + direction;
    }
  throw std::invalid_argument ("invalid collection order");
}

double
_number (std::string_view input)
{
  if (input.ends_with ('"'))
    input.remove_suffix (1);
  const auto cut = input.find ('/');
  const auto a = fact_number (input.substr (0, cut));
  if (a && cut == input.npos)
    return *a;
  if (a && cut != input.npos)
    if (auto b = fact_number (input.substr (cut + 1)); b && *b)
      return *a / *b;
  throw std::invalid_argument ("invalid number in collection");
}

std::string
_escaped (std::string_view value)
{
  std::string out;
  for (const char ch : value)
    {
      if (ch == '%' || ch == '_' || ch == '\\')
        out += '\\';
      out += ch;
    }
  return out;
}

struct query_plan
{
  std::deque<std::string> texts;
  std::vector<statement::value> params;
  std::string
  bind (std::string text)
  {
    params.emplace_back (
        std::string_view (texts.emplace_back (std::move (text))));
    return "?" + std::to_string (params.size ());
  }
  std::string
  bind (double number)
  {
    params.emplace_back (number);
    return "?" + std::to_string (params.size ());
  }

  std::string
  compare (const collection_test &test, std::string field)
  {
    const auto p = test.property;
    const auto op = test.op;
    if (op == missing)
      return field + " IS NULL";
    if (op == present)
      return field + " IS NOT NULL";
    if (op == contains || op == pattern)
      return field + " LIKE "
             + bind (op == contains ? "%" + _escaped (test.value) + "%"
                                    : test.value)
             + " ESCAPE '\\'";
    if (op == subtree || op == descendants)
      {
        const auto path = bind (test.value);
        auto sub = field + " LIKE "
                   + bind (_escaped (test.value)
                           + (p == property::folder ? "/%" : "|%"))
                   + " ESCAPE '\\'";
        if (op == subtree)
          return "(" + field + "=" + path + " OR " + sub + ")";
        return sub;
      }
    if (p == property::duplicates && test.value == "images with duplicates")
      return field + (op == different ? " IS NULL" : " IS NOT NULL");
    if (_date (p) && op == between && test.upper == "now"
        && test.value.starts_with ("-0000:00:"))
      {
        const auto days
            = _number (std::string_view (test.value).substr (9, 2));
        return field + " BETWEEN strftime('%Y:%m:%d %H:%M:%f','now',"
               + bind (std::format ("-{} days", days))
               + ") AND strftime('%Y:%m:%d %H:%M:%f','now')";
      }
    auto value = [&] (const std::string &text)
      { return _numeric (p) ? bind (_number (text)) : bind (text); };
    const auto lo = value (test.value);
    if (_date (p) && op != less && op != at_least)
      {
        const auto hi = bind ((op == between ? test.upper : test.value) + "~");
        if (op == different)
          // common/collection.c:2231-2235 uses the intersection here
          return field + "<" + lo + " AND " + field + ">" + hi;
        if (op == equal || op == between)
          return field + " BETWEEN " + lo + " AND " + hi;
        if (op == greater || op == at_most)
          return field + (op == greater ? " > " : " <= ") + hi;
      }
    if (p == property::exposure && (op == equal || op == between))
      {
        if (op == equal)
          field = "(CASE WHEN " + field + "<0.4 THEN " + field + " ELSE round("
                  + field + ",2) END)";
        return field + " BETWEEN " + lo + "-0.00001 AND "
               + (op == between ? value (test.upper) : lo) + "+0.00001";
      }
    if (op == between)
      {
        // common/collection.c:2319-2332 checks retained stars when a range
        // includes rejects
        if ((p == property::rating || p == property::rating_range)
            && _number (test.value) == -1)
          field = "v.rating";
        return field + " BETWEEN " + lo + " AND " + value (test.upper);
      }
    if (p == property::focal_length && op == equal)
      return "cast(" + field + " AS INTEGER)=cast(" + lo + " AS INTEGER)";
    if (p == property::aspect_ratio && op == equal)
      field = "round(" + field + ",2)";
    constexpr std::array ops{ "=", "<>", "<", "<=", ">", ">=" };
    return field + ops.at (int (op)) + lo;
  }

  std::string
  search (const collection_test &test)
  {
    auto data
        = std::string ("(SELECT value FROM photo_metadata WHERE version=v.id "
                       "UNION ALL SELECT name FROM version_tags JOIN tags ON "
                       "tag=tags.id WHERE version=v.id UNION ALL SELECT name "
                       "FROM version_tags JOIN tag_synonyms USING(tag) WHERE "
                       "version=v.id UNION ALL SELECT l.filename UNION ALL "
                       "SELECT l.folder)");
    return "EXISTS(SELECT 1 FROM " + data + " s WHERE "
           + compare (test, "s.value") + ")";
  }

  std::string
  compare_tag (const collection_test &test)
  {
    constexpr std::string_view field = "t.name";
    if (test.key == "insensitive")
      return compare (test, std::string (field) + " COLLATE NOCASE");
    if (test.key != "sensitive")
      return compare (test, std::string (field));
    if (test.op == contains)
      return "instr(t.name," + bind (test.value) + ")>0";

    if (test.op == subtree || test.op == descendants || test.op == pattern)
      {
        auto prefix = test.value;
        if (test.op == pattern)
          {
            if (!prefix.ends_with ('%'))
              return std::string (field) + "=" + bind (std::move (prefix));
            prefix.pop_back ();
          }
        else
          prefix += '|';
        const auto head = bind (std::move (prefix));
        auto descendants = "substr(t.name,1,length(" + head + "))=" + head;
        if (test.op == subtree)
          return std::string (field) + "=" + bind (test.value) + " OR "
                 + descendants;
        return descendants;
      }
    return compare (test, std::string (field));
  }

  std::string
  condition (const collection_test &test)
  {
    const auto p = test.property;
    if (test.value.empty () && test.op != present && test.op != missing)
      return "1";
    if (p == property::film_roll && test.op == pattern && test.value == "%")
      return "1";
    if (p == property::search && test.op == pattern)
      {
        auto query = test;
        if (query.value.starts_with ('"'))
          query.value.erase (0, 1);
        else
          query.value.insert (0, "%");
        if (query.value.ends_with ('"'))
          query.value.pop_back ();
        else
          query.value += '%';
        return search (query);
      }
    if (p == property::filename && test.op == pattern)
      {
        const auto slash = test.value.find ('/');
        auto alternatives = [&] (std::string_view parts, bool extensions)
          {
            std::string result;
            while (!parts.empty ())
              {
                const auto comma = parts.find (',');
                const auto part = parts.substr (0, comma);
                if (!part.empty ())
                  {
                    if (!result.empty ())
                      result += " OR ";
                    if (extensions
                        && (part == "RAW" || part == "NOT RAW" || part == "HDR"
                            || part == "LDR"))
                      {
                        const std::string kind = part == "HDR"   ? "hdr"
                                                 : part == "LDR" ? "standard"
                                                                 : "raw";
                        result += _fact ("'kind'")
                                  + (part == "NOT RAW" ? "<>" : "=")
                                  + bind (kind);
                      }
                    else
                      result
                          += "l.filename LIKE "
                             + bind (std::string (
                                         extensions && !part.starts_with ('.')
                                             ? "%."
                                             : "%")
                                     + std::string (part) + "%");
                  }
                if (comma == parts.npos)
                  break;
                parts.remove_prefix (comma + 1);
              }
            return result.empty () ? std::string ("1") : "(" + result + ")";
          };
        auto result = alternatives (
            std::string_view (test.value).substr (0, slash), false);
        if (slash != test.value.npos)
          result
              += " AND "
                 + alternatives (
                     std::string_view (test.value).substr (slash + 1), true);
        return result;
      }
    if (p == property::color && test.value.starts_with ("0x"))
      {
        unsigned mask = 0;
        const char *end = test.value.data () + test.value.size ();
        const auto parsed
            = std::from_chars (test.value.data () + 2, end, mask, 16);
        if (parsed.ec != std::errc{} || parsed.ptr != end)
          throw std::invalid_argument ("invalid color filter");
        const auto wanted = bind (mask & 31U),
                   excluded = bind ((mask >> 12) & 31U);
        const auto labels = "coalesce(" + _labels + ",0)";
        if (mask & 0x80000000U)
          return "((" + labels + "&" + wanted + ")=" + wanted + " AND ("
                 + labels + "&" + excluded + ")=0)";
        return "((" + labels + "&" + wanted + ")<>0 OR (" + labels + "&"
               + excluded + ")<>" + excluded + ")";
      }
    if (p == property::month && test.value.contains (','))
      {
        std::string list;
        std::string_view months = test.value;
        for (;;)
          {
            const auto comma = months.find (',');
            list += (list.empty () ? "" : ",")
                    + bind (_number (months.substr (0, comma)));
            if (comma == months.npos)
              break;
            months.remove_prefix (comma + 1);
          }
        return _field (p, {}) + " IN (" + list + ")";
      }
    if (p == property::search)
      return search (test);
    if (p == property::tag || p == property::color)
      {
        const std::string from = p == property::tag
                                     ? "version_tags vt JOIN tags t ON "
                                       "t.id=vt.tag WHERE vt.version=v.id"
                                     : "version_labels c WHERE c.version=v.id";
        auto wanted = test;
        if (test.op == different)
          wanted.op = equal;
        auto expr = "EXISTS(SELECT 1 FROM " + from;
        if (test.op != missing && test.op != present)
          expr += " AND ("
                  + (p == property::tag ? compare_tag (wanted)
                                        : compare (wanted, _field (p, {})))
                  + ")";
        return std::string (test.op == different || test.op == missing ? "NOT "
                                                                       : "")
               + expr + ")";
      }
    return compare (
        test, _field (p, p == property::metadata ? bind (test.key) : ""));
  }
};

using rules = std::vector<collection_rule>;

bool
_inactive (const collection_rule &rule)
{
  const auto *t = std::get_if<collection_test> (&rule.condition);
  return t && rule.mode != rule_join::unite && t->value.empty ()
         && t->op != missing && t->op != present;
}

struct projection
{
  query_plan plan;
  std::vector<std::string> columns{ "v.id",     "v.source",      "v.head",
                                    "v.rating", "v.rejected",    "l.path",
                                    _labels,    "v.photo_group", _leader,
                                    "v.edited" };
  int gps = -1, edit = -1;
  std::map<const collection_test *, int> tests;
  std::vector<geo::saved_region> areas;
  edit_reader read;

  explicit projection (edit_reader reader) : read (reader) {}
  int
  column (std::string expression)
  {
    columns.push_back (std::move (expression));
    return int (columns.size ()) - 1;
  }

  int
  special (property p)
  {
    if (p == property::geotagging)
      {
        if (gps < 0)
          gps = column (_field (p, {}));
        return gps;
      }
    if (p == property::module || p == property::order)
      {
        if (!read)
          throw std::invalid_argument (
              "collection requires registered operations");
        if (edit < 0)
          edit = column (_field (p, {}));
        return edit;
      }
    return -1;
  }

  void
  prepare (const rules &list)
  {
    for (const auto &rule : list)
      {
        if (rule.disabled || _inactive (rule))
          continue;
        if (auto *group = std::get_if<rules> (&rule.condition))
          prepare (*group);
        else
          {
            const auto &test = std::get<collection_test> (rule.condition);
            const auto index = test.value.empty () && test.op != missing
                                       && test.op != present
                                   ? -1
                                   : special (test.property);
            tests.emplace (&test,
                           index < 0 ? column (plan.condition (test)) : index);
          }
      }
  }

  std::vector<std::string>
  values (statement &row, property p) const
  {
    std::vector<std::string> result;
    if (p == property::geotagging)
      {
        if (row.is_null (gps))
          return { "not tagged" };
        const auto point = geo::parse_point (row.text (gps));
        for (const auto &area : areas)
          if (geo::contains (area.value, point))
            result.push_back ("tagged|" + area.value.name);
        if (result.empty ())
          result.emplace_back ("tagged");
        return result;
      }
    if (row.is_null (edit))
      return result;
    const auto image = read (row.blob (edit));
    if (p == property::order)
      {
        const bool regular = std::ranges::is_sorted (
            image.operations (), {},
            [] (const auto &op) { return op.spec->order; });
        return { regular ? "v5.0" : "custom" };
      }
    std::set<std::string> names;
    for (const auto &instance : image->stack)
      if (instance.enabled)
        names.insert (instance.params.name);
    return { names.begin (), names.end () };
  }

  bool
  accepts (const collection_test &test, statement &row) const
  {
    const int i = tests.at (&test);
    if (i != gps && i != edit)
      return row.integer (i) != 0;
    if (test.op == missing || test.op == present)
      return row.is_null (i) == (test.op == missing);
    if (test.value.empty ())
      return true;
    const auto hit = std::ranges::any_of (
        values (row, test.property),
        [&] (const std::string &v)
          {
            if (test.op == pattern)
              return sqlite3_strlike (test.value.c_str (), v.c_str (), '\\')
                     == 0;
            if (test.op == contains)
              return v.contains (test.value);
            if ((test.op == subtree || test.op == descendants)
                && v.starts_with (test.value + "|"))
              return true;
            return test.op != descendants && v == test.value;
          });
    return hit != (test.op == different);
  }

  bool
  accepts (const rules &list, statement &row) const
  {
    // as in the original SQL, intersection binds more tightly than union
    bool group = true, first = true;
    for (const auto &rule : list)
      {
        if (rule.disabled || _inactive (rule))
          continue;
        if (rule.mode == rule_join::unite && !first)
          {
            if (group)
              return true;
            group = true;
          }
        first = false;
        if (group)
          group = std::visit ([&] (const auto &condition)
                                { return accepts (condition, row); },
                              rule.condition)
                  != (rule.mode == rule_join::exclude);
      }
    return group;
  }

  template <class Emit>
  void
  run (catalog_store &store, const browse_query &q, std::string join,
       Emit emit)
  {
    prepare (q.rules);
    prepare (q.filters);
    if (q.region)
      special (property::geotagging);
    std::string order = _sort ({ q.sort, q.descending }, q.seed);
    for (auto key : q.then)
      order += "," + _sort (key, q.seed);
    if (q.previous && q.previous->key != q.sort
        && std::ranges::find (q.then, q.previous->key, &sort_key::key)
               == q.then.end ())
      order += "," + _sort (*q.previous, q.seed);
    order += q.descending ? ",l.filename DESC,v.id" : ",l.filename,v.id";
    std::string sql;
    if (gps >= 0)
      {
        // read the region definitions before the photographs in the same
        // snapshot
        column ("row_number() OVER (ORDER BY " + order + ")");
        sql = "SELECT NULL,id,name,shape,vertices";
        for (std::size_t i = 5; i < columns.size (); ++i)
          sql += ",NULL";
        sql += " FROM map_regions UNION ALL ";
      }
    sql += "SELECT ";
    for (std::size_t i = 0; i < columns.size (); ++i)
      sql += (i ? "," : "") + columns[i];
    sql += _location + join + " WHERE v.removed=0";
    if (q.hide_rejected)
      sql += " AND v.rejected=0";
    if (q.minimum_rating < 0 || q.minimum_rating > 5
        || (q.label && (*q.label < 0 || *q.label > 4)))
      throw std::invalid_argument ("invalid collection filter");
    if (q.minimum_rating)
      sql += " AND v.rating>=" + plan.bind (q.minimum_rating);
    if (!q.tag.empty ())
      sql += " AND EXISTS(SELECT 1 FROM version_tags JOIN tags ON tag=tags.id "
             "WHERE version=v.id AND name="
             + plan.bind (q.tag) + ")";
    if (q.label)
      sql += " AND EXISTS(SELECT 1 FROM version_labels WHERE version=v.id AND "
             "label="
             + plan.bind (*q.label) + ")";
    sql += " ORDER BY "
           + (gps >= 0 ? std::to_string (columns.size ()) : order);
    statement row (store, sql.c_str (),
                   std::span<const statement::value> (plan.params));
    while (row.step ())
      {
        if (row.is_null (0))
          {
            areas.push_back ({ row.integer (1),
                               geo::decode_region (
                                   row.text (2), geo::shape (row.integer (3)),
                                   row.text (4)) });
            continue;
          }
        if (q.region)
          {
            auto it
                = std::ranges::find (areas, q.region, &geo::saved_region::id);
            if (row.is_null (gps) || it == areas.end ()
                || !geo::contains (it->value,
                                   geo::parse_point (row.text (gps))))
              continue;
          }
        if (accepts (q.rules, row) && accepts (q.filters, row))
          emit (row);
      }
  }
};
}

std::vector<browse_row>
collect (catalog_store &store, const browse_query &query, edit_reader read)
{
  std::vector<browse_row> rows;
  projection (read).run (store, query, {},
                         [&] (statement &result)
                           {
                             browse_row row{ { result.integer (0) },
                                             {},
                                             {},
                                             int (result.integer (3)),
                                             bool (result.integer (4)) };
                             std::ranges::copy (result.blob (1),
                                                row.source.bytes.begin ());
                             if (!result.is_null (2))
                               row.head = revision_id{ result.integer (2) };
                             row.path = result.text (5);
                             row.filename = row.path.filename ();
                             for (int i = 0; i < 5; ++i)
                               if (result.integer (6) & (1 << i))
                                 row.labels.insert (i);
                             row.group = result.integer (7);
                             row.leader = { result.integer (8) };
                             row.edited = result.integer (9);
                             rows.push_back (std::move (row));
                           });
  return rows;
}

collection_counts
count_values (catalog_store &store, const browse_query &query,
              collection_property property, std::string_view key,
              edit_reader read)
{
  projection fields (read);
  const int special = fields.special (property);
  const int index
      = property == collection_property::aspect_ratio
            ? fields.column ("round(" + _aspect () + ",2)")
        : property == collection_property::tag && key == "insensitive"
            ? fields.column ("lower(t.name)")
        : special < 0
            ? fields.column (
                  _field (property, property == collection_property::metadata
                                        ? fields.plan.bind (std::string (key))
                                        : ""))
            : special;
  std::string join;
  if (property == collection_property::tag)
    join = "LEFT JOIN version_tags vt ON vt.version=v.id LEFT JOIN tags t ON "
           "t.id=vt.tag";
  if (property == collection_property::color)
    join = "LEFT JOIN version_labels c ON c.version=v.id";
  if (property == collection_property::search)
    join = "LEFT JOIN photo_metadata s ON s.version=v.id";
  collection_counts result;
  fields.run (store, query, join,
              [&] (statement &row)
                {
                  if (special >= 0)
                    {
                      for (auto &text : fields.values (row, property))
                        ++result[text];
                    }
                  else
                    {
                      auto text = row.text (index);
                      if (property == collection_property::duplicates
                          && text == "duplicates only")
                        ++result["images with duplicates"];
                      ++result[text];
                    }
                });
  return result;
}

namespace
{
constexpr std::array operators{ "", "<>", "<", "<=", ">", ">=" };

void
_write (std::ostream &out, const rules &list)
{
  out << ' ' << list.size ();
  for (const auto &entry : list)
    {
      out << ' ' << int (entry.mode) << ' ' << entry.disabled << ' '
          << entry.pinned << ' ';
      if (auto *t = std::get_if<collection_test> (&entry.condition))
        out << int (t->property) << ' ' << int (t->op) << ' '
            << std::quoted (t->value) << ' ' << std::quoted (t->upper) << ' '
            << std::quoted (t->key);
      else
        {
          out << -1;
          _write (out, std::get<rules> (entry.condition));
        }
    }
}

rules
_read (std::istream &in, int &budget)
{
  int n;
  if (!(in >> n) || n < 0 || n > budget)
    throw std::invalid_argument ("invalid collection size");
  budget -= n;
  rules result (n);
  for (auto &entry : result)
    {
      int mode, field, op;
      if (!(in >> mode >> entry.disabled >> entry.pinned >> field) || mode < 0
          || mode > int (rule_join::exclude))
        throw std::invalid_argument ("invalid collection rule");
      entry.mode = rule_join (mode);
      if (field == -1)
        entry.condition = _read (in, budget);
      else
        {
          collection_test t{};
          if (!(in >> op >> std::quoted (t.value) >> std::quoted (t.upper)
                >> std::quoted (t.key))
              || field < 0 || field > int (property::dimensions) || op < 0
              || op > int (present))
            throw std::invalid_argument ("invalid collection test");
          t.property = property (field);
          t.op = comparison (op);
          entry.condition = std::move (t);
        }
    }
  return result;
}
}

collection_test
parse_rule (property p, std::string_view text, std::string key)
{
  collection_test result{ p, equal, {}, {}, std::move (key) };
  if (text.empty ())
    return result;
  if (text == "not defined" || (p == property::tag && text == "not tagged"))
    result.op = missing;
  else if (_numeric (p) || _date (p))
    {
      if (text.starts_with ('[') && text.ends_with (']')
          && text.contains (';'))
        {
          const auto split = text.find (';');
          result.op = between;
          result.upper = text.substr (split + 1, text.size () - split - 2);
          text = text.substr (1, split - 1);
        }
      else
        {
          if (text.starts_with ('='))
            text.remove_prefix (1);
          else
            for (int i : { 1, 3, 5, 2, 4 })
              if (text.starts_with (operators[i]))
                {
                  result.op = comparison (i);
                  text.remove_prefix (std::string_view (operators[i]).size ());
                  break;
                }
        }
      if (_date (p) && text.ends_with ('%'))
        text.remove_suffix (1);
    }
  else if ((p == property::folder || p == property::tag
            || p == property::geotagging)
           && text.ends_with ('*'))
    {
      result.op = subtree;
      text.remove_suffix (1);
    }
  else if ((p == property::folder || p == property::tag)
           && text.ends_with ("|%"))
    {
      result.op = descendants;
      text.remove_suffix (2);
    }
  else if (text.contains ('%') || text.contains ('_'))
    result.op = pattern;
  else if (p == property::search || p == property::filename)
    result.op = pattern;
  else if (p == property::metadata || p == property::dimensions
           || p == property::camera || p == property::lens)
    result.op = comparison::contains;
  result.value = text;
  return result;
}

std::string
rule_text (const collection_test &test)
{
  if (test.op == between)
    return "[" + test.value + ";" + test.upper + "]";
  if (test.op == subtree)
    return test.value + "*";
  if (test.op == descendants)
    return test.value + "|%";
  if (test.op == missing)
    return test.property == property::tag ? "not tagged" : "not defined";
  if (test.op <= at_least)
    return operators[int (test.op)] + test.value;
  return test.value;
}

std::string
encode_collection (const browse_query &q)
{
  std::ostringstream out;
  out << "1 " << q.hide_rejected << ' ' << q.minimum_rating << ' '
      << std::quoted (q.tag) << ' ' << q.label.value_or (-1) << ' ' << q.region
      << ' ' << int (q.sort) << ' ' << q.descending << ' ' << q.group_sources
      << ' ' << q.seed << ' ' << q.then.size ();
  for (auto item : q.then)
    out << ' ' << int (item.key) << ' ' << item.descending;
  _write (out, q.rules);
  _write (out, q.filters);
  if (q.previous)
    out << ' ' << int (q.previous->key) << ' ' << q.previous->descending;
  return out.str ();
}

browse_query
decode_collection (std::string_view text)
{
  std::istringstream in{ std::string (text) };
  browse_query q;
  int version, label, sort, n;
  if (!(in >> version >> q.hide_rejected >> q.minimum_rating
        >> std::quoted (q.tag) >> label >> q.region >> sort >> q.descending
        >> q.group_sources >> q.seed >> n)
      || version != 1 || label < -1 || label > 4 || q.minimum_rating < 0
      || q.minimum_rating > 5 || sort < 0 || sort > int (browse_sort::shuffle)
      || n < 0 || n > 9)
    throw std::invalid_argument ("invalid collection");
  if (label >= 0)
    q.label = label;
  q.sort = browse_sort (sort);
  for (int i = 0; i < n; ++i)
    {
      bool direction;
      if (!(in >> sort >> direction) || sort < 0
          || sort > int (browse_sort::shuffle))
        throw std::invalid_argument ("invalid sort key");
      q.then.push_back ({ browse_sort (sort), direction });
    }
  int budget = 100;
  q.rules = _read (in, budget);
  q.filters = _read (in, budget);
  if (!(in >> std::ws).eof ())
    {
      bool direction;
      if (!(in >> sort >> direction) || sort < 0
          || sort > int (browse_sort::shuffle) || !(in >> std::ws).eof ())
        throw std::invalid_argument ("unexpected collection data");
      q.previous = sort_key{ browse_sort (sort), direction };
    }
  return q;
}

film_roll
read_roll (catalog_store &store, const std::filesystem::path &folder,
           bool recursive)
{
  film_roll result{ folder, recursive, {}, {} };
  const auto query
      = std::string ("SELECT l.path,v.source,v.id") + _location
        + "WHERE v.removed=0 AND l.offline=0 AND "
        + (recursive ? "substr(l.folder,1,length(?1))=?1" : "l.folder=?1")
        + " ORDER BY v.id";
  statement rows (store, query.c_str (), (folder / "").native ());
  while (rows.step ())
    {
      const auto file
          = std::filesystem::path (rows.text (0)).lexically_relative (folder);
      auto &source = result.files[file];
      std::ranges::copy (rows.blob (1), source.bytes.begin ());
      result.versions.push_back ({ rows.integer (2) });
    }
  return result;
}

bool
remove_roll (catalog_store &store, edit_events &events, const film_roll &roll,
             facts_change *removed)
{
  catalog_write tx (store);
  if (roll.versions.empty ()
      || read_roll (store, roll.folder, roll.recursive) != roll)
    return false;
  auto change = catalog_detail::remove_versions (tx, roll.versions);
  catalog_detail::publish (tx, events, change);
  if (removed)
    *removed = std::move (change);
  return true;
}

bool
relink_roll (catalog_store &store, edit_events &events, const film_roll &roll,
             const std::filesystem::path &destination)
{
  const auto folder = std::filesystem::weakly_canonical (destination);
  if (roll.files.empty ())
    return false;
  for (const auto &[file, id] : roll.files)
    {
      if (!file.has_filename () || file.is_absolute ()
          || file != file.lexically_normal () || *file.begin () == ".."
          || catalog_detail::location (folder / file) != folder / file
          || !std::filesystem::is_regular_file (folder / file)
          || std::holds_alternative<source_error> (
              resolve_source (id, folder / file)))
        return false;
    }
  catalog_write tx (store);
  if (read_roll (store, roll.folder, roll.recursive) != roll)
    return false;
  for (const auto &[file, id] : roll.files)
    {
      const auto old = roll.folder / file, next = folder / file;
      if (catalog_detail::reserved (tx, old)
          || catalog_detail::reserved (tx, next)
          || statement (tx, "SELECT 1 FROM locations WHERE path=?",
                        next.native ())
                 .step ()
          || !statement (tx,
                         "UPDATE locations SET path=? WHERE path=? AND "
                         "source=? AND offline=0",
                         next.native (), old.native (), id.bytes)
                  .run ())
        return false;
    }
  tx.commit ();
  events.publish (catalog_change{ roll.versions });
  return true;
}
}
