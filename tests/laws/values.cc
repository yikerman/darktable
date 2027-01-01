/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

// edits as values: their saved form, their order, copies and history

#include "ir/edit_codec.h"
#include "session/edit_session.h"
#include "tests/laws/edits.hpp"
#include "tests/laws/options.hpp"

#include <cstdio>
#include <cstdlib>
#include <set>
#include <source_location>
#include <span>

using namespace dt;
using namespace dt::laws;

namespace
{
struct trial
{
  std::uint64_t seed;
  dice d;

  void
  check (bool value,
         std::source_location at = std::source_location::current ()) const
  {
    if (value)
      return;
    std::fprintf (stderr,
                  "values.cc:%u failed\n  repeat: test_LAWS_VALUES --cases 1 "
                  "--seed %llu\n",
                  at.line (), (unsigned long long)seed);
    std::exit (1);
  }
};

asset_id
_asset (dice &d)
{
  asset_id id{};
  for (auto &byte : id.bytes)
    byte = std::uint8_t (d.below (256));
  return id;
}

std::string
_name (dice &d)
{
  std::string text;
  for (int n = d.below (9); n; --n)
    text += d.among ({ 'a', ' ', '\n', '"', '\xc3', '\xa9' });
  return text;
}

// these take every member apart, so that a new one does not compile here
// until it varies. the laws of the saved form then ask for it
void
_vary (dice &d, dt_color_target_t &target, std::optional<asset_id> &asset)
{
  auto &[type, filename, intent, bpc, peak] = target;
  type = d.among ({ DT_COLORSPACE_SRGB, DT_COLORSPACE_FILE,
                    DT_COLORSPACE_PQ_P3, DT_COLORSPACE_PROPHOTO_RGB });
  const auto name = _name (d);
  std::ranges::fill (filename, 0);
  std::ranges::copy (name, filename);
  intent = d.upto (DT_INTENT_ABSOLUTE_COLORIMETRIC);
  bpc = d.below (2);
  peak = d.number (0, 10000);
  asset.reset ();
  if (dt_color_target_uses_profile (type))
    asset = _asset (d);
}

void
_vary (dice &d, input_color &color, const input_traits &original)
{
  auto &[profile, icc, gamut] = color;
  gamut = d.upto (color_gamut::rec2020);
  if (original.kind == input_kind::monochrome
      || original.kind == input_kind::four_color)
    return;
  profile = d.among ({ DT_COLORSPACE_NONE, DT_COLORSPACE_FILE,
                       DT_COLORSPACE_LIN_REC2020,
                       original.color_sensor () ? DT_COLORSPACE_DNG_LOOK
                                                : DT_COLORSPACE_ADOBERGB });
  icc.reset ();
  if (profile == DT_COLORSPACE_FILE)
    icc = _asset (d);
}

void
_vary (dice &d, instance &item)
{
  auto &[id, params, enabled, coverage, opacity, mode, name, blend_ev,
         blend_enabled, locked, name_edited] = item;
  blend_enabled = d.one_in (2);
  // any_edit() chose the others already
  name = _name (d);
  name_edited = !name.empty () && d.one_in (2);
}

void
_vary (dice &d, mask &part, picture stage)
{
  auto &[producer, value, opacity, invert, enabled, refine, name] = part;
  auto &[from, feather, blur, contrast, brightness, details, first] = refine;
  first = d.one_in (2);
  name = _name (d);
  if (d.one_in (6))
    value = _asset (d);
  if (auto *group = std::get_if<mask_group> (&value))
    for (auto &member : group->members)
      {
        auto &[child, combine, on, strength, inverse, edge] = member;
        on = d.one_in (2);
        const auto member_brightness = d.number (-1, 1);
        edge.brightness = stage == picture::mosaic ? 0.f : member_brightness;
      }
}

edit
_any (dice &d)
{
  auto result = *any_edit (d, any_photograph (d));
  auto &[source, input, color, working, stack, masks, output, profile]
      = result;
  source.bytes = _asset (d).bytes;
  _vary (d, color, input);
  _vary (d, output, profile);
  for (auto &item : stack)
    _vary (d, item);
  for (auto &[id, part] : masks)
    {
      const auto &producer = *find_instance (result, part.producer);
      const auto stage
          = operation (producer.params.name).formats (input.kind).gives;
      _vary (d, part, stage);
    }
  return result;
}

bool
_refused (auto call)
{
  try
    {
      call ();
    }
  catch (const std::invalid_argument &)
    {
      return true;
    }
  return false;
}

void
_validation (const trial &t, const valid_edit &image)
{
  const auto again = validate_order (*image);
  t.check (again && **again == *image
           && std::ranges::equal (again->masks (), image.masks ()));
  t.check (image.operations ().size () == image->stack.size ());
  for (std::size_t i = 0; i < image->stack.size (); ++i)
    {
      const auto &op = image.operations ()[i];
      t.check (op.spec->write (op.settings) == image->stack[i].params.fields);
    }
  // each mask once, after those that it combines
  std::set<mask_id> before;
  for (const auto id : image.masks ())
    {
      if (const auto *group
          = std::get_if<mask_group> (&image->masks.at (id).value))
        for (const auto &member : group->members)
          t.check (before.contains (member.child));
      t.check (before.insert (id).second);
    }
  t.check (before.size () == image->masks.size ());
}

void
_saved (trial &t, const valid_edit &image)
{
  auto writable = *image;
  for (auto &item : writable.stack)
    item.mask_locked = t.d.one_in (2);
  const auto bytes = encode_edit (checked (validate_order (writable)));
  const auto read = decode_edit (bytes);
  t.check (*read == writable && encode_edit (read) == bytes);

  constexpr auto header_size = sizeof ("darktable-edit") + sizeof ("version")
                               + sizeof (edit_encoding);
  const auto current_header = std::span (bytes).first (header_size);
  // readable older encodings can differ from the current saved form
  for (int i = 0; i < 20; ++i)
    {
      auto damaged = bytes;
      const auto at = std::size_t (t.d.below (int (bytes.size ())));
      switch (t.d.below (3))
        {
        case 0:
          damaged.resize (at);
          break;
        case 1:
          damaged.insert (damaged.begin () + std::ptrdiff_t (at),
                          std::uint8_t (t.d.below (256)));
          break;
        default:
          damaged[at] ^= std::uint8_t (1 + t.d.below (255));
        }
      std::optional<valid_edit> other;
      if (_refused ([&] { other = decode_edit (damaged); }))
        continue;
      const auto canonical = encode_edit (*other);
      if (std::ranges::equal (std::span (damaged).first (header_size),
                              current_header))
        t.check (canonical == damaged);
      else
        {
          const auto upgraded = decode_edit (canonical);
          t.check (*upgraded == **other
                   && encode_edit (upgraded) == canonical);
        }
    }
}

// the same but for the identities, which count up
edit_fragment
_renamed (const edit_fragment &parts)
{
  std::map<instance_id, instance_id> instances;
  std::map<mask_id, mask_id> masks;
  for (const auto &item : parts.stack)
    instances.emplace (item.id,
                       instance_id{ std::int64_t (instances.size ()) });
  for (const auto &[id, part] : parts.masks)
    masks.emplace (id, mask_id{ std::int64_t (masks.size ()) });
  edit_fragment result{ parts.stack, {} };
  for (auto &item : result.stack)
    {
      item.id = instances.at (item.id);
      if (item.coverage)
        item.coverage = masks.at (*item.coverage);
      if (auto *layer = layer_of (item.params);
          layer && !layer->revision && layer->through)
        layer->through = instances.at (*layer->through);
    }
  for (auto [id, part] : parts.masks)
    {
      part.producer = instances.at (part.producer);
      if (auto *group = std::get_if<mask_group> (&part.value))
        for (auto &member : group->members)
          member.child = masks.at (member.child);
      result.masks.emplace (masks.at (id), std::move (part));
    }
  return result;
}

void
_fragments (const trial &t, const valid_edit &image)
{
  const auto parts = detach (image);
  if (!parts)
    {
      // something refers to the steps of the sensor
      t.check (image->input.kind != input_kind::rgb);
      return;
    }
  const auto saved = encode_fragment (*parts);
  const auto decoded = decode_fragment (saved);
  t.check (*decoded == **parts && decoded.choices () == parts->choices ());

  // an RGB original has no demosaic stage. a mask or layer that needs its
  // output must still have a producer
  auto rgb = **parts;
  std::erase_if (rgb.stack, [] (const instance &item)
                   { return item.params.name == "demosaic"; });
  const auto expected = validate_fragment (std::move (rgb));
  const auto alone = append_fragment ({}, *parts);
  if (alone)
    t.check (expected
             && _renamed (*present (detach (*alone)))
                    == _renamed (**expected));
  else
    t.check (alone.error ().what == edit_problem::missing_fact
             || (!expected && alone.error ().what == expected.error ().what));

  // behind the edit itself, everything has a new identity or takes the place
  // of what an edit does once
  const auto twice = append_fragment (*image, *parts);
  const auto once = [&] (const instance &item)
    {
      const auto &spec = operation (item.params.name);
      return spec.instances == instance_policy::single
             || (spec.instances == instance_policy::saved_multiple
                 && std::ranges::count_if (
                        (*parts)->stack, [&] (const instance &other)
                          { return item.params.name == other.params.name; })
                        == 1)
             || (item.enabled && !item.coverage
                 && present (bind_operation (item.params)).unique ());
    };
  if (!twice)
    {
      // a replacement may read a mask from an appended copy directly or
      // through one of its groups
      const auto &error = twice.error ();
      t.check (error.what == edit_problem::forward_mask && error.instance);
      const auto *reader = find_instance (*image, *error.instance);
      t.check (reader && once (*reader));
      const auto appended = [&] (mask_id id)
        {
          return !once (
              *find_instance (*image, image->masks.at (id).producer));
        };
      if (reader->coverage && appended (*reader->coverage))
        return;
      t.check (std::ranges::any_of (
          (*parts)->masks,
          [&] (const auto &entry)
            {
              const auto &part = entry.second;
              const auto *group = std::get_if<mask_group> (&part.value);
              return part.producer == reader->id && group
                     && std::ranges::any_of (group->members, appended,
                                             &mask_member::child);
            }));
      return;
    }
  const auto count = std::ranges::count_if ((*parts)->stack, once);
  t.check ((*twice)->stack.size ()
           == image->stack.size () + (*parts)->stack.size ()
                  - std::size_t (count));
  for (const auto &item : image->stack)
    t.check (find_instance (**twice, item.id) != nullptr);
}

void
_changes (trial &t, const valid_edit &image)
{
  instance_id last{ 0 };
  mask_id last_mask{ 0 };
  for (const auto &item : image->stack)
    last = std::max (last, item.id);
  if (!image->masks.empty ())
    last_mask = image->masks.rbegin ()->first;

  // what comes in goes out again
  const instance added{ { last.value + 1 }, defaults ("exposure") };
  const auto more = present (insert_default (*image, added));
  t.check (**remove_instance (*more, added.id) == *image);
  if (image->stack.empty ())
    return;

  // and what moves can move back
  const auto from = std::size_t (t.d.below (int (image->stack.size ())));
  const auto to = std::size_t (t.d.below (int (image->stack.size ())));
  const auto next = [&] (std::size_t i) -> std::optional<instance_id>
    {
      return i + 1 < image->stack.size ()
                 ? std::optional{ image->stack[i + 1].id }
                 : std::nullopt;
    };
  if (from != to)
    if (const auto moved
        = move_instance (*image, image->stack[from].id, image->stack[to].id))
      t.check (**move_instance (**moved, image->stack[from].id, next (from))
               == *image);

  // copies stand behind their originals and change none of them
  const auto a = std::min (from, to), b = std::max (from, to);
  if (const auto copied
      = duplicate_instances (*image, image->stack[a].id, image->stack[b].id,
                             { last.value + 1 }, { last_mask.value + 1 }))
    {
      auto rest = **copied;
      const auto first = rest.stack.begin () + std::ptrdiff_t (b) + 1;
      rest.stack.erase (first, first + std::ptrdiff_t (b - a) + 1);
      std::erase_if (rest.masks, [&] (const auto &entry)
                       { return entry.first > last_mask; });
      t.check (rest == *image);
    }
}

// a list of edits and a place in it say the same as the session
void
_history (trial &t, const photograph &photo)
{
  std::vector<valid_edit> past{ any_edit (t.d, photo) };
  std::size_t now = 0;
  edit_session session (past.front ());
  std::optional<gesture> drag;
  auto shown = past.front ();
  const auto accept = [&] (const valid_edit &next)
    {
      if (*next == *past[now])
        return edit_result::unchanged;
      past.resize (now + 1, next);
      past.push_back (next);
      ++now;
      return edit_result::changed;
    };
  for (int i = 0; i < 30; ++i)
    {
      const auto next = t.d.one_in (4) ? past[now] : any_edit (t.d, photo);
      switch (t.d.below (6))
        {
        case 0:
          t.check (session.apply (next)
                   == (drag ? edit_result::rejected : accept (next)));
          break;
        case 1:
          t.check (session.undo () == (!drag && now > 0));
          now -= !drag && now > 0;
          break;
        case 2:
          t.check (session.redo () == (!drag && now + 1 < past.size ()));
          now += !drag && now + 1 < past.size ();
          break;
        case 3:
          if (!past[now]->stack.empty ())
            {
              const auto begun = session.begin (past[now]->stack.front ().id);
              t.check (begun.has_value () == !drag);
              if (begun)
                {
                  drag = begun;
                  shown = past[now];
                }
            }
          break;
        case 4:
          if (drag)
            {
              t.check (session.update (*drag, next)
                       == (*next == *shown ? edit_result::unchanged
                                           : edit_result::changed));
              shown = next;
            }
          break;
        default:
          if (drag && t.d.one_in (2))
            {
              t.check (session.finish (*drag) == accept (shown));
              drag.reset ();
            }
          else if (drag)
            {
              t.check (session.cancel (*drag)
                       == (*shown == *past[now] ? edit_result::unchanged
                                                : edit_result::changed));
              drag.reset ();
            }
        }
      t.check (*session.accepted () == *past[now]
               && *session.current () == (drag ? *shown : *past[now])
               && session.revisions ().size () == past.size ()
               && session.dragging () == drag);
    }

  if (drag)
    session.cancel (*drag);
  if (past.size () < 2)
    return;

  // a restored list can have several rows beyond the point of the change
  const auto cut = std::size_t (t.d.below (int (past.size () - 1)));
  session.select (past[cut], cut);
  const auto result
      = t.d.one_in (3)
            ? session.reset_history ({ past.front (), t.d.one_in (2) })
            : session.reshape (t.d.among (
                  { history_edit::compress, history_edit::truncate }));
  t.check (result == edit_result::changed && session.undo ());
  const auto selected
      = std::size_t (t.d.from (int (cut + 1), int (past.size () - 1)));
  t.check (session.select (past[selected], selected) == edit_result::changed);
  for (auto i = selected; i > cut; --i)
    t.check (session.undo ());
  for (auto i = cut; i < selected; ++i)
    t.check (session.redo ());
  t.check (session.selected () == selected
           && session.current () == past[selected]
           && std::ranges::equal (session.revisions (), past)
           && !session.initial_after_reset ());
  for (std::size_t i = 1; i < past.size (); ++i)
    t.check (session.before (i) == past[i - 1]);
}
}

int
main (int argc, char **argv)
{
  const auto run = parse_effort ({ argv + 1, argv + argc });
  if (!run)
    return 2;
  for (int i = 0; i < run->cases; ++i)
    {
      const auto seed = run->seed + i;
      trial t{ seed, dice (seed) };
      const auto varied = validate_order (_any (t.d));
      t.check (varied.has_value ());
      _validation (t, *varied);
      _saved (t, *varied);
      _fragments (t, *varied);
      _changes (t, *varied);
      _history (t, any_photograph (t.d));
    }
}
