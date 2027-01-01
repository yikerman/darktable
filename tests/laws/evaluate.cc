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

#include <cmath>
#include <cstdio>
#include <format>

using namespace dt;
using namespace dt::laws;

namespace
{
enum class cause
{
  contract,
  numeric,
  exception
};

struct issue
{
  std::string what;
  cause why = cause::contract;

  issue
  with (const std::string &context) const
  {
    return { context + what, why };
  }
};

using finding = std::optional<issue>;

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

bool _too_bright (const trial &t, backend device);

constexpr float decoder_limit = 1e9f;

struct sample_domain
{
  const trial &image;
  backend device;
  bool overflowed = false, spoiled = false;

  bool
  bright ()
  {
    if (!overflowed)
      overflowed = _too_bright (image, device);
    return overflowed;
  }

  // only a finite stage outside the decoder range can explain matching
  // spoiled samples. keep checking every other sample and result
  bool
  equal (float u, float v)
  {
    if (std::isfinite (u))
      return u == v;
    if (u != v && !(std::isnan (u) && std::isnan (v)))
      return false;
    spoiled = bright ();
    return spoiled;
  }
};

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
    sample_domain *domain = nullptr;
    bool provisional = false;
  };

  finding
  same (const std::string &law, const image_buffer &a, const image_buffer &b,
        pixel_rect region, const tolerance &allowed, auto member)
  {
    const auto r = a.bounds ();
    const bool rgb = a.format ().model == color_model::rgb;
    bool only_extreme = true;
    sample_difference worst;
    double most = 0;
    for (int y = region.y; y < region.y + region.height; ++y)
      for (int x = region.x; x < region.x + region.width; ++x)
        for (int c = 0; c < a.channels (); ++c)
          {
            const float u = a (x, y, c), v = b (x, y, c);
            const bool color = rgb && c < 3;
            if (!std::isfinite (u) || !std::isfinite (v))
              {
                if (color && allowed.domain && allowed.domain->equal (u, v))
                  continue;
                return issue{ std::format (
                    "nonfinite sample at {},{} channel {}: {} and {}", x, y, c,
                    u, v) };
              }
            if (u == v)
              continue;
            float unsure = color ? allowed.rounding / 10 : 0;
            for (const auto &other : allowed.disturbed)
              for (int j = std::max (r.y, y - 1);
                   j <= std::min (r.y + r.height - 1, y + 1); ++j)
                for (int i = std::max (r.x, x - 1);
                     i <= std::min (r.x + r.width - 1, x + 1); ++i)
                  {
                    const float delta
                        = std::abs ((*member (other)) (i, j, c) - a (i, j, c));
                    if (!std::isfinite (delta))
                      return issue{ std::format (
                          "nonfinite perturbation at {},{} channel {}", i, j,
                          c) };
                    unsure = std::max (unsure, delta);
                  }
            const auto limit = allowed.relative * std::max (1.f, std::abs (u))
                               + 10 * unsure;
            if (!std::isfinite (limit))
              return issue{ "nonfinite tolerance" };
            const float delta = std::abs (u - v);
            if (limit == 0 || !std::isfinite (delta))
              return issue{ describe (
                  sample_difference{ delta, x, y, c, u, v }) };
            const auto off = delta / limit;
            if (off > 1 && (!color || std::abs (u) <= decoder_limit))
              only_extreme = false;
            if (off > most)
              {
                most = off;
                worst = { delta, x, y, c, u, v };
              }
          }
    note (law, float (most));
    if (most <= 1)
      return {};
    // every error must be in an out-of-range reference color. an unrelated
    // highlight cannot excuse another sample or any subsequent check
    if (!allowed.provisional)
      {
        if (only_extreme && allowed.domain && !allowed.domain->spoiled
            && allowed.domain->bright ())
          return {};
        if (run.measure)
          return {};
      }
    return issue{ std::format (
                      "{},{} channel {} is {} and not {}, {} times what is "
                      "allowed",
                      worst.x, worst.y, worst.c, worst.actual, worst.expected,
                      most),
                  cause::numeric };
  }

  finding
  same (const std::string &law, const evaluated_image &a,
        const evaluated_image &b, pixel_rect region, const tolerance &allowed)
  {
    if (a.plane.has_value () != b.plane.has_value ()
        || a.detail.has_value () != b.detail.has_value ()
        || a.observations.size () != b.observations.size ())
      return issue{ "another set of results" };
    const auto compatible = [&] (const image_buffer &u, const image_buffer &v)
      {
        return u.format () == v.format () && u.grid () == v.grid ()
               && u.bounds () == region && v.bounds () == region;
      };
    if (!compatible (a.pixels, b.pixels)
        || (a.plane && !compatible (*a.plane, *b.plane))
        || (a.detail && !compatible (*a.detail, *b.detail)))
      return issue{ "another format, grid or size" };
    if (auto bad = same (law, a.pixels, b.pixels, region, allowed,
                         [] (const evaluated_image &e) { return &e.pixels; }))
      return bad;
    if (a.plane)
      if (auto bad
          = same (law + ", mask", *a.plane, *b.plane, region, allowed,
                  [] (const evaluated_image &e) { return &*e.plane; }))
        return bad->with ("mask: ");
    if (a.detail)
      if (auto bad
          = same (law + ", detail", *a.detail, *b.detail, region, allowed,
                  [] (const evaluated_image &e) { return &*e.detail; }))
        return bad->with ("detail: ");
    return {};
  }
};

