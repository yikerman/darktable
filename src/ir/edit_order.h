/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "ir/edit.h"

#include <expected>
#include <memory>
#include <set>
#include <span>
#include <stdexcept>
#include <string>
#include <utility>

namespace dt
{
enum class edit_problem
{
  document, // the working space, the output or the number of parts
  unknown_operation,
  settings,
  missing_fact,  // that the settings follow, see edit_error::fact
  wrong_picture, // the operation cannot read what it gets there
  blending,
  layer, // has to be a complete rgb picture from below
  missing_instance,
  duplicate_instance,
  mask_values,
  mask_stage, // the producer cannot make this kind of mask
  missing_mask,
  duplicate_mask,
  forward_mask,
  cyclic_mask,
  identities, // no unused ones are left
  geometry
};

struct edit_error
{
  edit_problem what;
  std::optional<instance_id> instance{};
  std::optional<mask_id> mask{};
  std::string operation{};    // of the instance
  const char *fact = nullptr; // what the original lacks, to be translated
  const char *reason = nullptr;
};

// for a log or an exception
std::string explain (const edit_error &error);

// for an edit from outside the program, where an exception is the answer
template <class T>
T
checked (std::expected<T, edit_error> result)
{
  if (!result)
    throw std::invalid_argument (explain (result.error ()));
  return *std::move (result);
}

// index of the first step reading RGB, or stack.size () after reconstruction
std::size_t first_rgb (const edit &image);

// an edit that keeps every rule, so that nothing after validate_order() has
// to ask again. it is immutable and cheap to copy
class valid_edit
{
public:
  // no move: it would leave an object without an edit
  valid_edit (const valid_edit &) = default;
  valid_edit &operator= (const valid_edit &) = default;

  const edit &
  operator* () const
  {
    return data->image;
  }
  const edit *
  operator->() const
  {
    return &data->image;
  }
  // stack index of the first operation in working RGB, or stack.size ()
  std::size_t working_start () const;
  // whether an RGB instance requires a working-space input even when its
  // only reader is a mask or channel preview
  bool needs_working (std::size_t index) const;
  // one for each instance of the stack
  std::span<const bound_operation>
  operations () const
  {
    return data->operations;
  }
  // all masks, each after those that it combines
  std::span<const mask_id>
  masks () const
  {
    return data->children_first;
  }
  // the same object. compare what they point to for equal edits
  bool operator== (const valid_edit &) const = default;

private:
  struct contents
  {
    edit image;
    std::vector<bound_operation> operations;
    std::vector<mask_id> children_first;
  };
  explicit valid_edit (contents parts)
      : data (std::make_shared<const contents> (std::move (parts)))
  {
  }
  friend std::expected<valid_edit, edit_error> validate_order (edit image);

  std::shared_ptr<const contents> data;
};

inline constexpr std::size_t max_instance_name_bytes = 4096;

// order covers the whole source stack, including rows left out of the style
using module_order = std::vector<std::pair<std::string, std::string>>;
struct fragment_choices
{
  module_order order{};
  std::set<instance_id> reset{};
  std::optional<input_kind> source_mosaic{};
  bool operator== (const fragment_choices &) const = default;
};

module_order order_of (const edit_fragment &parts);

// a fragment that keeps every rule which does not depend on the original
class valid_fragment
{
public:
  const edit_fragment &
  operator* () const
  {
    return parts;
  }
  const edit_fragment *
  operator->() const
  {
    return &parts;
  }

  const fragment_choices &
  choices () const
  {
    return options;
  }

private:
  valid_fragment (edit_fragment parts, fragment_choices options)
      : parts (std::move (parts)), options (std::move (options))
  {
  }
  friend std::expected<valid_fragment, edit_error>
  validate_fragment (edit_fragment parts, fragment_choices options);

