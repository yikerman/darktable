/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "tests/unit/support/edits.h"
#include "ir/edit_codec.h"
#include "ops/channelmixerrgb/settings.h"
#include "ops/crop/settings.h"
#include "ops/demosaic/settings.h"
#include "ops/exposure/settings.h"
#include "ops/overlay/settings.h"
#include "ops/rawprepare/settings.h"
#include "ops/retouch/settings.h"

#include <array>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <random>
#include <set>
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

constexpr float not_a_number = std::numeric_limits<float>::quiet_NaN (),
                infinite = std::numeric_limits<float>::infinity ();
constexpr instance_id first{ 1 }, second{ 2 }, third{ 3 };
constexpr mask_id outline{ 1 }, band{ 2 }, both{ 3 };

static edit
_picture ()
{
  edit image{};
  image.stack = { { first, exposure_settings{ 1 }, true, both },
                  { second, overlay_settings{ { {}, first } } },
                  { third,
                    ops::retouch_settings{
                        { { .shape = ellipse{ { .2f, .1f }, .1f, .1f } } } } },
                  { instance_id{ 4 }, crop_settings{ .1f, .1f, .8f, .9f } } };
  image.masks
      = { { outline, { first, ellipse{ { .5f, .5f }, .2f, .1f } } },
          { band, { first, parametric{} } },
          { both,
            { first, mask_group{ { outline, DT_MASKS_COMBINE_REPLACE },
                                 { band, DT_MASKS_COMBINE_PRODUCT } } } } };
  return image;
}

static edit
_raw ()
{
  edit image{};
  image.input.kind = input_kind::bayer;
  image.stack
      = { { first, rawprepare_settings{} },
          { third, demosaic_settings{} },
          { instance_id{ 4 }, exposure_settings{ .deflicker = true } } };
  return image;
}

