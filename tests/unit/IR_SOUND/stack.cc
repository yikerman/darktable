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
#include "tests/unit/support/edits.h"
#include "tests/unit/support/render.h"

#include <cstdio>
#include <numeric>
#include <random>
#include <ranges>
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

// check the stack rules independently over random sequences
static void
_pictures ()
{
  std::mt19937 random (7);
  const auto all = operations ();
  int valid = 0;
  for (int i = 0; i < 20000; ++i)
    {
      edit image{};
      image.input.kind = kinds[random () % std::size (kinds)];
      auto now = picture_of (image.input.kind);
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
            params = default_demosaic (image.input.kind);
          if (layer_of (params))
            layer_of (params)->revision = revision_id{ 1 };
          const bool enabled = random () % 8;
          const float opacity = random () % 8 ? 1 : .5f;
          const auto op = present (bind_operation (params));
          if (spec->instances == instance_policy::single)
            expected = expected
                       && std::ranges::none_of (
                           image.stack, [&] (const instance &item)
                             { return item.params.name == spec->name; });
          const bool linear
              = spec->accepts_rgb && image.input.kind == input_kind::rgb;
          expected = expected && (linear ? picture::rgb : spec->reads) == now
                     && !op.lacks (image.input)
                     && (enabled || spec->reads == spec->gives)
                     && (opacity == 1
                         || (now == picture::rgb
                             && (!spec->geometry || params.name == "liquify"))
                         || params.name == "highlights"
                         || params.name == "hotpixels"
                         || params.name == "rawdenoise");
          now = linear ? picture::rgb : spec->gives;
          image.stack.push_back (
              { instance_id{ n + 1 }, params, enabled, {}, opacity });
        }
      expected = expected && now == picture::rgb;
      _check (validate_order (image).has_value () == expected);
      valid += expected && image.stack.size () > 2;
      if (expected)
        _check (*decode_edit (encode_edit (cases::valid (image))) == image);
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
      _check (image->input.kind == kind);
      double order = 0;
      for (const auto &op : image.operations ())
        {
          _check (op.spec->order >= order);
          order = op.spec->order;
        }
      for (const auto *spec : operations ())
        {
          auto params = defaults (spec->name);
          if (spec->name == demosaic_settings::name)
            params = default_demosaic (kind);
          if (layer_of (params))
            layer_of (params)->revision = revision_id{ 1 };
          const bool reads
              = spec->reads == spec->gives
                && (spec->accepts_rgb || spec->reads == picture::rgb
                    || kind != input_kind::rgb);
          const auto next
              = insert_default (*image, { instance_id{ 99 }, params });
          const bool taken
              = spec->instances == instance_policy::single
                && std::ranges::contains (image.operations (), spec,
                                          &bound_operation::spec);
          _check (
              next.has_value ()
              == (reads && !taken
                  && !present (bind_operation (params)).lacks (image->input)));
          if (!next)
            continue;
          // the order stays complete, and removing it gives the edit back
          _check (std::ranges::is_sorted (
              next->operations (), {},
              [kind] (const bound_operation &op)
                {
                  return std::pair (op.spec->formats (kind).reads,
                                    op.spec->order);
                }));
          _check (*present (remove_instance (**next, instance_id{ 99 }))
                  == *image);
        }
      const auto rest = present (detach (image));
      _check (std::ranges::count_if (
                  rest->stack, [] (const instance &item)
                    { return item.params.is<demosaic_settings> (); })
              == original.facts.mosaic ());
      _check (std::ranges::all_of (
          rest->stack,
          [] (const instance &item)
            {
              return item.params.is<demosaic_settings> ()
                     || operation (item.params.name).reads == picture::rgb;
            }));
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
        const edit image = *initial_edit (original);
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

// 568e41788a src/common/iop_order.c:347-355,597-603 gives these
// entries the same number but assigns positions in table order
static void
_default_order ()
{
  constexpr std::string_view expected[]{ "channelmixerrgb", "contrastntexture",
                                         "diffuse",         "censorize",
                                         "negadoctor",      "blurs",
                                         "primaries" };
  edit image;
  std::int64_t id = 0;
  for (auto name : std::views::reverse (expected))
    image = *present (
        insert_default (image, { instance_id{ ++id }, defaults (name) }));
  _check (std::ranges::equal (image.stack, expected, {},
                              [] (const instance &item)
                                { return item.params.name; }));
}

int
main ()
{
  _pictures ();
  _initial ();
  _default_order ();
  _frames ();
}
