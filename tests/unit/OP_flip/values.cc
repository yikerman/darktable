/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ir/edit_codec.h"
#include "ops/crop/settings.h"
#include "ops/exposure/settings.h"
#include "session/edit_action.h"
#include "tests/unit/OP_crop/labels.h"

using namespace dt;
using cases::check;
using ops::flip_settings;
using enum ops::orientation;

static void
_orientations (backend device)
{
  // the original rows read ABC and DEF. Each row below is an EXIF result
  constexpr std::string_view raster[]{
    "ABCDEF", "CBAFED", "FEDCBA", "DEFABC",
    "ADBECF", "DAEBFC", "FCEBDA", "CFBEAD"
  };
  constexpr ops::orientation code[]{ upright,    horizontal, half,
                                     vertical,   transpose,  right,
                                     transverse, left };
  const memory_budget budget (1 << 20);
  for (int exif = 1; exif <= 8; ++exif)
    {
      const int width = exif > 4 ? 2 : 3;
      const pixel_rect bounds{ -7, 11, width, 6 / width };
      auto input = image_buffer::allocate (
          bounds, { color_model::rgb, channel_role::alpha });
      input_facts facts{};
      facts.exif_orientation = exif;
      for (int i = 0; i < 6; ++i)
        for (int c = 0; c < 4; ++c)
          input (bounds.x + i % width, bounds.y + i / width, c)
              = float (raster[exif - 1][i] - 'A' + c) / 16;
      for (int target = 0; target <= 8; ++target)
        {
          const auto expected = target ? target : exif;
          const int w = expected > 4 ? 2 : 3;
          const auto settings
              = flip_settings{ target ? code[target - 1] : automatic };
          const auto op = present (bind_operation (settings));
          auto context = cases::context_of (input);
          context.frame.facts = &facts;
          context.window = op.geometry (context.frame).bounds;
          check (context.window == output_area{ 0, 0, w, 6 / w });
          const auto out
              = run_operation (input, op, context, device, budget).pixels;
          for (int i = 0; i < 6; ++i)
            for (int c = 0; c < 4; ++c)
              check (out (i % w, i / w, c)
                     == float (raster[expected - 1][i] - 'A' + c) / 16);
        }
    }
  const cases::labels large (17, 13, .5);
  for (auto code_value : code)
    {
      const flip_settings p{ code_value };
      cases::check_geometry (p, large);
      check (p.then (left, 1).then (right, 1) == p);
      check (p.then (horizontal, 1).then (horizontal, 1) == p);
      check (p.then (right, 1).then (right, 1).then (right, 1).then (right, 1)
             == p);
    }
}

static void
_saved_orientation ()
{
  constexpr std::array labels{
    "rotate by -90 degrees", "",
    "rotate by  90 degrees", "",
    "flip horizontally",     "rotate by 180 degrees",
    "flip vertically",       "no rotation"
  };
  constexpr instance_id first{ 1 }, flip{ 2 };
  constexpr mask_id lower{ 7 };
  cases::labels photo (8, 4);
  auto image
      = photo.photo ({ { first, exposure_settings{} },
                       { { 3 }, crop_settings{ .125f, .25f, .625f, .75f } },
                       { { 4 }, exposure_settings{ 1 }, true, lower } });
  image.masks
      = { { lower, { first, threshold{ guide::input, channel::red, 200 } } } };
  render_options options{};
  options.plane = lower;
  const auto absent = photo.render (image, options);
  image.stack.insert (image.stack.begin () + 1,
                      instance{ .id = flip,
                                .params = flip_settings{ left },
                                .enabled = false,
                                .name = "saved" });
  const auto bytes = encode_edit (cases::valid (image));
  for (int exif = 1; exif <= 8; ++exif)
    {
      photo.image.facts.exif_orientation = exif;
      edit_session editor (decode_edit (bytes));
      edit_events events;
      edit_actions actions (editor, events);
      check (cases::same (photo.render (*editor.current ()).pixels,
                          absent.pixels));
      check (actions.send (editor.id (), orient_photo{ flip, right, exif })
             == action_result::changed);
      const auto turned = editor.current ();
      check (editor.control (flip)->name == labels[exif - 1]);
      const auto frame = photo.render (*turned, options);
      check (frame.pixels.bounds () == pixel_rect{ 0, 0, 2, 4 });
      for (int y = 0; y < 4; ++y)
        for (int x = 0; x < 2; ++x)
          {
            check (frame.pixels (x, y) == absent.pixels (y, 1 - x));
            check ((*frame.plane) (x, y) == float (x == 0));
          }
      check (actions.send (editor.id (), undo{}) == action_result::changed
             && encode_edit (editor.current ()) == bytes);
    }
}

static void
_crop ()
{
  constexpr instance_id id{ 1 };
  const cases::labels photo (8, 4);
  const auto before
      = photo.photo ({ { id, flip_settings{} },
                       { { 2 }, crop_settings{ .125f, .25f, .625f, .75f } } });
  auto root = cases::valid (before);
  auto duplicate = before;
  duplicate.stack.push_back ({ { 3 }, flip_settings{} });
  check (!validate_order (duplicate));
  duplicate.stack.front ().enabled = false;
  check (!validate_order (duplicate));
  const auto style = present (
      validate_fragment ({ { { { 8 }, flip_settings{ right } } }, {} }));
  duplicate.stack.pop_back ();
  duplicate.stack.front ().name = "old";
  const auto applied = present (append_fragment (duplicate, style));
  check (applied->stack.size () == 2 && applied->stack.front ().id == id
         && applied->stack.front ().enabled
         && applied->stack.front ().params
                == operation_values (flip_settings{ right }));
  check (std::string_view (operation ("flip").aliases)
         == "rotation|flip|mirror");
  edit_events events;
  edit_session session (root);
  edit_actions actions (session, events);
  auto turn = [&] (ops::orientation step)
    {
      check (actions.send (session.id (), orient_photo{ id, step, 1 })
             == action_result::changed);
      return photo.render (*session.current ()).pixels;
    };
  const auto shown = turn (right);
  check (shown.bounds () == pixel_rect{ 0, 0, 2, 4 });
  for (int y = 0; y < 4; ++y)
    for (int x = 0; x < 2; ++x)
      check (shown (x, y) == cases::label (1 + y, 2 - x));
  check (session.revisions ().size () == 2);
  check (*decode_edit (encode_edit (session.current ()))
         == *session.current ());
  check (actions.send (session.id (), undo{}) == action_result::changed
         && session.current () == root);
  check (actions.send (session.id (), redo{}) == action_result::changed);
  check (cases::same (turn (left), photo.render (before).pixels));
  const auto flip = turn (horizontal);
  check (flip (0, 0) == cases::label (4, 1));
}

int
main (int argc, char **argv)
{
  const auto device = argc == 1 ? backend::cpu
                      : std::string_view (argv[1]) == "vulkan"
                          ? backend::vulkan
                          : backend::opencl;
  _orientations (device);
  _saved_orientation ();
  _crop ();
}