// every rule has its own answer
static void
_rules ()
{
  using problem = edit_problem;
  const auto breaks
      = [] (problem what, auto change, edit image = _picture (),
            std::source_location at = std::source_location::current ())
    {
      _check (validate_order (image).has_value (), at);
      change (image);
      const auto result = validate_order (image);
      _check (!result && result.error ().what == what
                  && !explain (result.error ()).empty (),
              at);
    };
  const auto field
      = [&] (std::size_t i, const char *key, field_value value,
             std::source_location at = std::source_location::current ())
    {
      breaks (
          problem::settings, [&] (edit &e)
            { e.stack[i].params.fields[key] = value; }, _picture (), at);
    };
  for (const float bad : std::array{ not_a_number, infinite, -infinite })
    {
      field (0, "ev", bad);
      field (3, "left", bad);
      field (
          2, "strokes",
          std::vector{ operation_record{
              { { "shape", drawn_shape (ellipse{ { bad, 0 }, 1, 1 }) } } } });
      breaks (problem::blending, [&] (edit &e) { e.stack[0].opacity = bad; });
      breaks (problem::blending, [&] (edit &e) { e.stack[0].blend_ev = bad; });
      breaks (problem::mask_values,
              [&] (edit &e) { e.masks.at (outline).opacity = bad; });
      breaks (problem::mask_values,
              [&] (edit &e) { e.masks.at (band).refine.feather = bad; });
      breaks (problem::mask_values, [&] (edit &e)
                { e.masks.at (band).value = threshold{ {}, {}, bad }; });
      breaks (problem::document, [&] (edit &e) { e.output.peak = bad; });
    }
  // an empty and an inverted crop
  field (3, "right", .1f);
  field (3, "bottom", .05f);
  field (0, "ev", std::int32_t (1));
  field (0, "unknown", 1.f);
  breaks (problem::settings,
          [] (edit &e) { e.stack[0].params.fields.erase ("ev"); });
  breaks (problem::settings,
          [] (edit &e) { e.stack[0].name = std::string ("a\0b", 3); });
  breaks (problem::unknown_operation,
          [] (edit &e) { e.stack[0].params.name = "no such operation"; });
  breaks (problem::blending, [] (edit &e) { e.stack[3].opacity = .5f; });
  breaks (problem::blending,
          [] (edit &e) { e.stack[0].mode = dt_develop_blend_mode_t (9); });
  breaks (problem::blending,
          [] (edit &e) { e.stack[0].mode = dt_develop_blend_mode_t (0x7f); });
  breaks (problem::layer, [] (edit &e)
            { e.stack[1].params = overlay_settings{ { {}, third } }; });
  breaks (problem::duplicate_instance,
          [] (edit &e) { e.stack[1].id = first; });
  breaks (problem::missing_instance,
          [] (edit &e) { e.masks.at (band).producer = instance_id{ 9 }; });
  breaks (problem::missing_mask, [] (edit &e) { e.masks.erase (band); });
  breaks (problem::forward_mask,
          [] (edit &e) { e.masks.at (band).producer = second; });
  breaks (problem::cyclic_mask,
          [] (edit &e)
            {
              e.masks.at (band).value
                  = mask_group{ { both, DT_MASKS_COMBINE_REPLACE } };
            });
  breaks (problem::mask_values, [] (edit &e)
            { e.masks.at (band).value = threshold{ guide (7), {}, 0 }; });
  breaks (problem::document, [] (edit &e) { e.working = DT_COLORSPACE_SRGB; });
  breaks (problem::document, [] (edit &e) { e.input.kind = input_kind (9); });
  breaks (problem::document,
          [] (edit &e) { e.output.type = DT_COLORSPACE_FILE; });
  breaks (problem::document,
          [] (edit &e) { std::memset (e.output.filename, 'x', 512); });

  breaks (
      problem::wrong_picture,
      [] (edit &e) { std::swap (e.stack[0], e.stack[1]); }, _raw ());
  breaks (
      problem::wrong_picture, [] (edit &e) { e.stack[1].enabled = false; },
      _raw ());
  breaks (
      problem::mask_stage,
      [] (edit &e) { e.masks = { { band, { first, .5f } } }; }, _raw ());
  breaks (
      problem::missing_fact,
      [] (edit &e) { e.input.kind = input_kind::xtrans; }, _raw ());
  // what a file does not record cannot be asked for
  const auto unknown = [] (edit &e) { e.input.color = sensor_color::unknown; };
  breaks (problem::missing_fact, unknown, _raw ());
  auto balanced = _raw ();
  balanced.stack[0].params = rawprepare_settings{ { { 2, 1, 1, 1 } } };
  unknown (balanced);
  _check (validate_order (balanced).has_value ());
  for (const auto color : { sensor_color::unknown, sensor_color::calibrated })
    breaks (
        problem::missing_fact,
        [&] (edit &e)
          {
            e.input.color = color;
            e.stack.push_back (
                { instance_id{ 7 },
                  channelmixerrgb_settings{ scene_illuminant::as_shot } });
          },
        balanced);
  // an operation that is added by hand fits any original
  for (const auto kind : { input_kind::rgb, input_kind::bayer })
    {
      auto image = kind == input_kind::rgb ? _picture () : balanced;
      for (const auto *spec : operations ())
        if (spec->reads == picture::rgb
            && spec->name != std::string ("overlay"))
          _check (insert_default (image,
                                  { instance_id{ 9 }, defaults (spec->name) })
                      .has_value ());
    }
  // profiles that can replace what the original says
  const auto assigned
      = [] (edit image, dt_colorspaces_color_profile_type_t type)
    {
      image.color.profile = type;
      return validate_order (image).has_value ();
    };
  _check (assigned (_picture (), DT_COLORSPACE_ADOBERGB)
          && assigned (_picture (), DT_COLORSPACE_PQ_P3)
          && assigned (_picture (), DT_COLORSPACE_LAB)
          && !assigned (_picture (), DT_COLORSPACE_STANDARD_MATRIX)
          && !assigned (_picture (), DT_COLORSPACE_FILE));
  _check (assigned (_raw (), DT_COLORSPACE_LIN_REC2020)
          && assigned (_raw (), DT_COLORSPACE_SRGB)
          && !assigned (_raw (), DT_COLORSPACE_DISPLAY));
  // the message for the user names the operation and what it needs
  auto rgb = _picture ();
  rgb.stack[0].params = exposure_settings{ .deflicker = true };
  const auto error = validate_order (rgb).error ();
  _check (error.what == problem::missing_fact && error.operation == "exposure"
          && error.instance == first && error.fact);
}