  edit_fragment parts;
  fragment_choices options;
};

// whether the profile can replace what such an original says of its colors
bool assignable (dt_colorspaces_color_profile_type_t profile,
                 const input_traits &original);

// total: every value of these types has an answer
[[nodiscard]] std::expected<valid_edit, edit_error>
validate_order (edit image);
[[nodiscard]] std::expected<valid_fragment, edit_error>
validate_fragment (edit_fragment parts, fragment_choices options = {});

// a style can carry settings for the destination's reconstruction step.
// the receiving photograph keeps its own sensor normalization
[[nodiscard]] std::expected<valid_fragment, edit_error>
detach (const valid_edit &image);

struct part_selection
{
  std::set<instance_id> include{}, reset{};
  bool order = false;
};

// current history IDs to their matching style IDs
std::map<instance_id, instance_id> match_parts (const valid_fragment &style,
                                                const valid_fragment &history);

[[nodiscard]] std::expected<valid_fragment, edit_error>
update_fragment (const valid_fragment &style, const part_selection &keep,
                 const valid_fragment &history, const part_selection &update);

// follow all stored links, including disabled members and inactive forms
std::set<mask_id> mask_closure (const std::map<mask_id, mask> &forms,
                                std::vector<mask_id> roots);

// every change gives a valid edit or the reason why there is none
using edit_change = std::expected<valid_edit, edit_error>;

// immutable frame facts, independent of decoded pixels and color settings
struct source_geometry
{
  pixel_rect bounds{}, active{};
  int orientation = 1, fuji_rotation_pos = 0;
};
source_geometry geometry_of (const operation_frame &original);
bool requires_frame (const valid_edit &image);
[[nodiscard]] edit_change check_frame (const valid_edit &image,
                                       const source_geometry &source);

// mask producers are local to the saved instance
struct preset_blend
{
  instance_id producer{};
  std::optional<mask_id> coverage{};
  std::map<mask_id, mask> masks{};
  float opacity = 1;
  dt_develop_blend_mode_t mode = DEVELOP_BLEND_NORMAL2;
  float blend_ev = 0;
  bool enabled = true;
  bool operator== (const preset_blend &) const = default;
};

// keys select explicit assignments from a complete, validated operation
struct partial_settings
{
  operation_values values;
  std::vector<std::string> keys;
  bool enabled = true;
  std::optional<preset_blend> blend{};
  std::string edited_name{};
  std::optional<input_kind> source_mosaic{};

  void apply (operation_values &target, input_kind destination) const;
  bool operator== (const partial_settings &) const = default;
};

[[nodiscard]] edit_change rename_instance (edit image, instance_id target,
                                           std::string name);
[[nodiscard]] edit_change name_preset (const valid_edit &after,
                                       instance_id target, std::string name,
                                       bool automatic,
                                       const std::string &edited_name = {});

[[nodiscard]] edit_change apply_preset (edit image, instance_id target,
                                        const partial_settings &preset,
                                        mask_id reserved_through = {});

// a missing destination means the end of the stack
[[nodiscard]] edit_change
insert_instance (edit image, instance item,
                 std::optional<instance_id> before = {},
                 std::map<mask_id, mask> produced = {});
// before the first instance that reads the same picture and comes later by
// operation_spec::order
[[nodiscard]] edit_change insert_default (edit image, instance item);
// default slot of a disabled control already valid for this original
std::optional<std::size_t> control_position (const valid_edit &image,
                                             const instance &item);
[[nodiscard]] edit_change remove_instance (edit image, instance_id id);
[[nodiscard]] edit_change move_instance (edit image, instance_id id,
                                         std::optional<instance_id> before
                                         = {});

// append under fresh identities. unique settings replace their match in
// place. the prefix through an input transfer goes at the existing transfer
// or at its default position
[[nodiscard]] edit_change append_fragment (edit image,
                                           const valid_fragment &added);

// the same, but the added operations take the place of those with their name.
// a new edit already holds some, and exposure or the adaptation to the light
// of the scene must not act twice
[[nodiscard]] edit_change replace_operations (edit image,
                                              const valid_fragment &added);

// a style that discards prior settings keeps the destination's locked masks
[[nodiscard]] edit_change overwrite_operations (edit fresh,
                                                const valid_edit &destination,
                                                const valid_fragment &style);

// copy [first, last] immediately after last. the caller reserves consecutive
// fresh IDs across history branches, in stack order for instances and ID order
// for their masks
[[nodiscard]] edit_change duplicate_instances (edit image, instance_id first,
                                               instance_id last,
                                               instance_id first_new,
                                               mask_id first_new_mask);
}
