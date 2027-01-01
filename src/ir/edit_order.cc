/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ir/edit_order.h"
#include "core/decoded_image.h"
#include "ir/operation_definition.hpp"
#include "ir/sensor_prefix.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <deque>
#include <limits>
#include <ranges>
#include <set>
#include <utility>

namespace dt
{
std::string
explain (const edit_error &error)
{
  constexpr const char *problems[]{
    "invalid original, working space, output or number of parts",
    "unknown image operation",
    "invalid settings",
    "missing fact",
    "an operation cannot read the picture at its place",
    "invalid blending",
    "a layer needs a complete stage before it",
    "missing instance",
    "duplicate instance",
    "invalid mask",
    "mask unavailable at this stage",
    "missing mask",
    "duplicate mask",
    "a mask comes after its reader",
    "a mask contains itself",
    "no identities are left",
    "invalid geometry"
  };
  if (error.reason)
    return error.reason;
  if (error.fact)
    return error.operation + " needs " + error.fact;
  std::string text = "invalid edit: ";
  text += problems[std::size_t (error.what)];
  if (!error.operation.empty ())
    text += ", " + error.operation;
  if (error.instance)
    text += ", instance " + std::to_string (error.instance->value);
  if (error.mask)
    text += ", mask " + std::to_string (error.mask->value);
  return text;
}

namespace
{
constexpr std::size_t max_items = 65536;

bool
_finite (float x)
{
  return std::isfinite (x);
}

bool
_unit (float x)
{
  return x >= 0 && x <= 1;
}

bool
_plain (const std::string &text, std::size_t limit)
{
  return text.size () <= limit && text.find ('\0') == text.npos;
}

bool
_valid (guide side)
{
  return side == guide::input || side == guide::candidate;
}

bool
_valid (const refinement &r)
{
  return _valid (r.from) && r.feather >= 0 && r.feather <= 1000 && r.blur >= 0
         && r.blur <= 1000 && _unit (std::abs (r.contrast))
         && _unit (std::abs (r.brightness)) && _unit (std::abs (r.details));
}

bool
_valid (const mask &m)
{
  if (!_unit (m.opacity) || !_valid (m.refine) || !_plain (m.name, 1024))
    return false;
  if (const auto shape = drawing (m))
    return valid_shape (*shape);
  if (auto *p = std::get_if<parametric> (&m.value))
    return p->component >= mask_channel::gray
           && p->component <= mask_channel::lab_hue
           && p->view >= range_view::automatic && p->view <= range_view::both
           && p->boost >= 0 && p->boost <= (p->adjustable () ? 18 : 0)
           && std::ranges::all_of (
               p->bands,
               [] (const mask_band &band)
                 {
                   return std::ranges::all_of (band.limits, _finite)
                          && std::ranges::is_sorted (band.limits);
                 });
  if (auto *group = std::get_if<mask_group> (&m.value))
    return group->combine >= DT_MASKS_COMBINE_MAXIMUM
           && group->combine <= DT_MASKS_COMBINE_SCREEN
           && _plain (group->note, 63) && group->members.size () <= max_items
           && std::ranges::all_of (
               group->members,
               [] (const mask_member &child)
                 {
                   return _unit (child.opacity) && _valid (child.refine)
                          && child.combine >= DT_MASKS_COMBINE_REPLACE
                          && child.combine <= DT_MASKS_COMBINE_SCREEN;
                 });
  if (auto *v = std::get_if<float> (&m.value))
    return _unit (*v);
  if (auto *t = std::get_if<threshold> (&m.value))
    return _valid (t->from) && t->component >= channel::red
           && t->component <= channel::blue && _finite (t->minimum);
  return true;
}

bool
_sensor_mask (const mask &part)
{
  const auto available = [] (const refinement &r)
    {
      return r.feather == 0 && r.details == 0 && r.brightness == 0
             && r.contrast == 0;
    };
  if (!available (part.refine))
    return false;
  if (const auto *group = std::get_if<mask_group> (&part.value))
    return std::ranges::all_of (group->members, available,
                                &mask_member::refine);
  return !std::holds_alternative<threshold> (part.value)
         && !std::holds_alternative<parametric> (part.value);
}

bool
_valid_document (const edit &image)
{
  const auto &t = image.output;
  const auto &[kind, recorded] = image.input;
  const auto &c = image.color;
  return kind >= input_kind::rgb && kind <= input_kind::linear_raw
         && recorded >= sensor_color::unknown
         && recorded <= sensor_color::as_shot
         && (image.input.color_sensor () || recorded == sensor_color::as_shot)
         && assignable (c.profile, image.input)
         && c.icc.has_value () == (c.profile == DT_COLORSPACE_FILE)
         && c.gamut >= color_gamut::unlimited && c.gamut <= color_gamut::srgb
         && linear_working (image.working)
         && dt_color_output_supported (t.type)
         && strnlen (t.filename, sizeof (t.filename)) < sizeof (t.filename)
         && t.intent >= DT_INTENT_PERCEPTUAL && t.intent < DT_INTENT_LAST
         && (t.bpc == 0 || t.bpc == 1) && t.peak >= 0
         && t.peak <= DT_HDR_PQ_PEAK_NITS
         && image.output_profile.has_value ()
                == bool (dt_color_target_uses_profile (t.type));
}

// the rules of a stack with its masks. a fragment has no original, so it
// starts with rgb and follows no fact
struct checker
{
  const std::vector<instance> &stack;
  const std::map<mask_id, mask> &masks;
  std::optional<input_traits> original;
  std::vector<bound_operation> operations{};
  std::vector<mask_id> children_first{};
  std::map<instance_id, std::size_t> position{};
  std::size_t rgb_start = 0; // the first step that gives rgb

