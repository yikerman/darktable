/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

// whatever an edit holds, all ways to evaluate it give one picture: complete,
// a part, in tiles, from the cache and on a device

#include "runtime/dispatch.h"
#include "tests/laws/edits.hpp"
#include "tests/laws/op_laws.hpp"
#include "tests/laws/pictures.hpp"

#include <cstdio>
#include <format>
#include <numeric>

using namespace dt;
using namespace dt::laws;

namespace
{
using finding = std::optional<std::string>;

struct trial
{
  photograph photo;
  valid_edit image;
  render_options options;
};

trial
_trial (std::uint64_t seed)
{
  dice d (seed);
  auto photo = any_photograph (d);
  auto image = any_edit (d, photo);
  auto options = any_options (d, *image, photo.original);
  return { std::move (photo), std::move (image), std::move (options) };
}

evaluated_image
_whole (const trial &t, const decoded_image &original)
{
  return evaluate_photo (
      capture_request (t.image, t.photo.available, t.options), original);
}

// the same original with other samples
decoded_image
_disturbed (dice &d, const decoded_image &original, float amount)
{
  auto result = original;
  const auto change = [&] (const auto &from)
    {
      auto to = image_buffer::allocate (from.bounds (), from.format (),
                                        from.grid ());
      const auto r = from.bounds ();
      for (int y = r.y; y < r.y + r.height; ++y)
        for (int x = r.x; x < r.x + r.width; ++x)
          for (int c = 0; c < from.channels (); ++c)
            to (x, y, c)
                = float (from (x, y, c))
                  * (c == 3 ? 1 : 1 + amount * (d.one_in (2) ? 1 : -1));
      return to;
    };
  result.pixels = std::visit ([&] (const auto &p) { return change (p); },
                              original.pixels);
  return result;
}

struct comparison
{
  const effort &run;
  std::map<std::string, std::pair<float, std::uint64_t>> largest{};
  std::uint64_t seed = 0;
  int reused = 0, overflowed = 0;

  void
  note (const std::string &law, float difference)
  {
    const auto most = largest.try_emplace (law, difference, seed).first;
    if (difference > most->second.first)
      most->second = { difference, seed };
  }

  // how much the picture may differ for a reason that changes nothing but
  // the rounding: as much as it does for an original that is off by so
  // little. a few such originals show the order of it and not the most, so
  // ten times that
  struct tolerance
  {
    float relative;
    std::vector<evaluated_image> disturbed{};
    // a filter rounds relative to the brightest sample that it adds
    float rounding = 0;
  };

  finding
  same (const std::string &law, const image_buffer &a, const image_buffer &b,
        pixel_rect region, const tolerance &allowed, auto member)
  {
    const auto r = a.bounds ();
    sample_difference worst;
    double most = 0;
    for (int y = region.y; y < region.y + region.height; ++y)
      for (int x = region.x; x < region.x + region.width; ++x)
        for (int c = 0; c < a.channels (); ++c)
          {
            const float u = a (x, y, c), v = b (x, y, c);
            if (u == v)
              continue;
            float unsure = allowed.rounding / 10;
            for (const auto &other : allowed.disturbed)
              for (int j = std::max (r.y, y - 1);
                   j <= std::min (r.y + r.height - 1, y + 1); ++j)
                for (int i = std::max (r.x, x - 1);
                     i <= std::min (r.x + r.width - 1, x + 1); ++i)
                  unsure
                      = std::max (unsure, std::abs ((*member (other)) (i, j, c)
                                                    - a (i, j, c)));
            const auto limit = allowed.relative * std::max (1.f, std::abs (u))
                               + 10 * unsure;
            const auto off = std::abs (u - v) / limit;
            if (!(off <= most))
              {
                most = off;
                worst = { std::abs (u - v), x, y, c, u, v };
              }
          }
    note (law, float (most));
    if (most <= 1)
      return {};
    return std::format ("{},{} channel {} is {} and not {}, {} times what is "
                        "allowed",
                        worst.x, worst.y, worst.c, worst.actual,
                        worst.expected, most);
  }

