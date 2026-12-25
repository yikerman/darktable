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
constexpr const char *methods[]{
  "ppg",         "amaze",        "vng4",       "rcd",
  "lmmse",       "rcd_dual",     "amaze_dual", "vng",
  "markesteijn", "markesteijn3", "fdc",        "markesteijn_dual",
  "monochrome",  "photosites"
};
constexpr const char *greens[]{ "none", "local", "full", "both" };

std::span<const char *const>
names (reconstruction)
{
  return methods;
}
std::span<const char *const>
names (green_match)
{
  return greens;
}

// one list of authored fields serves reading, writing and the published schema
void
fields (auto &params, auto visit)
{
  using T = std::remove_cvref_t<decltype (params)>;
  auto &p = params;
  if constexpr (std::is_same_v<T, exposure>)
    {
      visit ("ev", p.ev);
      visit ("black", p.black);
      visit ("compensate_bias", p.compensate_bias);
      visit ("compensate_highlights", p.compensate_highlights);
      visit ("deflicker", p.deflicker);
      visit ("percentile", p.percentile);
      visit ("target", p.target);
    }
  else if constexpr (std::is_same_v<T, color_contrast>)
    {
      visit ("a_scale", p.a_scale);
      visit ("a_offset", p.a_offset);
      visit ("b_scale", p.b_scale);
      visit ("b_offset", p.b_offset);
      visit ("unbound", p.unbound);
    }
  else if constexpr (std::is_same_v<T, white_balance>)
    visit ("gains", p.gains);
  else if constexpr (std::is_same_v<T, calibration>)
    visit ("illuminant", p.illuminant);
  else if constexpr (std::is_same_v<T, overlay>)
    {
      visit ("revision", p.revision);
      visit ("through", p.through);
    }
  else if constexpr (std::is_same_v<T, sigmoid_settings>)
    {
      visit ("contrast", p.contrast);
      visit ("skew", p.skew);
      visit ("white", p.white);
      visit ("black", p.black);
    }
  else if constexpr (std::is_same_v<T, blur>)
    visit ("radius", p.radius);
  else if constexpr (std::is_same_v<T, seeded_noise>)
    {
      visit ("seed", p.seed);
      visit ("amplitude", p.amplitude);
    }
  else if constexpr (std::is_same_v<T, clone_patch>)
    {
      visit ("x", p.x);
      visit ("y", p.y);
      visit ("width", p.width);
      visit ("height", p.height);
      visit ("source_x", p.source_x);
      visit ("source_y", p.source_y);
    }
  else if constexpr (std::is_same_v<T, demosaic>)
    {
      visit ("method", p.method);
      visit ("greens", p.greens);
      visit ("median", p.median);
      visit ("dual_threshold", p.dual_threshold);
      visit ("smooth", p.smooth);
      visit ("refine", p.refine);
      visit ("fdc_iso", p.fdc_iso);
      visit ("sharpen", p.sharpen);
      visit ("radius", p.radius);
      visit ("sensitivity", p.sensitivity);
      visit ("boost", p.boost);
      visit ("center", p.center);
      visit ("iterations", p.iterations);
      visit ("gain_map", p.gain_map);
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
    }
}

template <typename T>
concept geometry
    = std::is_same_v<T, mask_point> || std::is_same_v<T, mask_knot>
      || std::is_same_v<T, ellipse> || std::is_same_v<T, gradient>
      || std::is_same_v<T, stroke>;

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
  else if constexpr (std::is_enum_v<T>)
    return names (x)[std::size_t (x)];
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
  else if constexpr (geometry<T>)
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
  else if constexpr (std::is_enum_v<T>)
    {
      const auto choices = names (x);
      const auto *text = v.as<std::string> ();
      const auto it
          = text ? std::ranges::find (choices, std::string_view (*text))
                 : choices.end ();
      if (it == choices.end ())
        mistyped (name);
      x = T (it - choices.begin ());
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
  else if constexpr (geometry<T>)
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

struct core_operation
{
  const char *name;
  settings initial;
};

const core_operation core[]{ { "rawprepare", raw_prepare{} },
                             { "temperature", white_balance{} },
                             { "demosaic", demosaic{} },
                             { "exposure", exposure{} },
                             { "calibration", calibration{} },
                             { "overlay", overlay{} },
                             { "colorcontrast", color_contrast{} },
                             { "sigmoid", sigmoid_settings{} },
                             { "blur", blur{} },
                             { "noise", seeded_noise{ 0, 0 } },
                             { "clone", clone_patch{ 0, 0, 1, 1, 0, 0 } } };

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

constexpr std::pair<const char *, exposure_field> exposure_fields[]{
  { "ev", exposure_field::ev },
  { "black", exposure_field::black },
  { "compensate_bias", exposure_field::compensate_bias },
  { "compensate_highlights", exposure_field::compensate_highlights },
  { "deflicker", exposure_field::deflicker },
  { "percentile", exposure_field::percentile },
  { "target", exposure_field::target }
};
}

const char *
operation_name (const settings &params)
{
  if (const auto *local = std::get_if<operation_values> (&params))
    return local->name.c_str ();
  for (const auto &op : core)
    if (op.initial.index () == params.index ())
      return op.name;
  throw std::logic_error ("unnamed operation");
}

std::vector<std::string>
operation_names ()
{
  std::vector<std::string> result;
  for (const auto &op : core)
    result.push_back (op.name);
  for (const auto *spec : operations ())
    result.push_back (spec->name);
  return result;
}

