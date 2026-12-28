/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "catalog/catalog_facts.h"
#include "ir/edit_codec.h"
#include "ops/channelmixerrgb/settings.h"
#include "ops/scalepixels/settings.h"
#include "session/edit_action.h"
#include "session/session_store.h"
#include "tests/unit/RECORDS/state.h"
#include "tests/unit/support/edits.h"

#include <fstream>

using namespace dt;
using cases::check;
using enum action_result;

namespace
{
constexpr instance_id base{ 10 }, other{ 2 };
constexpr mask_id shape{ 1 }, range{ 3 }, group{ 4 };

void
_singleton ()
{
  using scale = ops::scalepixels_settings;
  edit image{};
  image.stack
      = { { base, scale{ 1.25f }, false }, { other, exposure_settings{} } };
  edit_session editor (cases::valid (image));
  edit_events events;
  edit_actions actions (editor, events);
  const auto id = editor.id ();
  const auto start = editor.current ();
  check (!new_instance (editor, base, scale{}));
  check (!duplicate_instance (editor, base));
  check (actions.send (id, add_instance{ { { 11 }, scale{} } }) == rejected);
  check (actions.send (id, add_default{ { { 11 }, scale{} } }) == rejected);
  for (const auto *name : { "hotpixels", "rawprepare", "rawdenoise" })
    {
      const auto bad = activate_operation (editor, defaults (name));
      check (!bad && bad.error ().what == edit_problem::wrong_picture);
    }
  const auto activate = activate_operation (editor, scale{}).value ();
  check (activate.id == base && editor.current () == start);
  check (actions.send (id, activate.change) == changed);
  image.stack.front ().enabled = true;
  check (*editor.current () == image);
  check (actions.send (id, activate.change) == rejected);
  check (
      actions.send (id, activate_operation (editor, scale{}).value ().change)
      == action_result::unchanged);
  check (actions.send (id, undo{}) == changed && editor.current () == start);
  check (actions.send (id, undo{}) == rejected);
  edit_session empty (cases::valid ());
  const auto added = activate_operation (empty, scale{}).value ();
  check (added.change.after->stack.front () == instance{ added.id, scale{} });
}

void
_copies ()
{
  edit image{};
  image.stack = { { base, exposure_settings{ 1 }, false, group, .75f,
                    DEVELOP_BLEND_ADD, "1", .5f, true, true },
                  { other, defaults ("velvia") } };
  image.masks
      = { { shape, { base, ellipse{ { .4f, .5f }, .1f, .2f } } },
          { range, { base, parametric{ guide::input, mask_channel::gray } } },
          { group,
            { base, mask_group{ { shape, DT_MASKS_COMBINE_MAXIMUM },
                                { range, DT_MASKS_COMBINE_PRODUCT } } } } };
  edit_session editor (cases::valid (image));
  edit_events events;
  edit_actions actions (editor, events);
  const auto id = editor.id ();
  const auto fresh = new_instance (editor, base, exposure_settings{}).value ();
  check (fresh.change.after->stack.at (1)
         == instance{
             .id = fresh.id, .params = exposure_settings{}, .name = "2" });
  const auto alternate
      = checked (rename_instance (*fresh.change.after, fresh.id, "manual"));
  const auto authored = checked (rename_instance (*alternate, fresh.id, "2"));
  check (encode_edit (authored) != encode_edit (fresh.change.after));
  check (checked (name_preset (authored, fresh.id, "sky", true)) == authored);
  const auto automatic = decode_edit (encode_edit (fresh.change.after));
  const auto named = checked (name_preset (automatic, fresh.id, "sky", true));
  check (named->stack.at (1).name == "sky");
  check (!new_instance (editor, base, defaults ("velvia")));
  check (!duplicate_instance (editor, fresh.id));
  const auto copy = duplicate_instance (editor, base).value ();
  check (actions.send (id, copy.change) == changed);
  const auto pair = editor.current ();
  const auto &item = pair->stack.at (1);
  check (item.id == copy.id && item.enabled
         && item.params == exposure_settings{ 1 } && item.name == "2"
         && item.opacity == .75f && item.blend_ev == .5f
         && item.mode == DEVELOP_BLEND_ADD && !item.mask_locked);
  const auto local = item.coverage.value ();
  auto controls = pair->masks.at (local);
  auto &members = std::get<mask_group> (controls.value).members;
  const auto band = members.at (1).child;
  check (local != group && controls.producer == item.id
         && members.at (0).child == shape);
  check (band != range && pair->masks.at (band).producer == item.id);
  auto changed_band = pair->masks.at (band);
  std::get<parametric> (changed_band.value).bands[0].limits[1] = .4f;
  members[0].opacity = .3f;
  check (actions.send (
             id, set_masks{ item.id,
                            local,
                            { { local, controls }, { band, changed_band } } })
         == changed);
  check (editor.current ()->masks.at (range) == image.masks.at (range)
         && editor.current ()->masks.at (group) == image.masks.at (group));
  check (actions.send (id, undo{}) == changed && editor.current () == pair);
  const auto illegal = move_instance (*pair, item.id, base);
  check (!illegal && illegal.error ().what == edit_problem::forward_mask
         && illegal.error ().mask == shape
         && illegal.error ().instance == item.id);
  check (actions.send (id, reorder{ item.id, base }) == rejected
         && editor.current () == pair);
  check (actions.send (id, reorder{ other, base }) == changed
         && editor.current ()->masks == pair->masks);
  check (actions.send (id, undo{}) == changed && editor.current () == pair);
  const auto reset
      = checked (reset_instance (*pair, item.id, exposure_settings{}));
  check (reset->stack.at (1)
         == instance{
             .id = item.id, .params = exposure_settings{}, .name = "2" });
  check (reset->masks.at (shape) == image.masks.at (shape));
  auto unlocked = *pair;
  unlocked.stack.front ().mask_locked = false;
  const auto released
      = checked (reset_instance (unlocked, base, exposure_settings{ -1 }));
  check (!released->stack.front ().coverage
         && released->stack.at (1).coverage == local
         && released->masks.at (shape) == image.masks.at (shape));
  const auto locked
      = checked (reset_instance (*pair, base, exposure_settings{}));
  const auto &original = locked->stack.front ();
  check (original.enabled && original.mask_locked && original.coverage == group
         && original.opacity == 1 && original.mode == DEVELOP_BLEND_NORMAL2
         && original.blend_ev == 0 && locked->masks == pair->masks);
  check (actions.send (id, apply_revision{ pair, locked }) == changed);
  check (actions.send (id, undo{}) == changed && editor.current () == pair);
  check (actions.send (id, undo{}) == changed && *editor.current () == image);
  const auto branch = duplicate_instance (editor, base).value ();
  check (branch.id != copy.id && !branch.change.after->masks.contains (local)
         && !branch.change.after->masks.contains (band));
}

void
_calibration ()
{
  using s = channelmixerrgb_settings;
  using enum scene_illuminant;
  const s camera{ .illuminant = as_shot };
  const s bypass{ .illuminant = pipeline,
                  .x = .333f,
                  .y = .333f,
                  .adaptation = ops::calibration_space::rgb,
                  .gamut = 1,
                  .clip = true };
  check (calibration_defaults (cases::valid (), false) == s{});
  check (calibration_defaults (cases::valid (), true) == bypass);
  edit image{};
  image.input.kind = input_kind::bayer;
  image.stack = { { { 1 }, defaults ("rawprepare") },
                  { other, defaults ("demosaic") } };
  check (calibration_defaults (cases::valid (image), false) == camera);
  image.stack.push_back ({ base, camera });
  edit_session editor (cases::valid (image));
  const auto root = editor.current ();
  check (calibration_defaults (root, false, base) == camera);
  const auto added
      = new_instance (editor, base, calibration_defaults (root, false))
            .value ();
  check (added.change.after->stack.back ().params == bypass);
  check (std::ranges::count_if (added.change.after->stack, adapts_scene) == 1);
  const auto copied = duplicate_instance (editor, base).value ();
  check (std::ranges::count_if (copied.change.after->stack, adapts_scene)
         == 2);
  check (calibration_defaults (added.change.after, false, added.id) == bypass);
  check (calibration_defaults (added.change.after, false, base) == camera);
  image.stack.back ().opacity = .5f;
  check (calibration_defaults (cases::valid (image), false) == bypass);
  image.stack.back ().coverage = shape;
  image.masks.emplace (shape, mask{ base, .5f });
  check (calibration_defaults (cases::valid (image), false) == camera);
  check (!adapts_scene (image.stack.back ()));
  image.stack.back ().blend_enabled = false;
  check (adapts_scene (image.stack.back ()));
  check (calibration_defaults (cases::valid (image), false) == bypass);
  image.stack.back ().enabled = false;
  check (calibration_defaults (cases::valid (image), false) == camera);
}

void
_history (const cases::profile &paths)
{
  catalog_store store (paths.database);
  edit_events events;
  const auto original = paths.output / "frame";
  std::ofstream (original) << "frame";
  const auto version = import_source (store, events, original);
  auto doc = document_session::open (store, version);
  auto &editor = doc.editor;
  edit_actions actions (editor, events);
  const auto id = editor.id ();
  const auto start = editor.current ();
  const auto preview
      = activate_operation (editor, exposure_settings{}).value ();
  check (editor.current () == start && editor.revisions ().size () == 1);
  const auto accepted
      = change_exposure ({}, exposure_field::ev, 1.25f, {}).value ();
  const auto first = activate_operation (editor, accepted).value ();
  check (actions.send (id, first.change) == changed);
  check (editor.current ()->stack.front ().params
         == exposure_settings{ 1.25f });
  check (actions.send (id, preview.change) == rejected);
  check (actions.send (id, undo{}) == changed && editor.current () == start);
  check (actions.send (id, redo{}) == changed);
  check (actions.send (id, set_enabled{ first.id, false }) == changed);
  const auto before = editor.current ();
  const auto named = checked (rename_instance (*before, first.id, "   sky\t"));
  check (named->stack.front ().name == "sky" && named->stack.front ().enabled);
  check (!rename_instance (*before, first.id, std::string (1, '\0')));
  check (!rename_instance (*before, base, "missing"));
  auto disabled = *named;
  disabled.stack.front ().enabled = false;
  check (*checked (rename_instance (disabled, first.id, "sky")) == disabled);
  const auto cleared = checked (rename_instance (disabled, first.id, ""));
  check (!cleared->stack.front ().enabled
         && cleared->stack.front ().name.empty ());
  check (actions.send (id, apply_revision{ before, named }) == changed);
  check (actions.send (id, undo{}) == changed && editor.current () == before);
  check (actions.send (id, redo{}) == changed);
  check (doc.save (store, events));
  auto reopened = document_session::open (store, version);
  check (*reopened.editor.current () == *named);
}
}

int
main ()
{
  cases::profile paths;
  _singleton ();
  _copies ();
  _calibration ();
  _history (paths);
}