struct garbage
{
  std::mt19937 random;

  std::uint32_t
  below (std::uint32_t n)
  {
    return random () % n;
  }

  float
  number ()
  {
    constexpr float values[]{ not_a_number, infinite, -infinite, 0,
                              -0.f,         1,        -1,        .5f,
                              1e30f,        1e-40f };
    const auto n = below (std::size (values) + 2);
    return n < std::size (values)
               ? values[n]
               : std::uniform_real_distribution<float> (-2, 2) (random);
  }

  mask_point
  point ()
  {
    return { number (), number () };
  }

  drawn_shape
  shape ()
  {
    switch (below (3))
      {
      case 0:
        return ellipse{ point (), number (), number (), number (), number () };
      case 1:
        return gradient{ point (), number (), number (), number () };
      default:
        stroke s{ {}, bool (below (2)) };
        for (auto n = below (5); n; --n)
          s.knots.push_back ({ point (), number (), number (), number () });
        return s;
      }
  }

  field_value
  value ()
  {
    switch (below (8))
      {
      case 0:
        return std::int32_t (random ());
      case 1:
        return bool (below (2));
      case 2:
        return std::string (below (3), char (below (3)));
      case 3:
        return std::vector<float> (below (4), number ());
      case 4:
        return shape ();
      case 5:
        return layer_source{ {}, instance_id{ below (6) } };
      case 6:
        return std::vector<operation_record> (below (3));
      default:
        return number ();
      }
  }

  void
  change (instance &item)
  {
    auto &fields = item.params.fields;
    switch (below (8))
      {
      case 0:
        item.id.value = below (7);
        break;
      case 1:
        item.params
            = defaults (operations ()[below (operations ().size ())]->name);
        break;
      case 2:
        if (!fields.empty ())
          std::next (fields.begin (), below (fields.size ()))->second
              = value ();
        break;
      case 3:
        item.params.name.resize (below (12), 'x');
        break;
      case 4:
        item.opacity = number ();
        break;
      case 5:
        item.mode = dt_develop_blend_mode_t (below (128));
        break;
      case 6:
        item.blend_ev = number ();
        break;
      default:
        item.enabled = !item.enabled;
      }
  }

  void
  change (mask &part)
  {
    switch (below (7))
      {
      case 0:
        part.producer.value = below (6);
        break;
      case 1:
        part.value
            = parametric{ guide (below (2)),
                          mask_channel (below (20)),
                          { number (), number (), number (), number () } };
        break;
      case 2:
        part.value = mask_group{ { mask_id{ below (5) },
                                   dt_masks_combine_t (below (8)), true,
                                   number () } };
        break;
      case 3:
        part.value
            = threshold{ guide (below (3)), channel (below (4)), number () };
        break;
      case 4:
        part.refine.contrast = number ();
        break;
      case 5:
        part.opacity = number ();
        break;
      default:
        std::visit ([&] (auto s) { part.value = s; }, shape ());
      }
  }

  void
  change (edit &image)
  {
    const auto what = below (10);
    if (what < 5 && !image.stack.empty ())
      change (image.stack[below (image.stack.size ())]);
    else if (what < 8 && !image.masks.empty ())
      change (std::next (image.masks.begin (), below (image.masks.size ()))
                  ->second);
    else if (what == 8 && image.stack.size () > 1)
      std::swap (image.stack[below (image.stack.size ())],
                 image.stack[below (image.stack.size ())]);
    else if (below (2))
      image.input = { input_kind (below (6)), sensor_color (below (4)) };
    else
      image.color
          = { dt_colorspaces_color_profile_type_t (int (below (32)) - 1),
              below (2) ? std::optional{ asset_id{ { 3 } } } : std::nullopt,
              color_gamut (below (5)) };
  }
};

