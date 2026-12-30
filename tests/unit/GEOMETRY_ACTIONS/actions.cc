/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "catalog/edit_style.h"
#include "ops/crop/settings.h"
#include "ops/lens/settings.h"
#include "ops/overlay/settings.h"
#include "session/edit_action.h"
#include "tests/unit/OP_crop/labels.h"
#include "tests/unit/support/profile.h"

using namespace dt;
using cases::check;

namespace
{
constexpr instance_id first{ 3 }, second{ 5 };
constexpr crop_settings left{ .right = .5f }, lower{ .top = .25f };

valid_edit
_edit (std::vector<instance> stack)
{
  edit image{};
  image.stack = std::move (stack);
  return cases::valid (std::move (image));
}

void
_merge ()
{
  for (const bool named : { false, true })
    for (const bool enabled : { false, true })
      {
        const instance crop{ .id = first,
                             .params = left,
                             .name = named ? "left" : "",
                             .name_edited = named };
        const instance old{ .id = second,
                            .params = lower,
                            .enabled = enabled,
                            .name = named ? "lower" : "",
                            .name_edited = named };
        const auto source = _edit ({ crop });
        const auto target = _edit ({ old });
        const auto copy = copy_parts (source, {});
        const auto append = checked (
            preview_style (target, copy.fragment, paste_mode::append));
        auto updated = old;
        updated.params = left;
        updated.enabled = true;
        check (append->stack == std::vector{ updated });
        auto automatic = old;
        automatic.name = "preset";
        automatic.name_edited = false;
        auto expected = crop;
        expected.id = automatic.id;
        const auto renamed = checked (
            append_fragment (*_edit ({ automatic }), copy.fragment));
        check (renamed->stack == std::vector{ expected });
        const auto replace = checked (
            preview_style (target, copy.fragment, paste_mode::overwrite));
        check (replace->stack.size () == 1 && replace->stack.front ().enabled
               && replace->stack.front ().params == left);
      }
}

void
_actions ()
{
  edit_session editor (cases::valid ());
  edit_events events;
  edit_actions actions (editor, events);
  const auto send = [&] (edit_command command)
    { return actions.send (editor.id (), std::move (command)); };
  using enum action_result;
  const auto dormant = editor.prepare (left).value ();
  check (!new_instance (editor, dormant, lower)
         && !duplicate_instance (editor, dormant) && editor.untouched ());
  check (send (set_enabled{ dormant, true }) == changed);
  const auto saved = editor.current ();
  check (saved->stack == std::vector{ instance{ dormant, left } });
  check (!new_instance (editor, dormant, lower)
         && !duplicate_instance (editor, dormant));
  check (send (add_instance{ { second, lower } }) == rejected);
  check (send (add_default{ { second, lower } }) == rejected);
  check (send (duplicate_group{ dormant, dormant, second, { 1 } })
         == rejected);
  check (send (activate_operation (editor, lower).value ().change) == unchanged
         && editor.current () == saved);
  check (send (set_enabled{ dormant, false }) == changed);
  const auto activate = activate_operation (editor, lower).value ();
  check (activate.id == dormant && send (activate.change) == changed
         && *editor.current () == *saved);
  check (send (undo{}) == changed && !editor.control (dormant)->enabled);
  check (send (undo{}) == changed && editor.current () == saved);
  check (send (undo{}) == changed && editor.current ()->stack.empty ());
  check (send (redo{}) == changed && editor.current () == saved);
}

void
_copy ()
{
  const instance lens{ first,
                       ops::lens_settings{ .method = ops::lens_method::manual,
                                           .v_strength = .4f } };
  const instance crop{ second, left };
  const auto root = _edit ({ lens, crop });
  const auto ordinary = copy_parts (root, {});
  check (ordinary.fragment->stack == std::vector{ crop });
  const auto selected = copy_parts (root, {}, std::set{ first });
  check (selected.fragment->stack == std::vector{ lens });
  edit target{};
  target.input.kind = input_kind::bayer;
  target.stack = { { { 10 }, defaults ("rawprepare") },
                   { { 11 }, defaults ("demosaic") },
                   { { 12 }, defaults ("scalepixels") },
                   { { 13 }, defaults ("flip") },
                   { { 14 }, defaults ("lens") } };
  for (const auto &choice : { ordinary, selected })
    {
      const auto overwritten = checked (preview_style (
          cases::valid (target), choice.fragment, paste_mode::overwrite));
      check (overwritten->stack.size () == target.stack.size ());
      for (std::size_t i = 0; i < 4; ++i)
        check (overwritten->stack[i] == target.stack[i]);
      check (overwritten->stack.back ().params
             == choice.fragment->stack.front ().params);
    }
  edit_session editor (root);
  const auto copy = duplicate_instance (editor, first).value ();
  check (copy.change.after->stack.at (1).params == lens.params);
}

void
_ordered ()
{
  const cases::labels photo (32, 20);
  const instance a{
    .id = first, .params = left, .name = "A", .name_edited = true
  };
  const instance b{
    .id = second, .params = left, .name = "B", .name_edited = true
  };
  const instance c{
    .id = { 9 }, .params = crop_settings{}, .name = "C", .name_edited = true
  };
  const instance overlay{ { 4 }, overlay_settings{ { {}, a.id } } };
  const instance flip{ { 4 },
                       ops::flip_settings{ ops::orientation::horizontal } };
  const auto target = photo.photo ({ c });
  for (const auto &middle : { overlay, flip })
    {
      edit_fragment sequence{ { a, middle, b }, {} };
      const auto order = order_of (sequence);
      for (const bool complete : { true, false })
        {
          if (!complete)
            sequence.stack.pop_back ();
          const auto incoming
              = checked (validate_fragment (sequence, { .order = order }));
          const auto next = checked (append_fragment (target, incoming));
          check (next->stack.size () == (complete ? 4 : 2));
          const auto &front = next->stack.front ();
          check (front.params == left && front.name == (complete ? "A" : "C")
                 && front.name_edited);
          if (middle == overlay)
            check (next->stack[1].params.as<overlay_settings> ().layer.through
                   == front.id);
          else
            {
              // cutting off the right half before the flip reverses 0..15
              const auto pixels = photo.render (*next).pixels;
              const int width = complete ? 8 : 16;
              check (pixels.bounds () == pixel_rect{ 0, 0, width, 20 });
              for (int x = 0; x < width; ++x)
                check (pixels (x, 0) == cases::label (15 - x, 0));
            }
        }
    }
  auto locked = target;
  locked.stack.push_back ({ .id = { 10 },
                            .params = overlay_settings{},
                            .coverage = mask_id{ 1 },
                            .mask_locked = true });
  locked.masks.emplace (mask_id{ 1 }, mask{ c.id, 1.f });
  const auto style = checked (validate_fragment ({ { a }, {} }));
  const auto result = checked (
      preview_style (cases::valid (locked), style, paste_mode::overwrite));
  check (result->stack.size () == 2 && result->stack.front ().params == left
         && result->stack.back ().mask_locked
         && result->masks.at ({ 1 }).producer == result->stack.front ().id);
}

void
_saved (const cases::profile &paths)
{
  const cases::labels photo (32, 20);
  const instance a{
    .id = first, .params = left, .name = "first", .name_edited = true
  };
  const instance b{
    .id = second, .params = lower, .name = "second", .name_edited = true
  };
  const auto root = cases::valid (photo.photo ({ a, b }));
  const auto original = encode_edit (root);
  const auto restored = decode_edit (original);
  check (*restored == *root && encode_edit (restored) == original);
  const auto detached = checked (detach (restored));
  const auto style = checked (
      validate_fragment (*detached, { .order = order_of (*detached) }));
  {
    catalog_store store (paths.database);
    save_style (store, "two crops", style);
  }
  auto store = catalog_store::existing (paths.database);
  const auto saved = load_style (store, "two crops");
  check (*saved.fragment == *style
         && saved.fragment.choices () == style.choices ());
  const auto empty = cases::valid (photo.photo ({}));
  for (const auto mode : { paste_mode::append, paste_mode::overwrite })
    {
      const auto next = checked (preview_style (empty, saved.fragment, mode));
      check (next->stack.size () == 2 && next->stack[0].params == left
             && next->stack[1].params == lower);
      const auto image = photo.render (*next).pixels;
      check (image.bounds () == pixel_rect{ 0, 0, 16, 15 }
             && image (0, 0) == cases::label (0, 5)
             && image (15, 14) == cases::label (15, 19));
    }
  auto revised = b;
  revised.params = crop_settings{ .bottom = .5f };
  const auto update = checked (validate_fragment ({ { revised }, {} }));
  const auto next = checked (append_fragment (*restored, update));
  check (next->stack == std::vector{ a, revised });
  check (match_parts (style, update).at (second) == second);

  edit_session editor (restored);
  edit_events events;
  edit_actions actions (editor, events);
  const auto send = [&] (edit_command command)
    { return actions.send (editor.id (), std::move (command)); };
  using enum action_result;
  constexpr instance_id optics{ 7 };
  check (send (add_default{ { optics, ops::lens_settings{} } }) == changed);
  check (send (duplicate_group{ optics, second, { 10 }, { 1 } }) == rejected);
  check (send (duplicate_group{ optics, optics, { 10 }, { 1 } }) == changed);
  check (send (undo{}) == changed && send (undo{}) == changed
         && editor.current () == restored);
  check (send (replace_settings{ second, revised.params }) == changed
         && *editor.current () == *next);
  check (send (undo{}) == changed && editor.current () == restored);
}
}

int
main ()
{
  cases::profile paths;
  _merge ();
  _actions ();
  _copy ();
  _ordered ();
  _saved (paths);
}
