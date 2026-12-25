/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ir/edit_codec.h"
#include "ir/edit_order.h"
#include "ops/demosaic/settings.h"
#include "ops/exposure/settings.h"
#include "ops/overlay/settings.h"
#include "tests/unit/support/render.h"

#include <cstdio>
#include <numeric>
#include <random>
#include <source_location>

using namespace dt;

static void
_check (bool value, std::source_location at = std::source_location::current ())
{
  if (!value)
    {
      std::fprintf (stderr, "failed line %u\n", at.line ());
      std::abort ();
    }
}

static input_facts
_sensor (input_kind kind)
{
  input_facts facts{};
  facts.decoder = kind == input_kind::xtrans       ? image_decoder::xtrans
                  : kind == input_kind::monochrome ? image_decoder::monochrome
                  : kind == input_kind::rgb        ? image_decoder::tiff
                                                   : image_decoder::bayer;
  if (kind == input_kind::four_color)
    facts.fourth.emplace ().neutral = 1;
  facts.as_shot_neutral = { .5f, 1, .75f };
  facts.working = DT_COLORSPACE_LIN_REC709;
  facts.full = { 0, 0, 21, 14 };
  facts.active = { 3, 1, 17, 12 };
  return facts;
}

constexpr input_kind kinds[]{ input_kind::rgb, input_kind::bayer,
                              input_kind::xtrans, input_kind::four_color,
                              input_kind::monochrome };

// a stack is valid if and only if each operation reads what the one before
// gives. this states the rule again, over random stacks
static void
_pictures ()
{
  std::mt19937 random (7);
  const auto all = operations ();
  int valid = 0;
  for (int i = 0; i < 20000; ++i)
    {
      edit image{};
      image.input = kinds[random () % std::size (kinds)];
      auto now = picture_of (image.input);
      bool expected = true;
      for (int n = 0, size = random () % 5; n < size; ++n)
        {
          // mostly one that fits, so that long valid stacks occur
          const operation_spec *spec;
          do
            spec = all[random () % all.size ()];
          while (random () % 8 && spec->reads != now);
          auto params = defaults (spec->name);
          if (spec->name == demosaic_settings::name)
            params = default_demosaic (image.input);
          if (layer_of (params))
            layer_of (params)->revision = revision_id{ 1 };
          const bool enabled = random () % 8;
          const float opacity = random () % 8 ? 1 : .5f;
          const auto op = present (bind_operation (params));
          expected
              = expected && spec->reads == now
                && (now == picture::rgb || op.accepts (image.input))
                && (enabled || spec->reads == spec->gives)
                && (opacity == 1 || (now == picture::rgb && !spec->geometry));
          now = spec->gives;
          image.stack.push_back (
              { instance_id{ n + 1 }, params, enabled, {}, opacity });
        }
      expected = expected && now == picture::rgb;
      _check ((validate_order (image) == order_error::none) == expected);
      valid += expected && image.stack.size () > 2;
      if (expected)
        _check (decode_edit (encode_edit (image)) == image);
    }
  _check (valid > 100);
}

// a new edit is valid for every kind of original, in the declared order, and
// a new operation finds its place in it
static void
_initial ()
{
  for (const auto kind : kinds)
    {
      const decoded_image original{
        source_id{}, _sensor (kind),
        image_buffer::allocate ({ 0, 0, 21, 14 },
                                { color_model::none, channel_role::sensor })
      };
      const auto image = initial_edit (original);
      _check (image.input == kind
              && validate_order (image) == order_error::none);
      double order = 0;
      for (const auto &item : image.stack)
        {
          const auto &spec = operation (item.params.name);
          _check (spec.order >= order);
          order = spec.order;
        }
      _check (sensor_steps (image)
              == (kind == input_kind::rgb          ? 0
                  : kind == input_kind::monochrome ? 2
                                                   : 3));
      for (const auto *spec : operations ())
        {
          auto next = image;
          auto params = defaults (spec->name);
          if (layer_of (params))
            layer_of (params)->revision = revision_id{ 1 };
          const bool fits
              = present (bind_operation (params)).accepts (kind)
                && spec->reads == spec->gives
                && (spec->reads == picture::rgb || kind != input_kind::rgb);
          const auto result = insert_instance (
              next, { instance_id{ 99 }, params }, place_for (image, *spec));
          _check ((result == order_error::none) == fits
                  || spec->reads == picture::rgb);
        }
    }
}

// the frames of the sensor steps end at the picture that tools and exports
// work with, for every orientation
static void
_frames ()
{
  for (const auto kind : kinds)
    for (int orientation = 1; orientation <= 8; ++orientation)
      {
        auto facts = _sensor (kind);
        facts.exif_orientation = orientation;
        const decoded_image original{
          source_id{}, facts,
          image_buffer::allocate ({ 0, 0, 21, 14 },
                                  { color_model::none, channel_role::sensor })
        };
        const auto image = initial_edit (original);
        auto frame = original_frame (original);
        std::optional<frame_change> all;
        for (const auto &item : image.stack)
          {
            const auto change
                = present (bind_operation (item.params)).geometry (frame);
            all = all ? *all | change : change;
            frame.bounds = next (change.bounds);
          }
        _check (frame.bounds == photo_frame (original).bounds
                && frame.bounds
                       == tag<space::input> (photo_bounds (image, original)));
        if (all)
          {
            const auto p = all->forward ({ 5, 4 });
            const auto q
                = grid_map (facts.active, orientation).forward ({ 5, 4 });
            _check (p.x == q.x && p.y == q.y);
          }
      }
}

int
main ()
{
  _pictures ();
  _initial ();
  _frames ();
}