  edit_error
  at (edit_problem what, const instance &item) const
  {
    return { what, item.id, {}, item.params.name };
  }

  std::optional<edit_error>
  steps ()
  {
    std::set<const operation_spec *> singles;
    const auto source = original ? original->kind : input_kind::rgb;
    auto now = picture_of (source);
    for (std::size_t i = 0; i < stack.size (); ++i)
      {
        const instance &item = stack[i];
        if (!position.emplace (item.id, i).second)
          return at (edit_problem::duplicate_instance, item);
        if (!find_operation (item.params.name))
          return at (edit_problem::unknown_operation, item);
        auto op = bind_operation (item.params);
        if (!op || !_plain (item.name, max_instance_name_bytes)
            || (item.name_edited && item.name.empty ()))
          return at (edit_problem::settings, item);
        const auto &spec = *op->spec;
        if (!spec.can_store_multiple () && !singles.insert (&spec).second)
          return at (edit_problem::duplicate_instance, item);
        const auto formats = spec.formats (source);
        if (formats.reads != now
            && (original || (!spec.sensor_blend && !spec.adapt_mosaic)))
          return at (edit_problem::wrong_picture, item);
        if (original)
          if (const auto *fact = op->lacks (*original))
            {
              auto error = at (edit_problem::missing_fact, item);
              error.fact = fact;
              return error;
            }
        // a style with a dual-format operation can be applied to either
        // original. the destination decides which modes fit
        const bool rgb = formats.reads == picture::rgb;
        const bool sensor = spec.sensor_blend && (!original || !rgb);
        const bool supported
            = (rgb && spec.preserves_frame () && supports_blend (item.mode))
              || (sensor && item.blend_ev == 0
                  && supports_blend (item.mode, true));
        if (!_unit (item.opacity) || !(std::abs (item.blend_ev) <= 18)
            || (item.has_blend () && !supported))
          return at (edit_problem::blending, item);
        if (formats.gives != formats.reads)
          {
            if (!item.enabled)
              return at (edit_problem::wrong_picture, item);
            now = formats.gives;
            rgb_start = i;
          }
        if (const auto *layer = layer_of (item.params);
            layer && !layer->revision
            && (layer->through || !spec.filter_layer
                || !spec.filter_layer (item.params)))
          {
            const auto stage = layer->through ? position.find (*layer->through)
                                              : position.end ();
            if (stage == position.end () || stage->second < rgb_start
                || stage->second >= i)
              return at (edit_problem::layer, item);
          }
        operations.push_back (*std::move (op));
      }
    if (now != picture::rgb)
      return edit_error{ edit_problem::wrong_picture };
    return {};
  }

  std::optional<edit_error>
  reference (mask_id id, instance_id reader) const
  {
    const auto it = masks.find (id);
    if (it == masks.end ())
      return edit_error{ edit_problem::missing_mask, reader, id };
    if (position.at (it->second.producer) > position.at (reader))
      return edit_error{ edit_problem::forward_mask, reader, id };
    return {};
  }

  std::optional<edit_error>
  coverage ()
  {
    // whether the original is rgb, so that the first step reads it as well
    const bool rgb_input = !original || original->kind == input_kind::rgb;
    // producer order is independent of enablement. even a bypassed blend may
    // have a demanded side output, and disabled settings must still round-trip
    std::map<mask_id, std::size_t> users;
    for (const auto &[id, part] : masks)
      {
        const auto producer = position.find (part.producer);
        if (producer == position.end ())
          return edit_error{ edit_problem::missing_instance, part.producer,
                             id };
        if (!_valid (part))
          return edit_error{ edit_problem::mask_values, part.producer, id };
        const auto i = producer->second;
        const auto &spec = *operations[i].spec;
        const bool mosaic
            = spec.formats (original ? original->kind : input_kind::rgb).gives
              == picture::mosaic;
        const bool raster
            = std::holds_alternative<operation_raster> (part.value);
        const bool eligible = spec.sensor_blend || spec.writes_raster;
        if ((raster && !spec.writes_raster)
            || (mosaic && (!eligible || !_sensor_mask (part)))
            || (!rgb_input && i == rgb_start && part.reads (guide::input)))
          return edit_error{ edit_problem::mask_stage, part.producer, id };
        users.emplace (id, 0);
      }
    for (const instance &item : stack)
      if (item.coverage)
        if (auto error = reference (*item.coverage, item.id))
          return error;
    for (const auto &[id, part] : masks)
      if (const auto *group = std::get_if<mask_group> (&part.value))
        for (const auto &member : group->members)
          {
            if (auto error = reference (member.child, part.producer))
              return error;
            ++users.at (member.child);
          }

    // peel groups from the outside in, including detached forms. this avoids
    // recursion on an untrusted document and visits each shared subtree once
    auto &ready = children_first;
    for (auto [id, count] : users)
      if (!count)
        ready.push_back (id);
    for (std::size_t i = 0; i < ready.size (); ++i)
      if (const auto *group
          = std::get_if<mask_group> (&masks.at (ready[i]).value))
        for (const auto &member : group->members)
          if (--users.at (member.child) == 0)
            ready.push_back (member.child);
    if (ready.size () != users.size ())
      return edit_error{ edit_problem::cyclic_mask };
    std::ranges::reverse (ready);
    return {};
  }

