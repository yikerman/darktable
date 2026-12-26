/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

// validate_order() answers for any edit, and what it accepts can be saved,
// read, detached and evaluated

#include "ir/edit_codec.h"
#include "tests/fuzz/fuzz.hpp"
#include "tests/laws/edits.hpp"

#include <bit>
#include <limits>

using namespace dt;
using laws::dice;

// lengths around the limits of the validation, which the codec has to share
static std::string
_long (dice &d)
{
  const int n = d.among ({ 0, 1, 1024, 1025, 4096, 4097, 65536, 65537 });
  return std::string (std::size_t (n), d.one_in (8) ? '\0' : 'x');
}

static float
_any (dice &d)
{
  return std::bit_cast<float> (d.next ());
}

static void
_break (dice &d, edit &image)
{
  const auto item = [&] -> instance *
    {
      return image.stack.empty ()
                 ? nullptr
                 : &image.stack[d.below (int (image.stack.size ()))];
    };
  const auto part = [&] -> mask *
    {
      return image.masks.empty ()
                 ? nullptr
                 : &std::next (image.masks.begin (),
                               d.below (int (image.masks.size ())))
                        ->second;
    };
  switch (d.below (16))
    {
    case 0:
      if (auto *i = item ())
        i->name = _long (d);
      break;
    case 1:
      if (auto *m = part ())
        m->name = _long (d);
      break;
    case 2:
      if (auto *i = item ())
        i->opacity = _any (d);
      break;
    case 3:
      if (auto *i = item ())
        i->blend_ev = _any (d);
      break;
    case 4:
      if (auto *i = item ())
        i->mode = dt_develop_blend_mode_t (d.next ());
      break;
    case 5:
      if (auto *i = item ())
        i->id.value = std::bit_cast<std::int32_t> (d.next ());
      break;
    case 6:
      if (auto *i = item (); i && !i->params.fields.empty ())
        {
          auto &fields = i->params.fields;
          auto &value
              = std::next (fields.begin (), d.below (int (fields.size ())))
                    ->second;
          switch (d.below (6))
            {
            case 0:
              value = _any (d);
              break;
            case 1:
              value = std::bit_cast<std::int32_t> (d.next ());
              break;
            case 2:
              value = _long (d);
              break;
            case 3:
              value = std::vector<float> (_long (d).size (), _any (d));
              break;
            case 4:
              value = laws::any_shape (d);
              break;
            default:
              fields.erase (fields.begin ());
            }
        }
      break;
    case 7:
      if (auto *i = item ())
        i->params.name = _long (d);
      break;
    case 8:
      if (auto *m = part ())
        m->producer.value = d.below (8);
      break;
    case 9:
      if (auto *m = part ())
        {
          mask_group group;
          group.members.assign (
              _long (d).size (),
              { { d.below (8) }, dt_masks_combine_t (d.below (8)) });
          m->value = std::move (group);
        }
      break;
    case 10:
      if (auto *m = part ())
        {
          stroke line{ {}, d.one_in (2) };
          line.knots.assign (_long (d).size (), { { _any (d), 0 }, .1f });
          m->value = line;
        }
      break;
    case 11:
      if (auto *m = part ())
        m->refine = {
          guide (d.below (2)), _any (d), _any (d), _any (d), _any (d), _any (d)
        };
      break;
    case 12:
      image.output.peak = _any (d);
      image.output.type
          = dt_colorspaces_color_profile_type_t (d.from (-1, 29));
      break;
    case 13:
      image.working = dt_colorspaces_color_profile_type_t (d.from (-1, 29));
      image.color.profile
          = dt_colorspaces_color_profile_type_t (d.from (-1, 29));
      break;
    case 14:
      image.input = { d.upto (input_kind::monochrome),
                      d.upto (sensor_color::as_shot) };
      break;
    default:
      if (auto *i = item ())
        i->coverage = mask_id{ d.below (8) };
    }
}

void
fuzz (std::span<const std::uint8_t> bytes)
{
  dice d (bytes, false);
  const auto photo = laws::any_photograph (d);
  d.wild = true;
  auto image = *laws::any_edit (d, photo);
  for (int n = d.below (5); n; --n)
    _break (d, image);

  const auto valid = validate_order (image);
  if (!valid)
    {
      require (!explain (valid.error ()).empty ());
      return;
    }
  require (**valid == image && valid->masks ().size () == image.masks.size ());
  require (*decode_edit (encode_edit (*valid)) == image);
  if (const auto parts = detach (*valid))
    {
      require (*decode_fragment (encode_fragment (*parts)) == **parts);
      if (const auto more = append_fragment (image, *parts))
        require (validate_order (**more).has_value ());
    }
}
