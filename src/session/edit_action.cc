/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "session/edit_action.h"

#include <algorithm>
#include <utility>

namespace dt
{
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
  const auto &stack = session.current ()->stack;
  const auto item = std::ranges::find (stack, target, &instance::id);
  if (item == stack.end ()
      || (field && !item->params.is<exposure_settings> ()))
    return {};
  auto token = session.begin (target);
  if (token)
    active_field = field;
  return token;
}

static bool
_suits (const settings &params, input_kind input)
{
  const auto op = bind_operation (params);
  return op && op->accepts (input);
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
  if (std::holds_alternative<undo> (command))
    return session.undo () ? edit_result::changed : edit_result::rejected;
  if (std::holds_alternative<redo> (command))
    return session.redo () ? edit_result::changed : edit_result::rejected;

  if (const auto *select = std::get_if<select_revision> (&command))
    return session.select (select->root);

  edit next = *session.current ();
  if (const auto *change = std::get_if<set_masks> (&command))
    {
      if (change->drag != session.dragging ()
          || (change->drag
              && (active_field || change->target != change->drag->instance)))
        return edit_result::rejected;
      auto item
          = std::ranges::find (next.stack, change->target, &instance::id);
      if (item == next.stack.end ())
        return edit_result::rejected;
      if (change->remove && !next.masks.erase (*change->remove))
        return edit_result::rejected;
      for (const auto &[id, part] : change->changes)
        {
          const auto existing = next.masks.find (id);
          if (part.producer
              != (existing == next.masks.end () ? change->target
                                                : existing->second.producer))
            return edit_result::rejected;
          next.masks.insert_or_assign (id, part);
        }
      item->coverage = change->coverage;
      if (validate_order (next) != order_error::none)
        return edit_result::rejected;
      return change->drag ? session.update (*change->drag, std::move (next))
                          : session.apply (std::move (next));
    }
  if (const auto *change = std::get_if<replace_settings> (&command))
    {
      if (change->drag != session.dragging ()
          || (change->drag
              && (active_field || change->target != change->drag->instance)))
        return edit_result::rejected;
      auto item
          = std::ranges::find (next.stack, change->target, &instance::id);
      if (item == next.stack.end ()
          || change->params.name != item->params.name)
        return edit_result::rejected;
      item->params = change->params;
      if (!_suits (item->params, next.input))
        return edit_result::rejected;
      if (validate_order (next) != order_error::none)
        return edit_result::rejected;
      if (change->drag)
        return session.update (*change->drag, std::move (next));
      return session.apply (std::move (next));
    }
  if (const auto *set = std::get_if<set_exposure> (&command))
    {
      if (set->drag != session.dragging ()
          || (set->drag
              && (set->target != set->drag->instance
                  || set->field != active_field)))
        return edit_result::rejected;
      auto item = std::ranges::find (next.stack, set->target, &instance::id);
      if (item == next.stack.end ())
        return edit_result::rejected;
      const auto params = item->params.find<exposure_settings> ();
      if (!params)
        return edit_result::rejected;
      const auto value
          = change_exposure (*params, set->field, set->value, facts);
      if (!value)
        return edit_result::rejected;
      item->params = *value;
      if (set->drag)
        return session.update (*set->drag, std::move (next));
      return session.apply (std::move (next));
    }
  if (session.dragging ())
    return edit_result::rejected;

  order_error error;
  if (const auto *change = std::get_if<set_blend> (&command))
    {
      auto item
          = std::ranges::find (next.stack, change->target, &instance::id);
      if (item == next.stack.end ())
        return edit_result::rejected;
      item->opacity = change->opacity;
      item->mode = change->mode;
      item->space = change->space;
      item->blend_ev = change->gain_ev;
      error = validate_order (next);
    }
  else if (const auto *change = std::get_if<set_enabled> (&command))
    {
      auto item
          = std::ranges::find (next.stack, change->target, &instance::id);
      if (item == next.stack.end ())
        return edit_result::rejected;
      item->enabled = change->enabled;
      error = validate_order (next);
    }
  else if (const auto *add = std::get_if<add_instance> (&command))
    error = _suits (add->item.params, next.input)
                ? insert_instance (next, add->item, add->before, add->masks)
                : order_error::wrong_stage;
  else if (const auto *remove = std::get_if<delete_instance> (&command))
    error = remove_instance (next, remove->target);
  else if (const auto *move = std::get_if<reorder> (&command))
    error = move_instance (next, move->target, move->before);
  else
    {
      const auto &copy = std::get<duplicate_group> (command);
      error = duplicate_instances (next, copy.first, copy.last, copy.new_first,
                                   copy.new_mask);
    }
  if (error != order_error::none)
    return edit_result::rejected;
  return session.apply (std::move (next));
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