  std::optional<edit_error>
  operator() ()
  {
    if (stack.size () > max_items || masks.size () > max_items)
      return edit_error{ edit_problem::document };
    if (auto error = steps ())
      return error;
    return coverage ();
  }
};
}

bool
assignable (dt_colorspaces_color_profile_type_t type,
            const input_traits &original)
{
  if (type == DT_COLORSPACE_NONE)
    return true;
  // a profile has three channels
  if (original.kind == input_kind::monochrome
      || original.kind == input_kind::four_color)
    return false;
  if (type == DT_COLORSPACE_FILE || builtin_input (type))
    return true;
  return original.color_sensor ()
         && (type == DT_COLORSPACE_DNG_LOOK
             || type == DT_COLORSPACE_STANDARD_MATRIX
             || type == DT_COLORSPACE_ENHANCED_MATRIX
             || type == DT_COLORSPACE_VENDOR_MATRIX
             || type == DT_COLORSPACE_ALTERNATE_MATRIX);
}

bool
valid_edit::needs_working (std::size_t index) const
{
  const auto &spec = *operations ()[index].spec;
  const auto *layer = layer_of (data->image.stack[index].params);
  return spec.formats (data->image.input.kind).model != color_model::rgb
         || (layer && layer->revision)
         || std::ranges::any_of (
             dt::operations (), [&] (const operation_spec *op)
               { return op->input_transfer && spec.order > op->order; });
}

source_geometry
geometry_of (const operation_frame &original)
{
  const auto &facts = *original.facts;
  return { original.bounds, facts.active, facts.exif_orientation,
           facts.fuji_rotation_pos };
}

static std::size_t
_checked_prefix (const valid_edit &image)
{
  const auto ops = image.operations ();
  for (auto i = ops.size (); i; --i)
    if (ops[i - 1].spec->frame_error && image->stack[i - 1].enabled)
      return i;
  return 0;
}

bool
requires_frame (const valid_edit &image)
{
  return _checked_prefix (image) != 0;
}

edit_change
check_frame (const valid_edit &image, const source_geometry &source)
{
  const auto count = _checked_prefix (image);
  if (!count)
    return image;
  if (!source.bounds.width)
    return std::unexpected (
        edit_error{ .what = edit_problem::geometry,
                    .reason = N_ ("the original frame is unknown - make the "
                                  "original available and use 'refresh EXIF' "
                                  "in the lighttable") });
  // geometry depends on the sampling pattern, not the file encoding
  input_facts facts{ .decoder = image_decoder::tiff,
                     .full = source.bounds,
                     .active = source.active,
                     .exif_orientation = source.orientation,
                     .fuji_rotation_pos = source.fuji_rotation_pos };
  switch (image->input.kind)
    {
    case input_kind::rgb:
      break;
    case input_kind::four_color:
      facts.fourth.emplace ();
      [[fallthrough]];
    case input_kind::bayer:
      facts.decoder = image_decoder::bayer;
      break;
    case input_kind::xtrans:
      facts.decoder = image_decoder::xtrans;
      break;
    case input_kind::monochrome:
      facts.decoder = image_decoder::monochrome;
      break;
    case input_kind::linear_raw:
      facts.decoder = image_decoder::linear_raw;
      break;
    }
  operation_frame frame{ tag<space::input> (source.bounds), 1, &facts };
  const auto ops = image.operations ();
  for (std::size_t i = 0; i < count; ++i)
    {
      const auto &item = image->stack[i];
      if (!item.enabled)
        continue;
      const auto &op = ops[i];
      if (op.spec->frame_error)
        if (const auto *reason = op.spec->frame_error (op.settings, frame))
          return std::unexpected (edit_error{ .what = edit_problem::geometry,
                                              .instance = item.id,
                                              .operation = item.params.name,
                                              .reason = reason });
      if (i + 1 < count && !op.spec->fixed_bounds)
        frame.bounds = next (op.geometry (frame).bounds);
    }
  return image;
}

std::size_t
first_rgb (const edit &image)
{
  const auto first = std::ranges::find_if (
      image.stack,
      [&] (const instance &item)
        {
          return operation (item.params.name).formats (image.input.kind).reads
                 == picture::rgb;
        });
  return first - image.stack.begin ();
}

std::size_t
valid_edit::working_start () const
{
  const auto &image = **this;
  if (image.input.kind == input_kind::rgb)
    return 0;
  const auto ops = operations ();
  const auto first = sensor_end (image);

  // a manual transfer extends the camera RGB prefix up to the first
  // working-space edit or layer from another photograph
  for (std::size_t i = first; i < ops.size (); ++i)
    if (ops[i].spec->input_transfer && image.stack[i].enabled)
      {
        for (std::size_t j = first; j < i; ++j)
          if (image.stack[j].enabled && needs_working (j))
            return j;
        return i + 1;
      }
  return first;
}

std::expected<valid_edit, edit_error>
validate_order (edit image)
{
  if (!_valid_document (image))
    return std::unexpected (edit_error{ edit_problem::document });
  checker check{ image.stack, image.masks, image.input };
  if (auto error = check ())
    return std::unexpected (*std::move (error));
  return valid_edit ({ std::move (image), std::move (check.operations),
                       std::move (check.children_first) });
}

module_order
order_of (const edit_fragment &parts)
{
  module_order order;
  for (const auto &item : parts.stack)
    order.emplace_back (item.params.name, item.name);
  return order;
}

// reorder only the RGB slots named by the source. Extra instances keep
// their relative order at the last matching position
static void
_arrange (std::vector<instance> &stack, const module_order &order,
          input_kind kind)
{
  if (order.empty ())
    return;
  std::map<module_order::value_type, std::deque<std::size_t>> ranks;
  std::map<std::string, std::size_t> last;
  for (std::size_t i = 0; i < order.size (); ++i)
    {
      ranks[order[i]].push_back (i);
      last[order[i].first] = i;
    }
  std::vector<std::size_t> slots;
  std::vector<std::pair<std::size_t, instance>> items;
  for (std::size_t i = 0; i < stack.size (); ++i)
    {
      auto &item = stack[i];
      const auto found = last.find (item.params.name);
      if (found == last.end ()
          || operation (item.params.name).formats (kind).reads != picture::rgb)
        continue;
      auto &matches = ranks[{ item.params.name, item.name }];
      auto rank = matches.empty () ? found->second : matches.front ();
      if (matches.size () > 1)
        matches.pop_front ();
      slots.push_back (i);
      items.emplace_back (rank, std::move (item));
    }
  std::ranges::stable_sort (items, {}, &decltype (items)::value_type::first);
  for (auto [slot, item] : std::views::zip (slots, items))
    stack[slot] = std::move (item.second);
}

std::expected<valid_fragment, edit_error>
validate_fragment (edit_fragment parts, fragment_choices options)
{
  if (options.order.size () > max_items)
    return std::unexpected (edit_error{ edit_problem::document });
  std::set<std::string> singles;
  for (const auto &[name, label] : options.order)
    {
      const auto *spec = find_operation (name);
      if (!spec)
        return std::unexpected (
            edit_error{ edit_problem::unknown_operation, {}, {}, name });
      if ((!spec->sensor_blend && !spec->adapt_mosaic
           && spec->formats (input_kind::rgb).reads != picture::rgb)
          || !_plain (label, max_instance_name_bytes))
        return std::unexpected (
            edit_error{ edit_problem::settings, {}, {}, name });
      if (!spec->can_store_multiple () && !singles.insert (name).second)
        return std::unexpected (
            edit_error{ edit_problem::duplicate_instance, {}, {}, name });
    }
  _arrange (parts.stack, options.order, input_kind::rgb);
  checker check{ parts.stack, parts.masks, {} };
  if (auto error = check ())
    return std::unexpected (*std::move (error));
  for (auto id : options.reset)
    if (!check.position.contains (id))
      return std::unexpected (
          edit_error{ edit_problem::missing_instance, id });
  if (options.source_mosaic)
    {
      const auto op = std::ranges::find_if (
          check.operations,
          [] (const auto &item) { return bool (item.spec->adapt_mosaic); });
      if (op == check.operations.end ()
          || op->lacks ({ *options.source_mosaic })
          || options.reset.contains (
              parts.stack[op - check.operations.begin ()].id))
        return std::unexpected (edit_error{ edit_problem::settings });
    }
  return valid_fragment (std::move (parts), std::move (options));
}

std::expected<valid_fragment, edit_error>
detach (const valid_edit &image)
{
  edit_fragment parts{ {}, image->masks };
  fragment_choices choices;
  std::set<instance_id> producers;
  for (const auto &[id, part] : parts.masks)
    producers.insert (part.producer);
  for (const auto &[item, op] :
       std::views::zip (image->stack, image.operations ()))
    if (op.spec->adapt_mosaic)
      {
        choices.source_mosaic = image->input.kind;
        parts.stack.push_back (item);
      }
    else if (op.spec->formats (image->input.kind).reads == picture::rgb
             || (op.spec->writes_raster && producers.contains (item.id))
             || (op.spec->sensor_blend
                 && (!op.spec->accepts_rgb || item.has_blend ())))
      parts.stack.push_back (item);
  return validate_fragment (std::move (parts), std::move (choices));
}

std::set<mask_id>
mask_closure (const std::map<mask_id, mask> &forms, std::vector<mask_id> roots)
{
  std::set<mask_id> result;
  while (!roots.empty ())
    {
      const auto id = roots.back ();
      roots.pop_back ();
      if (result.insert (id).second)
        if (const auto *group = std::get_if<mask_group> (&forms.at (id).value))
          for (const auto &member : group->members)
            roots.push_back (member.child);
    }
  return result;
}

edit_change
insert_instance (edit image, instance item, std::optional<instance_id> before,
                 std::map<mask_id, mask> produced)
{
  const auto to = before
                      ? std::ranges::find (image.stack, *before, &instance::id)
                      : image.stack.end ();
  if (before && to == image.stack.end ())
    return std::unexpected (
        edit_error{ edit_problem::missing_instance, before });
  image.stack.insert (to, std::move (item));
  image.masks.merge (produced);
  if (!produced.empty ())
    return std::unexpected (edit_error{
        edit_problem::duplicate_mask, {}, produced.begin ()->first });
  return validate_order (std::move (image));
}

static bool
_precedes (const operation_spec &added, const operation_spec &other,
           input_kind kind)
{
  return other.formats (kind).reads == added.formats (kind).reads
         && (other.gives != other.reads || other.order > added.order);
}

static std::optional<instance_id>
_default_place (const edit &image, const instance &item)
{
  if (const auto *added = find_operation (item.params.name))
    for (const auto &other : image.stack)
      if (const auto *spec = find_operation (other.params.name);
          spec && _precedes (*added, *spec, image.input.kind))
        return other.id;
  return {};
}

edit_change
insert_default (edit image, instance item)
{
  const auto place = _default_place (image, item);
  return insert_instance (std::move (image), std::move (item), place);
}

std::optional<std::size_t>
control_position (const valid_edit &image, const instance &item)
{
  const auto &control = operation (item.params.name);
  const auto formats = control.formats (image->input.kind);
  const auto operations = image.operations ();
  if (image->stack.size () == max_items || formats.reads != formats.gives
      || (!control.can_store_multiple ()
          && std::ranges::contains (operations, &control,
                                    &bound_operation::spec)))
    return {};
  const auto to = std::ranges::find_if (
      operations, [&] (const auto &op)
        { return _precedes (control, *op.spec, image->input.kind); });
  if (to == operations.end () && formats.reads != picture::rgb)
    return {};
  const auto index = to - operations.begin ();
  if (const auto *layer = layer_of (item.params);
      layer && !layer->revision && layer->through)
    {
      const auto first = image->stack.begin ();
      const auto source = std::ranges::find (first, first + index,
                                             *layer->through, &instance::id);
      if (source == first + index
          || operations[source - first].spec->formats (image->input.kind).gives
                 != picture::rgb)
        return {};
    }
  return index;
}

edit_change
remove_instance (edit image, instance_id id)
{
  if (!std::erase_if (image.stack,
                      [id] (const instance &item) { return item.id == id; }))
    return std::unexpected (edit_error{ edit_problem::missing_instance, id });
  std::erase_if (image.masks, [id] (const auto &entry)
                   { return entry.second.producer == id; });
  return validate_order (std::move (image));
}

edit_change
move_instance (edit image, instance_id id, std::optional<instance_id> before)
{
  auto &stack = image.stack;
  const auto from = std::ranges::find (stack, id, &instance::id);
  const auto to = before ? std::ranges::find (stack, *before, &instance::id)
                         : stack.end ();
  if (from == stack.end ())
    return std::unexpected (edit_error{ edit_problem::missing_instance, id });
  if (before && to == stack.end ())
    return std::unexpected (
        edit_error{ edit_problem::missing_instance, before });
  if (from < to)
    std::rotate (from, from + 1, to);
  if (from > to)
    std::rotate (to, from, from + 1);
  return validate_order (std::move (image));
}

// fresh identities from first on, if there are enough
template <typename Id>
static std::optional<std::map<Id, Id>>
_fresh (const std::vector<Id> &originals, Id first)
{
  if (first.value > std::numeric_limits<std::int64_t>::max ()
                        - std::int64_t (originals.size ()))
    return {};
  std::map<Id, Id> ids;
  for (const auto id : originals)
    ids.emplace (id, Id{ first.value + std::int64_t (ids.size ()) });
  return ids;
}

// only local references into the copied range change. A layer of another
// revision names instances in that revision
static std::optional<edit_error>
_remap (edit_fragment &copies,
        const std::map<instance_id, instance_id> &instances,
        const std::map<mask_id, mask> &source, mask_id first_new_mask)
{
  std::vector<mask_id> produced;
  for (const auto &[id, part] : source)
    if (instances.contains (part.producer))
      produced.push_back (id);
  const auto masks = _fresh (produced, first_new_mask);
  if (!masks)
    return edit_error{ edit_problem::identities };
  const auto renew = [] (const auto &ids, auto &id)
    {
      if (const auto it = ids.find (id); it != ids.end ())
        id = it->second;
    };
  for (const auto &[id, replacement] : *masks)
    {
      auto &part
          = copies.masks.emplace (replacement, source.at (id)).first->second;
      renew (instances, part.producer);
      if (auto *group = std::get_if<mask_group> (&part.value))
        for (auto &member : group->members)
          renew (*masks, member.child);
    }
  for (auto &item : copies.stack)
    {
      renew (instances, item.id);
      if (item.coverage)
        renew (*masks, *item.coverage);
      if (auto *layer = layer_of (item.params);
          layer && !layer->revision && layer->through)
        renew (instances, *layer->through);
    }
  return {};
}

// the taken copies replace the instances that they name
static edit_change
_copy (edit image, const std::vector<instance> &copies,
       const std::map<mask_id, mask> &source, std::size_t position,
       instance_id first_new, mask_id first_new_mask,
       const std::map<instance_id, instance_id> &taken = {},
       const fragment_choices &choices = {})
{
  std::vector<instance_id> authors;
  for (const auto &item : copies)
    if (!taken.contains (item.id))
      authors.push_back (item.id);
  auto instances = _fresh (authors, first_new);
  if (!instances)
    return std::unexpected (edit_error{ edit_problem::identities });
  instances->insert_range (taken);
  edit_fragment remapped{ copies, {} };
  if (auto error = _remap (remapped, *instances, source, first_new_mask))
    return std::unexpected (*error);
  image.masks.merge (remapped.masks);
  if (!remapped.masks.empty ())
    return std::unexpected (edit_error{
        edit_problem::duplicate_mask, {}, remapped.masks.begin ()->first });
  std::vector<instance> added;
  std::map<instance_id, std::string> edited_names;
  std::size_t after = 0;
  for (auto [original, item] : std::views::zip (copies, remapped.stack))
    {
      const bool replaces = taken.contains (original.id);
      item.mask_locked = false;
      const auto *spec = find_operation (item.params.name);
      if (spec && spec->adapt_mosaic)
        {
          if (image.input.kind == input_kind::rgb
              || image.input.kind == input_kind::linear_raw)
            continue;
          item.params = spec->adapt_mosaic (item.params, choices.source_mosaic,
                                            image.input.kind);
        }
      // the style prefix through its transfer belongs before the profile.
      // do not move an existing transfer or precede an earlier matched item
      const bool transfer = spec && spec->input_transfer;
      const bool sensor
          = !replaces && spec && position == image.stack.size ()
            && spec->formats (image.input.kind).reads == picture::mosaic;
      const auto before = transfer || sensor
                              ? (replaces ? std::optional{ item.id }
                                          : _default_place (image, item))
                              : std::nullopt;
      // an RGB style can supply a missing sensor step to an older RAW edit.
      // the other items of its prefix still belong after demosaic
      if (sensor && before)
        {
          const auto slot
              = std::ranges::find (image.stack, *before, &instance::id);
          after = std::max (after, std::size_t (slot - image.stack.begin ()))
                  + 1;
          image.stack.insert (slot, std::move (item));
          ++position;
          continue;
        }
      if (replaces)
        {
          auto &target
              = *std::ranges::find (image.stack, item.id, &instance::id);
          if (spec && spec->instances == instance_policy::saved_multiple)
            {
              // an ordered style can refer to an omitted sibling by name.
              // keep the incoming label until its position is resolved
              if (target.name_edited)
                {
                  edited_names.emplace (item.id, std::move (target.name));
                  item.name_edited = true;
                }
            }
          else if (!target.name.empty ())
            {
              item.name = target.name;
              item.name_edited = target.name_edited;
            }
          if (target.mask_locked)
            {
              item.coverage = target.coverage;
              item.blend_enabled = target.blend_enabled;
              item.mask_locked = true;
            }
          if (!transfer)
            after = std::max (after,
                              std::size_t (&target - image.stack.data () + 1));
          target = std::move (item);
        }
      else
        added.push_back (std::move (item));
      if (before)
        {
          const auto slot
              = std::ranges::find (image.stack, *before, &instance::id);
          const auto place = std::max (slot, image.stack.begin () + after);
          image.stack.insert (place, added.begin (), added.end ());
          position += added.size ();
          added.clear ();
        }
    }
  image.stack.insert (image.stack.begin () + position, added.begin (),
                      added.end ());
  _arrange (image.stack, choices.order, image.input.kind);
  if (!edited_names.empty ())
    for (auto &item : image.stack)
      if (const auto label = edited_names.find (item.id);
          label != edited_names.end ())
        item.name = std::move (label->second);
  return validate_order (std::move (image));
}

void
partial_settings::apply (operation_values &target,
                         input_kind destination) const
{
  const auto &spec = operation (values.name);
  const auto patch = [&] (const operation_values &source)
    {
      operation_fields changes;
      for (const auto &key : keys)
        changes.emplace (key, source.fields.at (key));
      for (const auto &field : spec.fields)
        if (field.implicit)
          changes.emplace (field.key, source.fields.at (field.key));
      target.patch (changes);
    };
  if (const auto &adapt = spec.adapt_mosaic)
    patch (adapt (values, source_mosaic, destination));
  else
    patch (values);
}

static std::string
_trim (std::string name)
{
  constexpr auto space = " \t\n\r\f\v";
  name.erase (0, name.find_first_not_of (space));
  name.erase (name.find_last_not_of (space) + 1);
  return name;
}

edit_change
rename_instance (edit image, instance_id target, std::string name)
{
  const auto item = std::ranges::find (image.stack, target, &instance::id);
  if (item == image.stack.end ())
    return std::unexpected (
        edit_error{ edit_problem::missing_instance, target });
  if (name != item->name)
    {
      if (!name.empty ())
        item->enabled = true;
      item->name = _trim (std::move (name));
      item->name_edited = !item->name.empty ();
    }
  return validate_order (std::move (image));
}

edit_change
name_preset (const valid_edit &after, instance_id target, std::string name,
             bool automatic, const std::string &edited_name)
{
  const auto item = std::ranges::find (after->stack, target, &instance::id);
  if (item == after->stack.end ())
    return std::unexpected (
        edit_error{ edit_problem::missing_instance, target });
  if (!automatic || item->name_edited)
    return after;
  edit image = *after;
  auto &next = image.stack[item - after->stack.begin ()];
  next.name_edited = !edited_name.empty ();
  next.name = next.name_edited ? edited_name : _trim (std::move (name));
  // a preset title can exceed the limit for a saved instance name
  if (!next.name_edited && next.name.size () > max_instance_name_bytes)
    next.name.clear ();
  return validate_order (std::move (image));
}

edit_change
apply_preset (edit image, instance_id target, const partial_settings &preset,
              mask_id reserved_through)
{
  const auto item = std::ranges::find (image.stack, target, &instance::id);
  if (item == image.stack.end () || item->params.name != preset.values.name)
    return std::unexpected (edit_error{
        edit_problem::missing_instance, target, {}, preset.values.name });
  preset.apply (item->params, image.input.kind);
  item->enabled = preset.enabled;
  if (!preset.blend)
    return validate_order (std::move (image));

  const auto &blend = *preset.blend;
  item->opacity = blend.opacity;
  item->mode = blend.mode;
  item->blend_ev = blend.blend_ev;
  if (item->mask_locked)
    return validate_order (std::move (image));
  item->blend_enabled = blend.enabled;
  item->coverage = blend.coverage;
  if (blend.masks.empty ())
    return validate_order (std::move (image));

  const auto last = std::max (
      reserved_through.value,
      image.masks.empty () ? 0 : image.masks.rbegin ()->first.value);
  if (last == std::numeric_limits<std::int64_t>::max ())
    return std::unexpected (edit_error{ edit_problem::identities });
  auto source = *item;
  source.id = blend.producer;
  return _copy (std::move (image), { source }, blend.masks, 0, {},
                mask_id{ last + 1 }, { { source.id, target } });
}

// the instances that do for the whole picture what an edit should do once, by
// their operation
static std::map<std::string, std::vector<instance_id>>
_unique (const std::vector<instance> &stack, const std::set<instance_id> &skip)
{
  std::map<std::string, std::vector<instance_id>> found;
  for (const auto &item : stack)
    if (item.enabled && !item.coverage && !skip.contains (item.id))
      if (const auto op = bind_operation (item.params); op && op->unique ())
        found[item.params.name].push_back (item.id);
  return found;
}

// the nth unnamed instance matches the nth, counting unlocked ones too
namespace
{
template <class Stack> struct destinations
{
  using pointer = decltype (std::declval<Stack &> ().data ());
  Stack &stack;
  std::map<module_order::value_type, std::deque<pointer>> slots;
  std::map<std::string, std::size_t> incoming;

  destinations (Stack &stack, std::span<const instance> source) : stack (stack)
  {
    for (auto &item : stack)
      slots[{ item.params.name, item.name }].push_back (&item);
    for (const auto &item : source)
      ++incoming[item.params.name];
  }

  // a saved sequence of crops can have intervening layers and transforms.
  // only a single incoming crop can replace one in place
  bool
  single (const instance &item) const
  {
    return !operation (item.params.name).can_add_another ()
           && incoming.at (item.params.name) == 1;
  }

  pointer
  take (const instance &item)
  {
    auto &matches = slots[{ item.params.name, item.name }];
    if (!matches.empty ())
      {
        auto *target = matches.front ();
        matches.pop_front ();
        return target;
      }
    if (single (item))
      for (auto &other : stack)
        if (other.params.name == item.params.name)
          return &other;
    return nullptr;
  }
};
}

std::map<instance_id, instance_id>
match_parts (const valid_fragment &style, const valid_fragment &history)
{
  std::map<instance_id, instance_id> matches;
  destinations slots (style->stack, history->stack);
  for (const auto &item : history->stack)
    if (auto *match = slots.take (item))
      matches.emplace (item.id, match->id);
  return matches;
}

std::expected<valid_fragment, edit_error>
update_fragment (const valid_fragment &style, const part_selection &keep,
                 const valid_fragment &history, const part_selection &update)
{
  fragment_choices options{ .reset = keep.reset };
  if (update.order)
    options.order = order_of (*history);
  else if (keep.order)
    options.order = style.choices ().order.empty () ? order_of (*style)
                                                    : style.choices ().order;
  auto matches = match_parts (style, history);
  std::int64_t last = 0;
  for (const auto &item : style->stack)
    last = std::max (last, item.id.value);
  edit_fragment added{};
  std::map<instance_id, std::size_t> replacements;
  std::vector<mask_id> roots;
  for (const auto &item : history->stack)
    if (update.include.contains (item.id))
      {
        if (!matches.contains (item.id))
          {
            if (last == INT64_MAX)
              return std::unexpected (edit_error{ edit_problem::identities });
            matches.emplace (item.id, instance_id{ ++last });
          }
        else
          replacements.emplace (matches.at (item.id), added.stack.size ());
        const auto id = matches.at (item.id);
        added.stack.push_back (item);
        if (update.reset.contains (item.id))
          options.reset.insert (id);
        else if (operation (item.params.name).adapt_mosaic)
          options.source_mosaic = history.choices ().source_mosaic;
        if (item.coverage)
          roots.push_back (*item.coverage);
        if (const auto *layer = layer_of (item.params);
            layer && !layer->revision && layer->through
            && !matches.contains (*layer->through))
          return std::unexpected (edit_error{ edit_problem::layer, item.id });
      }
  for (const auto &[id, part] : history->masks)
    if (update.include.contains (part.producer))
      roots.push_back (id);
  std::map<mask_id, mask> forms;
  for (auto id : mask_closure (history->masks, std::move (roots)))
    {
      const auto &part = history->masks.at (id);
      if (!matches.contains (part.producer))
        return std::unexpected (
            edit_error{ edit_problem::missing_instance, part.producer, id });
      forms.emplace (id, part);
    }
  const auto mask_end
      = style->masks.empty () ? 0 : style->masks.rbegin ()->first.value;
  if (mask_end == INT64_MAX && !forms.empty ())
    return std::unexpected (edit_error{ edit_problem::identities });
  if (auto error = _remap (added, matches, forms,
                           mask_id{ forms.empty () ? 0 : mask_end + 1 }))
    return std::unexpected (*error);

  edit_fragment result{};
  std::vector<mask_id> kept;
  for (const auto &item : style->stack)
    if (auto i = replacements.find (item.id); i != replacements.end ())
      result.stack.push_back (std::move (added.stack[i->second]));
    else if (keep.include.contains (item.id))
      {
        result.stack.push_back (item);
        if (operation (item.params.name).adapt_mosaic
            && !keep.reset.contains (item.id))
          options.source_mosaic = style.choices ().source_mosaic;
        if (item.coverage)
          kept.push_back (*item.coverage);
      }
  for (const auto &[id, part] : style->masks)
    if (keep.include.contains (part.producer))
      kept.push_back (id);
  for (auto id : mask_closure (style->masks, std::move (kept)))
    result.masks.emplace (id, style->masks.at (id));
  result.masks.merge (added.masks);
  for (auto &item : added.stack)
    if (!replacements.contains (item.id))
      result.stack.push_back (std::move (item));
  return validate_fragment (std::move (result), std::move (options));
}

static edit_change
_merge (edit image, const valid_fragment &added, bool replace,
        std::int64_t reserved = 0)
{
  if (!added.choices ().reset.empty ())
    return std::unexpected (edit_error{ edit_problem::settings,
                                        *added.choices ().reset.begin () });
  std::int64_t last = 0;
  for (const auto &item : image.stack)
    last = std::max (last, item.id.value);
  const auto last_mask
      = image.masks.empty ()
            ? reserved
            : std::max (reserved, image.masks.rbegin ()->first.value);
  constexpr auto end = std::numeric_limits<std::int64_t>::max ();
  if (last == end || last_mask == end)
    return std::unexpected (edit_error{ edit_problem::identities });
  std::map<instance_id, instance_id> taken;
  // keep producers in place when a locked mask depends on them
  std::set<instance_id> retain;
  std::vector<mask_id> locked;
  for (const auto &item : image.stack)
    if (item.mask_locked && item.coverage)
      locked.push_back (*item.coverage);
  if (replace)
    for (const auto id : mask_closure (image.masks, std::move (locked)))
      retain.insert (image.masks.at (id).producer);

  destinations existing (image.stack, added->stack);
  std::set<instance_id> replaced, matched;
  std::vector<mask_id> roots;
  bool omit = false;
  for (const auto &item : added->stack)
    {
      if (const auto *target = existing.take (item);
          target
          && (target->mask_locked || retain.contains (target->id)
              || (!replace && existing.single (item))
              || operation (item.params.name).input_transfer
              || operation (item.params.name).formats (image.input.kind).reads
                     != picture::rgb))
        {
          taken.emplace (item.id, target->id);
          replaced.insert (target->id);
          matched.insert (item.id);
          if (target->mask_locked)
            {
              omit = true;
              continue;
            }
        }
      if (item.coverage)
        roots.push_back (*item.coverage);
    }
  if (replace)
    {
      std::set<instance_id> removed;
      std::erase_if (image.stack,
                     [&] (const instance &item)
                       {
                         if (replaced.contains (item.id) || item.mask_locked
                             || retain.contains (item.id)
                             || !existing.incoming.contains (item.params.name))
                           return false;
                         removed.insert (item.id);
                         return true;
                       });
      std::erase_if (image.masks, [&] (const auto &part)
                       { return removed.contains (part.second.producer); });
    }
  auto present = _unique (image.stack, replaced);
  for (const auto &[name, next] : _unique (added->stack, matched))
    for (const auto &[from, to] : std::views::zip (next, present[name]))
      taken.emplace (from, to);
  const auto position = image.stack.size ();
  const auto copy = [&] (const auto &forms)
    {
      return _copy (std::move (image), added->stack, forms, position,
                    instance_id{ last + 1 }, mask_id{ last_mask + 1 }, taken,
                    added.choices ());
    };
  if (!omit)
    return copy (added->masks);
  std::map<mask_id, mask> kept;
  for (const auto id : mask_closure (added->masks, std::move (roots)))
    kept.emplace (id, added->masks.at (id));
  return copy (kept);
}

edit_change
append_fragment (edit image, const valid_fragment &added)
{
  return _merge (std::move (image), added, false);
}

edit_change
replace_operations (edit image, const valid_fragment &added)
{
  return _merge (std::move (image), added, true);
}

edit_change
overwrite_operations (edit fresh, const valid_edit &destination,
                      const valid_fragment &style)
{
  const auto &before = *destination;
  std::vector<mask_id> roots;
  for (const auto &item : before.stack)
    if (item.mask_locked && item.coverage)
      roots.push_back (*item.coverage);
  const auto kept = mask_closure (before.masks, std::move (roots));
  const auto applied = _merge (
      std::move (fresh), style, true,
      kept.empty () ? 0 : std::max<std::int64_t> (0, kept.rbegin ()->value));
  if (!applied || std::ranges::none_of (before.stack, &instance::mask_locked))
    return applied;
  edit next = **applied;
  std::set<instance_id> producers;
  for (const auto id : kept)
    producers.insert (before.masks.at (id).producer);

  // restore omitted producers before their first retained user. a
  // contradictory order explicitly requested by the style fails validation
  destinations slots (next.stack, before.stack);
  std::int64_t last = 0;
  for (const auto &item : next.stack)
    last = std::max (last, item.id.value);
  std::map<instance_id, instance_id> mapped;
  std::map<instance_id, std::vector<instance>> insertions;
  std::vector<instance> missing;
  for (const auto &item : before.stack)
    {
      auto *dest = slots.take (item);
      if (!item.mask_locked && !producers.contains (item.id))
        continue;
      if (!dest)
        {
          if (last == INT64_MAX)
            return std::unexpected (edit_error{ edit_problem::identities });
          missing.push_back ({ instance_id{ ++last },
                               defaults (item.params.name),
                               item.mask_locked && item.enabled });
          dest = &missing.back ();
          dest->name = item.name;
          dest->name_edited = item.name_edited;
        }
      else if (!missing.empty ())
        insertions.emplace (dest->id, std::exchange (missing, {}));
      mapped.emplace (item.id, dest->id);
      if (item.mask_locked)
        {
          dest->coverage = item.coverage;
          dest->mask_locked = true;
          dest->blend_enabled = item.blend_enabled;
        }
    }
  auto stack = std::move (next.stack);
  next.stack.clear ();
  for (auto &item : stack)
    {
      if (auto it = insertions.find (item.id); it != insertions.end ())
        next.stack.append_range (std::move (it->second)
                                 | std::views::as_rvalue);
      next.stack.push_back (std::move (item));
    }
  next.stack.append_range (std::move (missing) | std::views::as_rvalue);
  for (const auto id : kept)
    {
      auto part = before.masks.at (id);
      part.producer = mapped.at (part.producer);
      next.masks.emplace (id, std::move (part));
    }
  std::vector<mask_id> used;
  for (const auto &item : next.stack)
    if (item.coverage)
      used.push_back (*item.coverage);
  const auto reachable = mask_closure (next.masks, std::move (used));
  std::erase_if (next.masks, [&] (const auto &entry)
                   { return !reachable.contains (entry.first); });
  _arrange (next.stack, style.choices ().order, next.input.kind);
  return validate_order (std::move (next));
}

edit_change
duplicate_instances (edit image, instance_id first, instance_id last,
                     instance_id first_new, mask_id first_new_mask)
{
  const auto &stack = image.stack;
  const auto begin = std::ranges::find (stack, first, &instance::id);
  const auto end
      = std::ranges::find (begin, stack.end (), last, &instance::id);
  if (begin == stack.end () || end == stack.end ())
    return std::unexpected (
        edit_error{ edit_problem::missing_instance,
                    begin == stack.end () ? first : last });
  std::vector copies (begin, end + 1);
  const auto masks = image.masks;
  const auto position = std::size_t (end + 1 - stack.begin ());
  return _copy (std::move (image), copies, masks, position, first_new,
                first_new_mask);
}
}