  finding
  same (const std::string &law, const evaluated_image &a,
        const evaluated_image &b, pixel_rect region, const tolerance &allowed)
  {
    if (a.plane.has_value () != b.plane.has_value ()
        || a.detail.has_value () != b.detail.has_value ()
        || a.observations.size () != b.observations.size ())
      return "another set of results";
    if (a.pixels.format () != b.pixels.format ()
        || a.pixels.grid () != b.pixels.grid ()
        || !contains (b.pixels.bounds (), region))
      return "another format, grid or size";
    if (auto bad = same (law, a.pixels, b.pixels, region, allowed,
                         [] (const evaluated_image &e) { return &e.pixels; }))
      return bad;
    if (a.plane)
      if (auto bad
          = same (law + ", mask", *a.plane, *b.plane, region, allowed,
                  [] (const evaluated_image &e) { return &*e.plane; }))
        return "mask: " + *bad;
    if (a.detail)
      if (auto bad
          = same (law + ", detail", *a.detail, *b.detail, region, allowed,
                  [] (const evaluated_image &e) { return &*e.detail; }))
        return "detail: " + *bad;
    return {};
  }
};

finding
_observed (const evaluated_image &a, const evaluated_image &b)
{
  for (std::size_t i = 0; i < a.observations.size (); ++i)
    {
      const auto &u = a.observations[i], &v = b.observations[i];
      if (u.request != v.request || u.format != v.format || u.grid != v.grid)
        return "another measurement";
      if (const auto *p = std::get_if<picker_values> (&u.values))
        {
          const auto &q = std::get<picker_values> (v.values);
          if (p->mean != q.mean || p->minimum != q.minimum
              || p->maximum != q.maximum)
            return "the picker shows another color";
        }
      else if (!std::ranges::equal (
                   std::get<scope_counts> (u.values).values (),
                   std::get<scope_counts> (v.values).values ()))
        return "the scope counts other samples";
    }
  return {};
}

comparison::tolerance
_rounding (const trial &t, int pictures = 2)
{
  // each operation adds its own rounding, and the later ones act on it
  float sum = 1e-6f;
  for (const auto &item : t.image->stack)
    {
      const auto *said = statement_for (item.params.name);
      sum += (said ? *said : statement{}).window.limit;
    }
  // the covariances of a guided filter are small differences of large sums
  for (const auto &[id, part] : t.image->masks)
    if (part.refine.feather > 0)
      sum = std::max (sum, 3e-5f);
  comparison::tolerance result{ sum };
  dice d (3);
  for (int i = 0; i < pictures; ++i)
    {
      auto image = *t.image;
      for (auto &item : image.stack)
        item.params = other_digits (d, item.params);
      auto other = t;
      other.image = validate_order (std::move (image)).value_or (t.image);
      // the picture has another size if a crop moved by a sample
      if (photo_bounds (*other.image, t.photo.original, t.options)
          != photo_bounds (*t.image, t.photo.original, t.options))
        other.image = t.image;
      result.disturbed.push_back (
          _whole (other, _disturbed (d, t.photo.original, sum)));
    }
  return result;
}

finding
_check (const trial &t, comparison &seen)
{
  const auto &original = t.photo.original;
  const auto request = capture_request (t.image, t.photo.available, t.options);
  const auto cold = evaluate_photo (request, original);
  auto allowed = _rounding (t);

  dice d (seen.seed + 1);
  const auto region = t.options.region;
  const tile_options tiles{ .width = d.from (7, 64),
                            .height = d.from (7, 64),
                            .device = seen.run.device };
  const memory_budget budget (std::size_t (4) << 30);
  if (seen.run.device != backend::cpu)
    {
      tile_stats stats;
      auto options = tiles;
      options.stats = &stats;
      const auto result = evaluate_tiled (request, original, budget, options);
      if (stats.retry_code)
        return std::format ("the device failed with {}", stats.retry_code);
      // most differences need no closer look. a tie of a direction shows only
      // in some of the pictures
      float limit = statement{}.device.limit;
      for (const auto &item : t.image->stack)
        if (const auto *said = statement_for (item.params.name))
          limit = std::max (limit, said->device.limit);
      allowed.relative = limit;
      if (!seen.same ("device", cold, result, region, allowed))
        return {};
      allowed = _rounding (t, 16);
      allowed.relative = limit;
      allowed.rounding = 1e-6f * largest (cold.pixels);
      return seen.same ("device, ties", cold, result, region, allowed);
    }

  const auto tiled = evaluate_tiled (request, original, budget, tiles);
  if (auto bad = seen.same ("tiles", cold, tiled, region, allowed))
    return std::format ("in tiles of {}x{}, ", tiles.width, tiles.height)
           + *bad;
  if (auto bad = _observed (cold, tiled))
    return bad;

  // the second result is that of the first
  render_dispatch renderer ({ .edge = tiles.width });
  render_stats stats;
  const auto first = renderer.render (request, original, {}, &stats);
  if (stats.reused)
    return "an empty cache had the picture";
  if (auto bad = seen.same ("tiles", cold, first, region, allowed))
    return "from the dispatcher, " + *bad;
  const auto warm = renderer.render (request, original, {}, &stats);
  if (auto bad = seen.same ("cache", first, warm, region, { 0 }))
    return "from the cache, " + *bad;
  if (auto bad = _observed (first, warm))
    return "from the cache, " + *bad;
  seen.reused += stats.reused;

  // another edit never gets the picture of this one
  auto changed = t;
  changed.image = any_change (d, t.photo, t.image);
  if (!t.options.measurements.empty ()
      || photo_bounds (*changed.image, original, t.options)
             != photo_bounds (*t.image, original, t.options))
    return {};
  const auto next
      = capture_request (changed.image, t.photo.available, t.options);
  if (auto bad = seen.same ("tiles", evaluate_photo (next, original),
                            renderer.render (next, original), region,
                            _rounding (changed)))
    return "from the cache after a change, " + *bad;
  return {};
}

// several extreme settings after another give light that no decoder does. an
// operation promises nothing for it, but that nothing breaks
bool
_too_bright (const trial &t, backend device)
{
  auto options = t.options;
  options.measurements.clear ();
  options.plane.reset ();
  options.format = { color_model::rgb, channel_role::alpha };
  options.grid = {};
  bool rgb = t.image->input.kind == input_kind::rgb;
  for (const auto &item : t.image->stack)
    {
      rgb |= operation (item.params.name).gives == picture::rgb;
      if (!rgb)
        continue;
      options.through = item.id;
      options.region = photo_bounds (*t.image, t.photo.original, options);
      const auto stage = evaluate_tiled (
          capture_request (t.image, t.photo.available, options),
          t.photo.original, memory_budget (SIZE_MAX), { .device = device });
      if (largest (stage.pixels) > 1e9f)
        return true;
      if (item.id == t.options.through)
        break;
    }
  return false;
}

finding
_run (const trial &t, comparison &seen)
{
  try
    {
      auto found = _check (t, seen);
      if (!found || !_too_bright (t, seen.run.device))
        return found;
      ++seen.overflowed;
      return {};
    }
  catch (const std::exception &error)
    {
      return std::string ("exception: ") + error.what ();
    }
}

// parts of the edit that the failure does not need go
void
_reduce (trial &t, finding &found, const comparison &seen)
{
  const auto attempt = [&] (const edit_change &image, render_options options)
    {
      if (!image)
        return;
      options.region = photo_bounds (**image, t.photo.original, options);
      trial simpler{ t.photo, *image, std::move (options) };
      auto unused = seen;
      if (auto still = _run (simpler, unused);
          still && !still->starts_with ("exception"))
        {
          t.image = simpler.image;
          t.options = simpler.options;
          found = std::move (still);
        }
    };
  auto plain = t.options;
  plain.measurements.clear ();
  attempt (t.image, plain);
  plain.grid = {};
  attempt (t.image, plain);
  const auto stack = t.image->stack;
  for (const auto &item : stack)
    {
      auto bare = *t.image;
      const auto at = std::ranges::find (bare.stack, item.id, &instance::id);
      if (at == bare.stack.end ())
        continue;
      at->coverage.reset ();
      at->opacity = 1;
      at->mode = DEVELOP_BLEND_NORMAL2;
      attempt (validate_order (bare), t.options);
      attempt (remove_instance (*t.image, item.id), t.options);
    }
  const auto masks = t.image->masks;
  for (const auto &[id, part] : masks)
    {
      auto fewer = *t.image;
      fewer.masks.erase (id);
      attempt (validate_order (fewer), t.options);
      auto simple = *t.image;
      if (const auto at = simple.masks.find (id); at != simple.masks.end ())
        {
          at->second.refine = {};
          attempt (validate_order (simple), t.options);
        }
    }
}
}

