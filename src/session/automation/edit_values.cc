/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "session/automation/handlers.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <limits>

namespace dt::automation
{
namespace
{
// one list of the parts of a value serves reading and writing
void
fields (auto &params, auto visit)
{
  using T = std::remove_cvref_t<decltype (params)>;
  auto &p = params;
  if constexpr (std::is_same_v<T, layer_source>)
    {
      visit ("revision", p.revision);
      visit ("through", p.through);
    }
  else if constexpr (std::is_same_v<T, mask_point>)
    {
      visit ("x", p.x);
      visit ("y", p.y);
    }
  else if constexpr (std::is_same_v<T, ellipse>)
    {
      visit ("center", p.center);
      visit ("rx", p.rx);
      visit ("ry", p.ry);
      visit ("angle", p.angle);
      visit ("border", p.border);
      visit ("proportional", p.proportional);
    }
  else if constexpr (std::is_same_v<T, gradient>)
    {
      visit ("center", p.center);
      visit ("angle", p.angle);
      visit ("width", p.width);
      visit ("curvature", p.curvature);
      visit ("sigmoid", p.sigmoid);
    }
  else if constexpr (std::is_same_v<T, mask_knot>)
    {
      visit ("point", p.point);
      visit ("radius", p.radius);
      visit ("hardness", p.hardness);
      visit ("density", p.density);
      visit ("in", p.in);
      visit ("out", p.out);
    }
  else if constexpr (std::is_same_v<T, stroke>)
    {
      visit ("knots", p.knots);
      visit ("closed", p.closed);
      if (p.linear_falloff
          || !std::is_const_v<std::remove_reference_t<decltype (p)>>)
        visit ("linear_falloff", p.linear_falloff);
    }
}

template <typename T>
concept structured
    = std::is_same_v<T, layer_source> || std::is_same_v<T, mask_point>
      || std::is_same_v<T, mask_knot> || std::is_same_v<T, ellipse>
      || std::is_same_v<T, gradient> || std::is_same_v<T, stroke>;

const std::pair<const char *, drawn_shape> shapes[]{
  { "ellipse", ellipse{} }, { "gradient", gradient{} }, { "stroke", stroke{} }
};

template <typename T> value to_value (const T &x);

value
to_value (const drawn_shape &shape)
{
  auto result
      = std::visit ([] (const auto &x) { return to_value (x); }, shape);
  std::get<record> (result).emplace ("shape", shapes[shape.index ()].first);
  return result;
}

template <typename T>
value
to_value (const T &x)
{
  if constexpr (std::is_same_v<T, bool> || std::is_same_v<T, std::string>)
    return x;
  else if constexpr (std::is_floating_point_v<T>)
    return double (x);
  else if constexpr (std::is_integral_v<T>)
    return std::int64_t (x);
  else if constexpr (requires { x->bytes; })
    {
      if (!x)
        return nullptr;
      std::string hex;
      char digits[3];
      for (auto byte : x->bytes)
        {
          std::snprintf (digits, sizeof digits, "%02x", byte);
          hex += digits;
        }
      return hex;
    }
  else if constexpr (requires { x.has_value (); })
    return x ? to_value (*x) : value (nullptr);
  else if constexpr (structured<T>)
    {
      record result;
      fields (x, [&] (const char *name, const auto &v)
                { result.emplace (name, to_value (v)); });
      return result;
    }
  else if constexpr (requires { x.value; })
    return x.value;
  else
    {
      list items;
      for (const auto &sample : x)
        items.push_back (to_value (sample));
      return items;
    }
}

[[noreturn]] void
mistyped (const std::string &name)
{
  reject ("invalid value for " + name);
}

template <typename T>
void from_value (const std::string &name, const value &v, T &x);

void
from_value (const std::string &name, const value &v, drawn_shape &shape)
{
  const auto *given = v.as<record> ();
  if (!given)
    mistyped (name);
  auto rest = *given;
  const auto node = rest.extract ("shape");
  const auto *kind
      = node.empty () ? nullptr : node.mapped ().as<std::string> ();
  const auto it = std::ranges::find_if (
      shapes, [&] (const auto &s) { return kind && *kind == s.first; });
  if (it == std::end (shapes))
    mistyped (name);
  shape = it->second;
  std::visit ([&] (auto &x)
                { from_value (name, value (std::move (rest)), x); }, shape);
}

template <typename T>
void
from_value (const std::string &name, const value &v, T &x)
{
  if constexpr (std::is_same_v<T, bool> || std::is_same_v<T, std::string>)
    {
      const auto *found = v.as<T> ();
      if (!found)
        mistyped (name);
      x = *found;
    }
  else if constexpr (std::is_same_v<T, float>)
    {
      const auto found = number (v);
      if (!found || !std::isfinite (float (*found)))
        mistyped (name);
      x = float (*found);
    }
  else if constexpr (std::is_integral_v<T>)
    {
      const auto *found = v.as<std::int64_t> ();
      if (!found || !std::in_range<T> (*found))
        mistyped (name);
      x = T (*found);
    }
  else if constexpr (requires { x->bytes; })
    {
      // assets enter a catalog with the edit that owns them, never by
      // reference
      if (!v.as<std::nullptr_t> ())
        reject (name + " names an asset, which scripts can only clear");
      x.reset ();
    }
  else if constexpr (requires { x.has_value (); })
    {
      if (v.as<std::nullptr_t> ())
        x.reset ();
      else
        from_value (name, v, x.emplace ());
    }
  else if constexpr (structured<T>)
    {
      const auto *given = v.as<record> ();
      if (!given)
        mistyped (name);
      auto rest = *given;
      fields (x,
              [&] (const char *part, auto &field)
                {
                  if (const auto node = rest.extract (part); !node.empty ())
                    from_value (name, node.mapped (), field);
                });
      if (!rest.empty ())
        mistyped (name);
    }
  else if constexpr (requires { x.value; })
    from_value (name, v, x.value);
  else
    {
      const auto *items = v.as<list> ();
      if (!items)
        mistyped (name);
      if constexpr (requires { x.resize (0); })
        x.resize (items->size ());
      if (items->size () != x.size ())
        mistyped (name);
      for (std::size_t i = 0; i < x.size (); ++i)
        from_value (name, (*items)[i], x[i]);
    }
}

const char *
type_name (const value &v)
{
  constexpr const char *types[]{ "null",   "boolean", "integer", "number",
                                 "string", "array",   "object" };
  return types[v.index ()];
}

value field_text (const field_spec &spec, const field_value &v);

record
field_texts (std::span<const field_spec> specs, const operation_fields &values)
{
  record result;
  for (const auto &spec : specs)
    result.emplace (spec.key, field_text (spec, values.at (spec.key)));
  return result;
}

value
field_text (const field_spec &spec, const field_value &v)
{
  if (const auto *i = std::get_if<std::int32_t> (&v);
      i && !spec.choices.empty ())
    return spec.choices.at (*i);
  return std::visit (
      [&] (const auto &x) -> value
        {
          if constexpr (std::is_same_v<std::remove_cvref_t<decltype (x)>,
                                       std::vector<operation_record>>)
            {
              list entries;
              for (const auto &entry : x)
                entries.push_back (field_texts (spec.record, entry.fields));
              return entries;
            }
          else
            return to_value (x);
        },
      v);
}

void set_field (const field_spec &spec, const value &v, field_value &field);

// takes the named fields out of the changes
void
set_fields (std::span<const field_spec> specs, record &changes,
            operation_fields &values)
{
  for (const auto &spec : specs)
    if (const auto node = changes.extract (spec.key); !node.empty ())
      set_field (spec, node.mapped (), values.at (spec.key));
}

void
set_field (const field_spec &spec, const value &v, field_value &field)
{
  const auto *label = v.as<std::string> ();
  if (label && !spec.choices.empty ())
    {
      const auto it
          = std::ranges::find (spec.choices, std::string_view (*label));
      if (it == spec.choices.end ())
        mistyped (spec.key);
      field = std::int32_t (it - spec.choices.begin ());
      return;
    }
  std::visit (
      [&] (auto &x)
        {
          if constexpr (std::is_same_v<std::remove_cvref_t<decltype (x)>,
                                       std::vector<operation_record>>)
            {
              const auto *entries = v.as<list> ();
              if (!entries)
                mistyped (spec.key);
              x.assign (entries->size (), { defaults (spec.record) });
              for (std::size_t i = 0; i < x.size (); ++i)
                {
                  const auto *given = (*entries)[i].as<record> ();
                  if (!given)
                    mistyped (spec.key);
                  auto rest = *given;
                  set_fields (spec.record, rest, x[i].fields);
                  if (!rest.empty ())
                    reject (std::string (spec.key) + " has no field "
                            + rest.begin ()->first);
                }
            }
          else
            from_value (spec.key, v, x);
        },
      field);
}

list
field_schema (std::span<const field_spec> specs)
{
  list published;
  for (const auto &f : specs)
    {
      const auto original = field_text (f, f.initial);
      record field{ { "name", f.key },
                    { "label", f.label },
                    { "type", type_name (original) },
                    { "default", original } };
      if (!f.choices.empty ())
        {
          list choices;
          for (const auto *choice : f.choices)
            choices.push_back (choice);
          field.emplace ("choices", std::move (choices));
        }
      else if (std::holds_alternative<float> (f.initial)
               || std::holds_alternative<std::int32_t> (f.initial))
        {
          field.emplace ("min", f.min);
          field.emplace ("max", f.max);
        }
      if (!f.record.empty ())
        field.emplace ("entries", field_schema (f.record));
      published.push_back (std::move (field));
    }
  return published;
}
}

settings
default_settings (std::string_view name)
{
  if (!find_operation (name))
    throw rejection (outcome::unavailable, "operation " + std::string (name)
                                               + " is not part of this build");
  return defaults (name);
}

value
describe (const settings &params)
{
  return field_texts (operation (params.name).fields, params.fields);
}

record
describe (const instance &item)
{
  record result{ { "instance", item.id.value },
                 { "operation", item.params.name },
                 { "enabled", item.enabled },
                 { "opacity", double (item.opacity) },
                 { "fields", describe (item.params) } };
  if (!item.name.empty ())
    result.emplace ("name", item.name);
  if (item.coverage)
    result.emplace ("mask", item.coverage->value);
  return result;
}

value
operation_schema (std::string_view name)
{
  const auto &spec = operation (default_settings (name).name);
  return record{ { "operation", spec.name },
                 { "label", spec.label },
                 { "fields", field_schema (spec.fields) } };
}

settings
patch (settings params, const record &changes)
{
  auto remaining = changes;
  operation_fields patch;
  for (const auto &[key, value] : changes)
    if (const auto it = params.fields.find (key); it != params.fields.end ())
      patch.insert (*it);
  set_fields (operation (params.name).fields, remaining, patch);
  params.patch (patch);
  if (!remaining.empty ())
    reject (params.name + " has no field " + remaining.begin ()->first);
  if (!valid_operation (params))
    reject ("a field is outside its range, see module_schema");
  return params;
}

static instance_id
_instance (const record &change, std::string_view name)
{
  const auto *id = find<std::int64_t> (change, name);
  if (!id)
    reject (std::string (name) + " must be an instance ID");
  return instance_id{ *id };
}

void
change (edit_session &session, edit_actions &actions, const list &changes,
        const edit_session *live)
{
  const auto send = [&] (edit_command command)
    {
      if (actions.send (session.id (), std::move (command))
          == action_result::rejected)
        reject ("the edit does not accept this change");
    };
  for (const auto &entry : changes)
    {
      const auto *c = entry.as<record> ();
      if (!c)
        reject ("each change must be an object");
      for (const auto &[key, unused] : *c)
        if (key != "instance" && key != "operation" && key != "fields"
            && key != "enabled" && key != "opacity" && key != "name"
            && key != "before" && key != "remove")
          reject ("unknown change property " + key);

      const auto root = session.current ();
      const auto &stack = root->stack;
      const auto fields = get<record> (*c, "fields");
      const auto before = find<std::int64_t> (*c, "before")
                              ? std::optional (_instance (*c, "before"))
                              : std::nullopt;
      if (!c->contains ("instance"))
        {
          const auto name = get<std::string> (*c, "operation");
          if (name.empty ())
            reject ("name an instance to change or an operation to add");
          // dormant controls and redo branches reserve IDs outside the draft
          auto id = checked (session.next_instance ());
          if (live)
            id = std::max (id, checked (live->next_instance ()));
          instance item{ id, patch (default_settings (name), fields),
                         get (*c, "enabled", true) };
          item.opacity = float (
              number (c->contains ("opacity") ? c->at ("opacity") : value (1.))
                  .value_or (-1));
          item.name = get<std::string> (*c, "name");
          item.name_edited = !item.name.empty ();
          if (before)
            send (add_instance{ std::move (item), before });
          else
            send (add_default{ std::move (item) });
          continue;
        }

      const auto id = _instance (*c, "instance");
      const auto item = std::ranges::find (stack, id, &instance::id);
      if (item == stack.end ())
        reject ("no instance " + std::to_string (id.value));
      if (const auto *name = find<std::string> (*c, "operation");
          name && *name != item->params.name)
        reject ("instance " + std::to_string (id.value) + " is "
                + item->params.name);
      if (c->contains ("name"))
        reject ("an existing instance cannot be renamed yet");
      if (get (*c, "remove", false))
        {
          send (delete_instance{ id });
          continue;
        }
      if (!fields.empty ())
        send (replace_settings{ .target = id,
                                .params = patch (item->params, fields),
                                .enable = activation::preserve });
      if (const auto *enabled = find<bool> (*c, "enabled"))
        send (set_enabled{ id, *enabled });
      if (c->contains ("opacity"))
        send (set_blend{ .target = id,
                         .opacity
                         = float (number (c->at ("opacity")).value_or (-1)),
                         .mode = item->mode,
                         .gain_ev = item->blend_ev,
                         .enable = activation::preserve });
      if (c->contains ("before"))
        send (reorder{ id, before });
    }
}
}