// any value of the type has an answer, and the valid ones are those that can
// be saved and read
static void
_total ()
{
  garbage g{ std::mt19937 (11) };
  int valid = 0, invalid = 0;
  for (int i = 0; i < 40000; ++i)
    {
      auto image = i % 2 ? _raw () : _picture ();
      for (auto n = g.below (4); n; --n)
        g.change (image);
      const auto result = validate_order (image);
      (result ? valid : invalid)++;
      if (!result)
        {
          explain (result.error ());
          continue;
        }
      const auto bytes = encode_edit (*result);
      const auto read = decode_edit (bytes);
      _check (*read == image && encode_edit (read) == bytes);
      // each mask comes after its parts, so that one pass computes them
      std::set<mask_id> before;
      for (const auto id : result->masks ())
        {
          if (const auto *group
              = std::get_if<mask_group> (&image.masks.at (id).value))
            for (const auto &member : group->members)
              _check (before.contains (member.child));
          _check (before.insert (id).second);
        }
      _check (before.size () == image.masks.size ()
              && result->operations ().size () == image.stack.size ());
    }
  _check (valid > 5000 && invalid > 5000);
}

// damaged bytes are refused or make another valid edit
static void
_bytes ()
{
  std::mt19937 random (5);
  int refused = 0, read = 0;
  for (int i = 0; i < 20000; ++i)
    {
      auto bytes = encode_edit (cases::valid (i % 2 ? _raw () : _picture ()));
      for (auto n = 1 + random () % 3; n; --n)
        bytes[random () % bytes.size ()] = random ();
      try
        {
          const auto image = decode_edit (bytes);
          _check (*decode_edit (encode_edit (image)) == *image);
          ++read;
        }
      catch (const std::invalid_argument &)
        {
          ++refused;
        }
    }
  _check (refused > 1000 && read > 1000);
}

// the longest parts that are valid can be saved and read, and one more is
// refused before
static void
_limits ()
{
  constexpr std::size_t many = 65536;
  const auto fits = [] (std::size_t limit, auto fill)
    {
      auto image = _picture ();
      fill (image, limit);
      const auto valid = validate_order (image);
      _check (valid && *decode_edit (encode_edit (*valid)) == image);
      fill (image, limit + 1);
      _check (!validate_order (image));
    };
  fits (4096,
        [] (edit &e, std::size_t n) { e.stack[0].name.assign (n, 'x'); });
  fits (1024, [] (edit &e, std::size_t n)
          { e.masks.at (band).name.assign (n, 'x'); });
  fits (many,
        [] (edit &e, std::size_t n)
          {
            stroke s{ { n, { { .5f, .5f }, .1f } }, false };
            e.masks.at (outline).value = s;
          });
  fits (many,
        [] (edit &e, std::size_t n)
          {
            mask_group group;
            group.members.assign (n, { outline, DT_MASKS_COMBINE_MAXIMUM });
            e.masks.at (both).value = std::move (group);
          });
  fits (many,
        [] (edit &e, std::size_t n)
          {
            auto &list = std::get<std::vector<operation_record>> (
                e.stack[2].params.fields.at ("strokes"));
            list.resize (n, list.front ());
          });
  fits (many,
        [] (edit &e, std::size_t n)
          {
            for (auto i = e.stack.size (); i < n; ++i)
              e.stack.push_back ({ instance_id{ std::int64_t (i) + 1 },
                                   exposure_settings{} });
          });
  fits (many,
        [] (edit &e, std::size_t n)
          {
            for (auto i = e.masks.size (); i < n; ++i)
              e.masks.emplace (mask_id{ std::int64_t (i) + 1 },
                               mask{ first, .5f });
          });
  fits (sizeof (dt_color_target_t::filename) - 1, [] (edit &e, std::size_t n)
          { std::memset (e.output.filename, 'x', n); });
}