int
main (int argc, char **argv)
{
  const auto run = parse_effort ({ argv + 1, argv + argc }, { .cases = 400 });
  if (!run)
    return 2;
  comparison seen{ *run };
  for (int i = 0; i < run->cases; ++i)
    {
      seen.seed = run->seed + i;
      auto t = _trial (seen.seed);
      auto found = _run (t, seen);
      if (!found || run->measure)
        continue;
      _reduce (t, found, seen);
      std::fprintf (stderr,
                    "%s\n  %s%s\n  repeat: test_LAWS_EVALUATE%s --cases 1 "
                    "--seed %llu\n",
                    found->c_str (), describe (*t.image).c_str (),
                    describe (t.options).c_str (), argument (run->device),
                    (unsigned long long)seen.seed);
      return 1;
    }
  if (run->measure)
    for (const auto &[law, most] : seen.largest)
      std::printf ("%-16s %-12g of what is allowed, seed %llu\n", law.c_str (),
                   most.first, (unsigned long long)most.second);
  if (run->measure)
    std::printf ("%d of %d pictures are brighter than any file\n",
                 seen.overflowed, run->cases);
  // the generator prefers moderate settings
  if (run->cases >= 20 && 20 * seen.overflowed > run->cases)
    {
      std::fprintf (stderr, "%d of %d pictures are brighter than any file\n",
                    seen.overflowed, run->cases);
      return 1;
    }
  if (run->device == backend::cpu && run->cases >= 20 && !seen.reused)
    {
      std::fputs ("no picture came from the cache\n", stderr);
      return 1;
    }
}
