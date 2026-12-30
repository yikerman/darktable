/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "session/edit_action.h"
#include "ops/channelmixerrgb/settings.h"
#include "ops/crop/settings.h"
#include "ops/spektrafilm/activation.h"

#include <algorithm>
#include <limits>
#include <ranges>
#include <utility>

namespace dt
{
bool
adapts_scene (const instance &item)
{
  if (!item.enabled || (item.blend_enabled && item.coverage))
    return false;
  const auto p = item.params.find<channelmixerrgb_settings> ();
  return p && ops::calibration::adapts (*p);
}

settings
calibration_defaults (const valid_edit &root, bool monochrome,
                      std::optional<instance_id> resetting)
{
  using s = channelmixerrgb_settings;
  const auto adapting = [resetting] (const instance &item)
    { return item.id != resetting && adapts_scene (item); };
  if (monochrome || std::ranges::any_of (root->stack, adapting))
    {
      s mixer{};
      mixer.illuminant = scene_illuminant::pipeline;
      mixer.adaptation = ops::calibration_space::rgb;
      return mixer;
    }
  if (root->input.color_sensor ()
      && root->input.color == sensor_color::as_shot)
    return s{ .illuminant = scene_illuminant::as_shot };
  return s{};
}

static std::string
_instance_name (const edit &image, std::string_view operation)
{
  std::set<std::string_view> names;
  std::size_t count = 0;
  for (const auto &item : image.stack)
    if (item.params.name == operation)
      {
        names.insert (item.name);
        ++count;
      }
  if (!count)
    return {};
  while (names.contains (std::to_string (count)))
    ++count;
  return std::to_string (count);
}

static instance_change
_create (const edit_session &editor, settings initial,
         std::optional<instance_id> base = {},
         std::optional<preset_blend> blend = {})
{
  const auto before = editor.current ();
  const auto identity = editor.next_instance ();
  if (!identity)
    return std::unexpected (identity.error ());
  const auto id = *identity;
  mask_id reserved{};
  for (const auto &root : editor.revisions ())
    if (!root->masks.empty ())
      reserved = std::max (reserved, root->masks.rbegin ()->first);
  instance item{ .id = id, .params = std::move (initial) };
  item.name = _instance_name (*before, item.params.name);
  const auto add = [&] () -> edit_change
    {
      if (!base)
        return insert_default (*before, std::move (item));
      auto root = editor.with_instance (*base);
      if (!root)
        return std::unexpected (root.error ());
      edit image = **root;
      item.name = _instance_name (image, item.params.name);
      const auto source
          = std::ranges::find (image.stack, *base, &instance::id);
      if (source == image.stack.end ()
          || source->params.name != item.params.name)
        return std::unexpected (
            edit_error{ edit_problem::missing_instance, base });
      if (!operation (item.params.name).can_add_another ())
        return std::unexpected (edit_error{
            edit_problem::duplicate_instance, id, {}, item.params.name });
      const auto added = image.stack.insert (source + 1, std::move (item));
      if (!blend)
        return validate_order (std::move (image));
      partial_settings copy{ added->params, {}, true, std::move (blend) };
      return apply_preset (std::move (image), id, copy, reserved);
    };
  return add ().transform (
      [&] (const valid_edit &next)
        { return instance_edit{ id, { before, next } }; });
}

instance_change
activate_operation (const edit_session &editor, settings initial)
{
  const auto before = editor.current ();
  if (const auto *spec = find_operation (initial.name);
      spec && !spec->can_add_another ())
    for (const auto &[index, item] : std::views::enumerate (before->stack))
      if (item.params.name == initial.name)
        {
          edit image = *before;
          image.stack[index].enabled = true;
          return validate_order (std::move (image))
              .transform (
                  [&] (const valid_edit &next)
                    { return instance_edit{ item.id, { before, next } }; });
        }
  return _create (editor, std::move (initial));
}

instance_change
new_instance (const edit_session &editor, instance_id base, settings initial)
{
  return _create (editor, std::move (initial), base);
}

instance_change
duplicate_instance (const edit_session &editor, instance_id base)
{
  const auto root = editor.current ();
  const auto *item = editor.control (base);
  if (!item)
    return std::unexpected (
        edit_error{ edit_problem::missing_instance, base });
  preset_blend blend{
    base,           item->coverage,     {}, item->opacity, item->mode,
    item->blend_ev, item->blend_enabled
  };
  // drawings stay linked, but each copy edits its own groups and ranges
  // (568e41788a src/develop/masks/masks.c:3513)
  if (item->coverage)
    for (const auto id : mask_closure (root->masks, { *item->coverage }))
      {
        const auto &form = root->masks.at (id);
        if (form.producer == base && !drawing (form))
          blend.masks.emplace (id, form);
      }
  return _create (editor, item->params, base, std::move (blend));
}

static void
_name_orientation (instance &item, const settings &params,
                   bool automatic_names)
{
  if (item.name_edited || !params.is<ops::flip_settings> ())
    return;
  item.name.clear ();
  if (automatic_names)
    for (const auto &choice : operation (params.name).presets)
      if (choice.fields == params.fields)
        {
          item.name = choice.label;
          break;
        }
}

edit_change
reset_instance (edit image, instance_id target, settings initial,
                bool automatic_names)
{
  if (!valid_operation (initial))
    return std::unexpected (
        edit_error{ edit_problem::settings, target, {}, initial.name });
  if (auto item = std::ranges::find (image.stack, target, &instance::id);
      item != image.stack.end ()
      && (!item->enabled || item->params != initial))
    _name_orientation (*item, initial, automatic_names);
  partial_settings reset{ std::move (initial), {}, true, preset_blend{} };
  for (const auto &[key, value] : reset.values.fields)
    reset.keys.push_back (key);
  return apply_preset (std::move (image), target, reset);
}

edit_actions::edit_actions (edit_session &session, edit_events &events,
                            exposure_facts facts)
    : session (session), events (events), facts (facts)
{
}

std::optional<gesture>
edit_actions::begin (session_id id, instance_id target,
                     std::optional<exposure_field> field)
{
  if (id != session.id () || !pending.empty ())
    return {};
  const auto *item = session.control (target);
  if (!item || (field && !item->params.is<exposure_settings> ()))
    return {};
  auto token = session.begin (target);
  if (token)
    active_field = field;
  return token;
}

edit_result
edit_actions::apply (const edit_command &command)
{
  if (const auto *end = std::get_if<end_drag> (&command))
    {
      const auto result = end->cancel ? session.cancel (end->token)
                                      : session.finish (end->token);
      if (result != edit_result::rejected)
        {
          active_field.reset ();
          if (gesture_ended)
            gesture_ended ();
        }
      return result;
    }
  if (const auto *change = std::get_if<history_edit> (&command))
    return session.reshape (*change);
  if (const auto *reset = std::get_if<discard_history> (&command))
    return session.accepted () == reset->before
               ? session.reset_history (reset->initial)
               : edit_result::rejected;
  if (std::holds_alternative<undo> (command))
    return session.undo () ? edit_result::changed : edit_result::rejected;
  if (std::holds_alternative<redo> (command))
    return session.redo () ? edit_result::changed : edit_result::rejected;

  // a saved float mosaic can still meter the sensor. only a new
  // automatic setting needs an integer original
  const auto accept = [&] (valid_edit next, std::optional<gesture> drag = {})
    {
      if (facts.sensor && !facts.automatic)
        for (const auto &item : next->stack)
          if (const auto p = item.params.find<exposure_settings> ();
              p && p->deflicker)
            {
              const auto *before
                  = find_instance (*session.current (), item.id);
              if (!before || !before->params.is<exposure_settings> ()
                  || !before->params.as<exposure_settings> ().deflicker)
                return edit_result::rejected;
            }
      if (film_pack)
        next = ops::film::bind_pack (*session.current (), next, *film_pack);
      return drag ? session.update (*drag, next) : session.apply (next);
    };
  if (const auto *change = std::get_if<apply_revision> (&command))
    return session.current () == change->before
                   && change->after->source == change->before->source
                   && change->after->input == change->before->input
               ? accept (change->after)
               : edit_result::rejected;

  if (const auto *select = std::get_if<select_revision> (&command))
    return session.select (select->root, select->row);

  // a change of an existing instance, in a gesture or on its own
  const instance *initial = nullptr;
  const auto store = [&] (edit next, const std::optional<gesture> &drag)
    {
      if (initial && *find_instance (next, initial->id) == *initial)
        return edit_result::unchanged;
      const auto valid = validate_order (std::move (next));
      return !valid ? edit_result::rejected : accept (*valid, drag);
    };
  edit next = *session.current ();
  const auto find = [&next] (instance_id id) -> instance *
    {
      const auto item = std::ranges::find (next.stack, id, &instance::id);
      return item == next.stack.end () ? nullptr : &*item;
    };
  const auto allows
      = [this] (const std::optional<gesture> &drag, instance_id target,
                std::optional<exposure_field> field = {})
    {
      return drag == session.dragging ()
             && (!drag || (target == drag->instance && field == active_field));
    };

  const auto control = [&] (instance_id id) -> instance *
    {
      if (auto *item = find (id))
        return item;
      initial = session.control (id);
      if (!initial)
        return nullptr;
      auto root = session.with_instance (id);
      if (!root)
        return nullptr;
      next = **root;
      return find (id);
    };

  if (const auto *change = std::get_if<set_masks> (&command))
    {
      auto *item = control (change->target);
      if (!item || item->mask_locked || !allows (change->drag, change->target))
        return edit_result::rejected;
      std::optional<std::set<mask_id>> linked;
      for (const auto &[id, part] : change->changes)
        {
          const auto existing = next.masks.find (id);
          if (part.producer != change->target)
            {
              if (existing == next.masks.end ()
                  && part == mask{ part.producer, operation_raster{} })
                {
                  next.masks.emplace (id, part);
                  continue;
                }
              // the lock is local to a module. another user of a linked
              // shape can edit its geometry, never the owner's settings
              if (!item->coverage || existing == next.masks.end ()
                  || !drawing (part)
                  || part.value.index () != existing->second.value.index ())
                return edit_result::rejected;
              if (!linked)
                linked = mask_closure (session.current ()->masks,
                                       { *item->coverage });
              auto prior = existing->second;
              prior.value = part.value;
              prior.name = part.name;
              if (!linked->contains (id) || prior != part)
                return edit_result::rejected;
            }
          else if (existing != next.masks.end ()
                   && existing->second.producer != change->target)
            return edit_result::rejected;
          next.masks.insert_or_assign (id, part);
        }
      for (const auto id : change->remove)
        if (!next.masks.erase (id))
          return edit_result::rejected;
      if (change->blend_enabled
          && (!change->changes.empty () || change->coverage != item->coverage
              || !item->blend_enabled))
        item->enabled = true;
      item->coverage = change->coverage;
      item->blend_enabled = change->blend_enabled;
      return store (std::move (next), change->drag);
    }
  const auto activate = [] (instance &item, activation mode, bool changed)
    {
      if (mode == activation::always
          || (mode == activation::on_change && changed))
        item.enabled = true;
    };
  if (const auto *change = std::get_if<replace_settings> (&command))
    {
      auto *item = control (change->target);
      if (!item || !allows (change->drag, change->target)
          || change->params.name != item->params.name)
        return edit_result::rejected;
      const bool changed = item->params != change->params;
      activate (*item, change->enable, changed);
      if (changed)
        _name_orientation (*item, change->params, automatic_names);
      item->params = change->params;
      return store (std::move (next), change->drag);
    }
  if (const auto *set = std::get_if<set_exposure> (&command))
    {
      auto *item = control (set->target);
      if (!item || !allows (set->drag, set->target, set->field))
        return edit_result::rejected;
      const auto params = item->params.find<exposure_settings> ();
      const auto value
          = params ? change_exposure (*params, set->field, set->value, facts)
                   : std::nullopt;
      if (!value)
        return edit_result::rejected;
      if (*value != *params)
        item->enabled = true;
      item->params = *value;
      return store (std::move (next), set->drag);
    }
  if (const auto *change = std::get_if<set_blend> (&command))
    {
      auto *item = find (change->target);
      if (!item || !allows (change->drag, change->target))
        return edit_result::rejected;
      activate (*item, change->enable,
                item->opacity != change->opacity || item->mode != change->mode
                    || item->blend_ev != change->gain_ev
                    || (!item->mask_locked && !item->blend_enabled));
      item->opacity = change->opacity;
      item->mode = change->mode;
      item->blend_ev = change->gain_ev;
      if (!item->mask_locked)
        item->blend_enabled = true;
      return store (std::move (next), change->drag);
    }
  if (session.dragging ())
    return edit_result::rejected;

  if (const auto *turn = std::get_if<orient_photo> (&command))
    {
      auto *item = turn->insert ? find (turn->target) : control (turn->target);
      if (turn->camera < 1 || turn->camera > 8
          || turn->transform < ops::orientation::upright
          || turn->transform > ops::orientation::automatic
          || (turn->insert ? item != nullptr
                           : !item || !item->params.is<ops::flip_settings> ()))
        return edit_result::rejected;
      const auto before = item && item->enabled
                              ? item->params.as<ops::flip_settings> ()
                              : ops::flip_settings{};
      const bool reset = turn->transform == ops::orientation::automatic;
      if (reset && (!item || !item->enabled))
        return edit_result::unchanged;
      const auto step
          = reset ? before.reset_step (turn->camera) : turn->transform;
      const auto after
          = reset ? ops::flip_settings{} : before.then (step, turn->camera);
      // a turn and its crop adjustment are a single edit
      for (auto &other : next.stack)
        if (auto crop = other.params.find<crop_settings> ())
          {
            ops::orient_crop (*crop, step);
            other.params = *crop;
          }
      if (item)
        {
          if (!item->enabled || before != after)
            _name_orientation (*item, after, automatic_names);
          item->params = after;
          item->enabled = true;
          return store (std::move (next), {});
        }
      instance added{ turn->target, after };
      _name_orientation (added, added.params, automatic_names);
      const auto result = insert_default (std::move (next), std::move (added));
      return result ? session.apply (*result) : edit_result::rejected;
    }

  if (const auto *set = std::get_if<set_colors> (&command))
    return store (with_colors (std::move (next), set->change), {});
  if (const auto *lock = std::get_if<set_mask_lock> (&command))
    {
      auto *item = find (lock->target);
      if (!item
          || (lock->locked && !item->mask_locked && !mask_active (*item)))
        return edit_result::rejected;
      item->mask_locked = lock->locked;
      return store (std::move (next), {});
    }
  if (const auto *change = std::get_if<set_enabled> (&command))
    {
      auto *item = control (change->target);
      if (!item)
        return edit_result::rejected;
      item->enabled = change->enabled;
      return store (std::move (next), {});
    }

  const auto commit = [&] (const edit_change &change)
    { return change ? accept (*change) : edit_result::rejected; };
  const auto *insert = std::get_if<add_instance> (&command);
  const auto *add = std::get_if<add_default> (&command);
  if (insert || add)
    {
      auto item = insert ? insert->item : add->item;
      if (item.name.empty ())
        _name_orientation (item, item.params, automatic_names);
      if (const auto *spec = find_operation (item.params.name);
          spec && !spec->can_add_another ()
          && std::ranges::contains (session.current ().operations (), spec,
                                    &bound_operation::spec))
        return edit_result::rejected;
      return commit (
          insert ? insert_instance (std::move (next), std::move (item),
                                    insert->before, insert->masks)
                 : insert_default (std::move (next), std::move (item)));
    }
  if (const auto *remove = std::get_if<delete_instance> (&command))
    return commit (remove_instance (std::move (next), remove->target));
  if (const auto *move = std::get_if<reorder> (&command))
    return commit (
        move_instance (std::move (next), move->target, move->before));
  const auto &copy = std::get<duplicate_group> (command);
  auto from = std::ranges::find (next.stack, copy.first, &instance::id);
  for (; from != next.stack.end (); ++from)
    {
      if (!operation (from->params.name).can_add_another ())
        return edit_result::rejected;
      if (from->id == copy.last)
        break;
    }
  return commit (duplicate_instances (std::move (next), copy.first, copy.last,
                                      copy.new_first, copy.new_mask));
}

static std::vector<instance_id>
_affected (const edit &before, const edit &after)
{
  std::vector<instance_id> result;
  const bool forms = before.masks != after.masks;
  for (std::size_t i = 0; i < after.stack.size (); ++i)
    if (i >= before.stack.size () || before.stack[i] != after.stack[i]
        || (forms && after.stack[i].coverage))
      result.push_back (after.stack[i].id);
  if (before.stack.size () > after.stack.size ())
    for (const auto &item : before.stack)
      if (std::ranges::find (after.stack, item.id, &instance::id)
          == after.stack.end ())
        result.push_back (item.id);
  return result;
}

action_result
edit_actions::send (session_id id, edit_command command)
{
  if (id != session.id ())
    return action_result::rejected;
  pending.push_back (std::move (command));
  if (pending.size () > 1)
    return action_result::queued;

  // every observer sees the same session root until the first command returns
  std::optional<action_result> first;
  try
    {
      while (!pending.empty ())
        {
          const auto before = session.current ();
          const auto result = apply (pending.front ());
          if (!first)
            first = result == edit_result::rejected ? action_result::rejected
                    : result == edit_result::changed
                        ? action_result::changed
                        : action_result::unchanged;
          const auto after = session.current ();
          if (result == edit_result::changed && before != after)
            events.publish (
                live_edit{ id, after, _affected (*before, *after) });
          if (result == edit_result::changed && !session.dragging ()
              && history_changed)
            history_changed ();
          pending.pop_front ();
        }
    }
  catch (...)
    {
      pending.clear ();
      throw;
    }
  return *first;
}
}