settings
default_settings (std::string_view name)
{
  for (const auto &op : core)
    if (op.name == name)
      return op.initial;
  const auto found
      = std::ranges::find (operations (), name, &operation_spec::name);
  if (found == operations ().end ())
    throw rejection (outcome::unavailable, "operation " + std::string (name)
                                               + " is not part of this build");
  return defaults (name);
}

value
describe (const settings &params)
{
  record result;
  std::visit (
      [&] (const auto &p)
        {
          if constexpr (std::is_same_v<std::remove_cvref_t<decltype (p)>,
                                       operation_values>)
            result = field_texts (operation (p.name).fields, p.fields);
          else
            fields (p, [&] (const char *name, const auto &x)
                      { result.emplace (name, to_value (x)); });
        },
      params);
  return result;
}

record
describe (const instance &item)
{
  record result{ { "instance", item.id.value },
                 { "operation", operation_name (item.params) },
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
  const auto initial = default_settings (name);
  record result{ { "operation", std::string (name) } };
  list published;
  if (std::holds_alternative<operation_values> (initial))
    {
      const auto &spec = operation (name);
      result.emplace ("label", spec.label);
      published = field_schema (spec.fields);
    }
  else
    {
      const auto listed = describe (initial);
      for (const auto &[key, original] : *listed.as<record> ())
        {
          record field{ { "name", key },
                        { "type", type_name (original) },
                        { "default", original } };
          if (name == "demosaic" && (key == "method" || key == "greens"))
            {
              list choices;
              for (const auto *choice :
                   key == "method" ? std::span<const char *const> (methods)
                                   : greens)
                choices.push_back (choice);
              field.emplace ("choices", std::move (choices));
            }
          published.push_back (std::move (field));
        }
    }
  result.emplace ("fields", std::move (published));
  return result;
}

settings
patch (settings params, const record &changes, exposure_facts facts)
{
  auto remaining = changes;
  std::visit (
      [&] (auto &p)
        {
          using T = std::remove_cvref_t<decltype (p)>;
          if constexpr (std::is_same_v<T, operation_values>)
            {
              set_fields (operation (p.name).fields, remaining, p.fields);
              if (remaining.empty () && !valid_operation (p))
                reject ("a field is outside its range, see module_schema");
            }
          else if constexpr (std::is_same_v<T, exposure>)
            {
              // the editor's rule for coupled black and white points also
              // applies here
              for (const auto &[name, field] : exposure_fields)
                {
                  const auto node = remaining.extract (name);
                  if (node.empty ())
                    continue;
                  const auto *flag = node.mapped ().template as<bool> ();
                  const bool logical = field != exposure_field::ev
                                       && field != exposure_field::black
                                       && field != exposure_field::percentile
                                       && field != exposure_field::target;
                  const auto wanted = flag ? std::optional<double> (*flag)
                                           : number (node.mapped ());
                  if (!wanted || logical != bool (flag))
                    mistyped (name);
                  const auto next
                      = change_exposure (p, field, float (*wanted), facts);
                  if (!next)
                    reject (std::string (name) + " needs a RAW original");
                  if (exposure_value (*next, field) != float (*wanted))
                    reject (std::string (name) + " is outside its range");
                  p = *next;
                }
            }
          else
            fields (p,
                    [&] (const char *name, auto &x)
                      {
                        if (const auto node = remaining.extract (name);
                            !node.empty ())
                          from_value (name, node.mapped (), x);
                      });
        },
      params);
  if (!remaining.empty ())
    reject (std::string (operation_name (params)) + " has no field "
            + remaining.begin ()->first);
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
        exposure_facts facts)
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
          instance item{ { 1 },
                         patch (default_settings (name), fields, facts),
                         get (*c, "enabled", true) };
          // undone branches keep their instance IDs
          for (const auto &past : session.revisions ())
            for (const auto &used : past->stack)
              item.id.value = std::max (item.id.value, used.id.value + 1);
          for (const auto &used : stack)
            item.id.value = std::max (item.id.value, used.id.value + 1);
          item.opacity = float (
              number (c->contains ("opacity") ? c->at ("opacity") : value (1.))
                  .value_or (-1));
          item.name = get<std::string> (*c, "name");
          auto place = before;
          const auto *local = std::get_if<operation_values> (&item.params);
          if (!place && local && operation (name).model == color_model::none)
            for (const auto &used : stack)
              if (std::holds_alternative<demosaic> (used.params))
                place = used.id;
          send (add_instance{ std::move (item), place });
          continue;
        }

      const auto id = _instance (*c, "instance");
      const auto item = std::ranges::find (stack, id, &instance::id);
      if (item == stack.end ())
        reject ("no instance " + std::to_string (id.value));
      if (const auto *name = find<std::string> (*c, "operation");
          name && *name != operation_name (item->params))
        reject ("instance " + std::to_string (id.value) + " is "
                + operation_name (item->params));
      if (c->contains ("name"))
        reject ("an existing instance cannot be renamed yet");
      if (get (*c, "remove", false))
        {
          send (delete_instance{ id });
          continue;
        }
      if (!fields.empty ())
        send (replace_settings{ id, patch (item->params, fields, facts) });
      if (const auto *enabled = find<bool> (*c, "enabled"))
        send (set_enabled{ id, *enabled });
      if (c->contains ("opacity"))
        send (set_blend{ id, float (number (c->at ("opacity")).value_or (-1)),
                         item->mode, item->space, item->blend_ev });
      if (c->contains ("before"))
        send (reorder{ id, before });
    }
}
}
