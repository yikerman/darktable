/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "ir/edit_events.h"
#include "ir/edit_order.h"
#include "ops/exposure/edit.h"
#include "ops/flip/settings.h"
#include "ops/spektrafilm/pack.h"
#include "session/edit_session.h"

namespace dt
{
struct set_exposure
{
  instance_id target;
  exposure_field field;
  float value;
  std::optional<gesture> drag{};
};
struct orient_photo
{
  instance_id target;
  ops::orientation transform;
  int camera;
  bool insert = false;
};
struct end_drag
{
  gesture token;
  bool cancel = false;
};
enum class activation
{
  on_change,
  always,
  preserve
};

// operation-local correction produces one complete replacement, including
// any coupled fields. preserve the target instance and its mask bindings.
struct replace_settings
{
  instance_id target;
  settings params;
  std::optional<gesture> drag{};
  activation enable = activation::on_change;
};
struct apply_revision
{
  valid_edit before, after;
};

// preparing an instance does not publish an edit. send change once the user
// accepts the first setting, using id for the new or reactivated control
struct instance_edit
{
  instance_id id;
  apply_revision change;
};
using instance_change = std::expected<instance_edit, edit_error>;

[[nodiscard]] instance_change activate_operation (const edit_session &editor,
                                                  settings initial);
[[nodiscard]] instance_change
new_instance (const edit_session &editor, instance_id base, settings initial);
[[nodiscard]] instance_change duplicate_instance (const edit_session &editor,
                                                  instance_id base);
[[nodiscard]] edit_change rename_instance (edit image, instance_id target,
                                           std::string name);
[[nodiscard]] edit_change name_preset (const valid_edit &after,
                                       instance_id target, std::string name,
                                       bool automatic,
                                       const std::string &edited_name = {});
[[nodiscard]] edit_change reset_instance (edit image, instance_id target,
                                          settings initial);

bool adapts_scene (const instance &item);
settings calibration_defaults (const valid_edit &root, bool monochrome,
                               std::optional<instance_id> resetting = {});

struct discard_history
{
  valid_edit before;
  reset_origin initial;
};
struct select_revision
{
  edit_session::snapshot root;
  std::optional<std::size_t> row{};
};
struct set_masks
{
  instance_id target;
  std::optional<mask_id> coverage;
  std::map<mask_id, mask> changes{};
  std::set<mask_id> remove{};
  std::optional<gesture> drag{};
  bool blend_enabled = true;
};
struct set_blend
{
  instance_id target;
  float opacity;
  dt_develop_blend_mode_t mode;
  float gain_ev = 0;
  std::optional<gesture> drag{};
  activation enable = activation::always;
};
inline bool
mask_active (const instance &item)
{
  return item.blend_enabled
         && (item.coverage || item.mode != DEVELOP_BLEND_NORMAL2
             || item.opacity != 1);
}

struct set_mask_lock
{
  instance_id target;
  bool locked;
};
struct set_enabled
{
  instance_id target;
  bool enabled;
};
struct add_instance
{
  instance item;
  std::optional<instance_id> before{};
  std::map<mask_id, mask> masks{};
};
// where the operation belongs by its order
struct add_default
{
  instance item;
};
struct delete_instance
{
  instance_id target;
};
struct reorder
{
  instance_id target;
  std::optional<instance_id> before{};
};
struct duplicate_group
{
  instance_id first, last, new_first;
  mask_id new_mask;
};
// the assets that it names belong to the document, see document_session::own()
struct set_colors
{
  color_change change;
};
struct undo
{
};
struct redo
{
};

using edit_command
    = std::variant<set_exposure, end_drag, set_enabled, add_instance,
                   add_default, delete_instance, reorder, duplicate_group,
                   undo, redo, replace_settings, apply_revision,
                   select_revision, set_masks, set_blend, set_mask_lock,
                   set_colors, orient_photo, history_edit, discard_history>;

enum class action_result
{
  rejected,
  unchanged,
  changed,
  queued
};

class edit_actions
{
public:
  edit_actions (edit_session &session, edit_events &events,
                exposure_facts facts = {});
  void
  set_exposure_facts (exposure_facts input)
  {
    facts = input;
  }
  std::optional<gesture> begin (session_id id, instance_id target,
                                std::optional<exposure_field> field = {});
  action_result send (session_id id, edit_command command);

  std::optional<ops::film::installation> film_pack{};
  std::string film_preference{};
  // the end of a gesture that changed nothing has no event. must not throw
  std::function<void ()> gesture_ended{};
  // committing a preview or reshaping history leaves the live image alone
  std::function<void ()> history_changed{};

private:
  edit_result apply (const edit_command &command);
  edit_session &session;
  edit_events &events;
  exposure_facts facts;
  std::optional<exposure_field> active_field;
  std::deque<edit_command> pending;
};
}