finding
_observed (const evaluated_image &a, const evaluated_image &b,
           sample_domain &domain)
{
  const auto equal = [&] (float u, float v) { return domain.equal (u, v); };
  for (std::size_t i = 0; i < a.observations.size (); ++i)
    {
      const auto &u = a.observations[i], &v = b.observations[i];
      if (u.request != v.request || u.format != v.format || u.grid != v.grid)
        return issue{ "another measurement" };
      if (const auto *p = std::get_if<picker_values> (&u.values))
        {
          const auto &q = std::get<picker_values> (v.values);
          if (!std::ranges::equal (p->mean, q.mean, equal)
              || !std::ranges::equal (p->minimum, q.minimum, equal)
              || !std::ranges::equal (p->maximum, q.maximum, equal))
            return issue{ "the picker shows another color" };
        }
      else if (!std::ranges::equal (
                   std::get<scope_counts> (u.values).values (),
                   std::get<scope_counts> (v.values).values ()))
        return issue{ "the scope counts other samples" };
    }
  return {};
}

comparison::tolerance
_rounding (sample_domain &domain, int pictures = 2)
{
  const auto &t = domain.image;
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
  comparison::tolerance result{ .relative = sum, .domain = &domain };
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
_check (sample_domain &domain, comparison &seen)
{
  const auto &t = domain.image;
  const auto &original = t.photo.original;
  const auto request = capture_request (t.image, t.photo.available, t.options);
  const auto cold = evaluate_photo (request, original);
  auto allowed = _rounding (domain);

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
        return issue{ std::format ("the device failed with {}",
                                   stats.retry_code) };
      // most differences need no closer look. a tie of a direction shows only
      // in some of the pictures
      float limit = statement{}.device.limit;
      for (const auto &item : t.image->stack)
        if (const auto *said = statement_for (item.params.name))
          limit = std::max (limit, said->device.limit);
      allowed.relative = limit;
      allowed.provisional = true;
      if (auto bad = seen.same ("device", cold, result, region, allowed);
          !bad || bad->why != cause::numeric)
        return bad;
      allowed = _rounding (domain, 16);
      allowed.relative = limit;
      const float peak = largest (cold.pixels);
      if (peak <= decoder_limit)
        allowed.rounding = 1e-6f * peak;
      return seen.same ("device, ties", cold, result, region, allowed);
    }

  const auto tiled = evaluate_tiled (request, original, budget, tiles);
  if (auto bad = seen.same ("tiles", cold, tiled, region, allowed))
    return bad->with (
        std::format ("in tiles of {}x{}, ", tiles.width, tiles.height));
  if (auto bad = _observed (cold, tiled, domain))
    return bad;

  // the second result is that of the first
  render_dispatch renderer ({ .edge = tiles.width });
  render_stats stats;
  const auto first = renderer.render (request, original, {}, &stats);
  if (stats.reused)
    return issue{ "an empty cache had the picture" };
  if (auto bad = seen.same ("tiles", cold, first, region, allowed))
    return bad->with ("from the dispatcher, ");
  const auto warm = renderer.render (request, original, {}, &stats);
  if (auto bad = seen.same ("cache", first, warm, region,
                            { .relative = 0, .domain = &domain }))
    return bad->with ("from the cache, ");
  if (auto bad = _observed (first, warm, domain))
    return bad->with ("from the cache, ");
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
  sample_domain after{ changed, seen.run.device };
  auto bad = seen.same ("tiles", evaluate_photo (next, original),
                        renderer.render (next, original), region,
                        _rounding (after));
  domain.overflowed |= after.overflowed;
  if (bad)
    return bad->with ("from the cache after a change, ");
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
      tile_stats stats;
      const auto stage = evaluate_tiled (
          capture_request (t.image, t.photo.available, options),
          t.photo.original, memory_budget (SIZE_MAX),
          { .stats = &stats, .device = device });
      const auto peak = largest (stage.pixels);
      if (stats.retry_code || !std::isfinite (peak))
        return false;
      if (peak > decoder_limit)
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
      sample_domain domain{ t, seen.run.device };
      auto found = _check (domain, seen);
      if (domain.overflowed)
        ++seen.overflowed;
      return found;
    }
  catch (const std::exception &error)
    {
      return issue{ std::string ("exception: ") + error.what (),
                    cause::exception };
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
          still && still->why == found->why && still->why != cause::exception)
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
      if (!found)
        continue;
      _reduce (t, found, seen);
      std::fprintf (stderr,
                    "%s\n  %s%s\n  repeat: test_LAWS_EVALUATE%s --cases 1 "
                    "--seed %llu\n",
                    found->what.c_str (), describe (*t.image).c_str (),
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
