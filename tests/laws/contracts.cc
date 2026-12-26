/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

// what must not compile. coordinates have theirs in IR_SOUND_COORDS, and what
// no expression can ask is in rejected.cc

#include "ir/edit_codec.h"
#include "ir/operation_definition.hpp"
#include "ir/request.h"
#include "ops/exposure/settings.h"
#include "ops/velvia/settings.h"
#include "runtime/dispatch.h"
#include "session/edit_session.h"

#include <concepts>

using namespace dt;

// only validate_order() makes a valid edit, and nothing changes it. every
// consumer asks for one
static_assert (!std::constructible_from<valid_edit, edit>
               && !std::default_initializable<valid_edit>
               && std::copyable<valid_edit>);
static_assert (
    !std::is_assignable_v<decltype (*std::declval<valid_edit &> ()), edit>);
static_assert (!std::constructible_from<valid_fragment, edit_fragment>
               && !std::constructible_from<valid_fragment, valid_edit>
               && !std::constructible_from<valid_edit, valid_fragment>);
static_assert (std::invocable<decltype (encode_edit), valid_edit>
               && !std::invocable<decltype (encode_edit), edit>);
static_assert (
    !std::invocable<decltype (encode_fragment), edit_fragment>
    && !std::invocable<decltype (detach), edit>
    && !std::invocable<decltype (append_fragment), edit, edit_fragment>);
static_assert (
    std::invocable<decltype (capture_request), valid_edit, revision_resources,
                   render_options, std::nullopt_t>
    && !std::invocable<decltype (capture_request), edit, revision_resources,
                       render_options, std::nullopt_t>);
static_assert (
    std::constructible_from<edit_session, valid_edit>
    && !std::constructible_from<edit_session, edit>
    && !std::invocable<decltype (&edit_session::apply), edit_session &, edit>);
// a renderer takes what capture_request() froze, never an edit
static_assert (!std::invocable<decltype (&render_dispatch::render),
                               render_dispatch &, valid_edit, decoded_image,
                               std::stop_token, render_stats *>);

// identities are not interchangeable, and a number is none of them
template <class Id, class... Others>
constexpr bool distinct = (!std::convertible_to<Id, Others> && ...)
                          && (!std::convertible_to<Others, Id> && ...)
                          && !std::convertible_to<std::int64_t, Id>;
static_assert (distinct<instance_id, mask_id, revision_id, version_id,
                        session_id, view_id>);
static_assert (distinct<mask_id, revision_id, version_id>);
static_assert (distinct<source_id, asset_id>
               && !std::constructible_from<pinned_source, pinned_asset>);

// settings have a name, and are read and written as what they are
struct nameless
{
  float strength = 1;
};
struct misnamed
{
  static constexpr int name = 1;
};
static_assert (operation_settings<ops::velvia_settings>
               && !operation_settings<nameless>
               && !operation_settings<misnamed>);
static_assert (std::convertible_to<exposure_settings, operation_values>
               && !std::constructible_from<operation_values, nameless>);
template <class T>
concept defines = requires { typename operation_definition<T>; };
static_assert (defines<exposure_settings> && !defines<nameless>);
template <class T>
concept reads_back = requires (const operation_values &v) { v.as<T> (); };
static_assert (reads_back<exposure_settings> && !reads_back<nameless>);
// nothing becomes typed settings by accident
static_assert (!std::convertible_to<exposure_settings, typed_settings>);

// a field is a member of these settings, and has a saved form
using ops::velvia_settings;
static_assert (std::constructible_from<member_of<velvia_settings>,
                                       float velvia_settings::*>
               && !std::constructible_from<member_of<velvia_settings>,
                                           float exposure_settings::*>
               && !std::constructible_from<member_of<velvia_settings>, float>);

// what an operation needs is part of its input, and its window part of its
// output
template <class F>
concept needs_of_velvia = std::assignable_from<
    decltype (operation_definition<velvia_settings>::needs) &, F>;
static_assert (
    needs_of_velvia<input_area (*) (const velvia_settings &,
                                    const operation_frame &, output_area)>
    && !needs_of_velvia<output_area (*) (const velvia_settings &,
                                         const operation_frame &, output_area)>
    && !needs_of_velvia<input_area (*) (const velvia_settings &,
                                        const operation_frame &, input_area)>
    && !needs_of_velvia<input_area (*) (
           const exposure_settings &, const operation_frame &, output_area)>);

// a chain owns its images, and each run has one of its own
static_assert (!std::copy_constructible<device_chain>
               && !std::move_constructible<device_chain>);
static_assert (!std::copy_constructible<edit_session>);

int
main ()
{
}