// fragments add up behind an edit
static void
_fragments ()
{
  const auto picture = cases::valid (_picture ()),
             raw = cases::valid (_raw ());
  _check (*present (append_fragment (*picture, cases::fragment (edit{})))
          == *picture);
  const auto part = present (detach (picture));
  _check (part->stack == picture->stack && part->masks == picture->masks);
  const auto saved = encode_fragment (part);
  _check (*decode_fragment (saved) == *part);

  const auto joined = present (append_fragment (*raw, part));
  _check (
      joined->stack.size () == 7 && joined->masks.size () == 3
      && std::ranges::equal (raw->stack, std::span (joined->stack).first (3)));
  const auto again = present (append_fragment (*joined, part));
  _check (again->stack.size () == 10 && again->masks.size () == 6);
  _check (
      std::ranges::count_if (again->stack, [] (const instance &item)
                               { return item.params.is<crop_settings> (); })
      == 1);
  _check (cases::step<crop_settings> (*again)
          == cases::step<crop_settings> (*joined));

  // what a new edit already does is not done twice
  auto fresh = _raw ();
  const auto look = present (detach (cases::valid (fresh)));
  fresh.stack.back ().params = exposure_settings{ 2 };
  const auto restored = present (replace_operations (fresh, look));
  _check (restored->stack.size () == fresh.stack.size ()
          && restored->stack.back ().params == _raw ().stack.back ().params);

  // the light of the scene is adapted once, and all else adds up
  auto lit = _raw ();
  lit.stack.push_back ({ instance_id{ 5 }, channelmixerrgb_settings{
                                               scene_illuminant::as_shot } });
  lit.stack.push_back ({ instance_id{ 6 }, exposure_settings{ 1 } });
  auto warm = lit;
  warm.stack[3].params
      = channelmixerrgb_settings{ scene_illuminant::custom, .4f, .4f };
  const auto style = present (detach (cases::valid (warm)));
  const auto count = [] (const edit &e, std::string_view name)
    {
      return std::ranges::count (
          e.stack, name,
          [] (const instance &i) { return std::string_view (i.params.name); });
    };
  // what refers to the replaced instance refers to its successor
  lit.masks = { { band, { instance_id{ 5 }, parametric{} } } };
  lit.stack.back ().coverage = band;
  const auto once = present (append_fragment (lit, style));
  const auto twice = present (append_fragment (*once, style));
  for (const auto *e : { &once, &twice })
    _check (count (**e, "channelmixerrgb") == 1
            && (*e)->stack[3].id == instance_id{ 5 }
            && (*e)->stack[3].params == warm.stack[3].params
            && (*e)->masks == lit.masks);
  _check (count (lit, "exposure") == 2 && count (*once, "exposure") == 4
          && count (*twice, "exposure") == 6);
  // in a part of the picture it is a second light. one that changes nothing or
  // is off has no light to give or to take
  const auto after = [&] (auto change)
    {
      auto other = warm;
      change (other);
      return count (*present (append_fragment (
                        lit, present (detach (cases::valid (other))))),
                    "channelmixerrgb");
    };
  _check (after ([] (edit &) {}) == 1);
  _check (after (
              [] (edit &e)
                {
                  e.masks = { { outline, { instance_id{ 5 }, .5f } } };
                  e.stack[3].coverage = outline;
                })
          == 2);
  _check (after ([] (edit &e) { e.stack[3].enabled = false; }) == 2);
  _check (after (
              [] (edit &e)
                {
                  e.stack[3].params
                      = channelmixerrgb_settings{ scene_illuminant::custom };
                })
          == 2);
  // two that were added by hand are valid, and so is a style of them
  auto both_lights = warm;
  both_lights.stack.push_back ({ instance_id{ 9 }, lit.stack[3].params });
  const auto pair = present (detach (cases::valid (both_lights)));
  const auto paired = present (append_fragment (lit, pair));
  _check (
      count (*paired, "channelmixerrgb") == 2
      && count (*present (append_fragment (*paired, pair)), "channelmixerrgb")
             == 2);

  // a fragment can follow a fact that only some originals have
  const auto measured = present (detach (raw));
  _check (measured->stack.size () == 2
          && measured->stack.front ().params.is<demosaic_settings> ()
          && append_fragment (*raw, measured).has_value ()
          && append_fragment (*picture, measured).error ().what
                 == edit_problem::missing_fact);

  auto full = _picture ();
  full.stack[0].id.value = std::numeric_limits<std::int64_t>::max ();
  full.stack[1].params = overlay_settings{ { {}, full.stack[0].id } };
  for (auto &[id, m] : full.masks)
    m.producer = full.stack[0].id;
  _check (append_fragment (full, part).error ().what
          == edit_problem::identities);
}

int
main ()
{
  _rules ();
  _total ();
  _bytes ();
  _limits ();
  _fragments ();
}
