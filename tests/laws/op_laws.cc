/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "tests/laws/op_laws.hpp"
#include "runtime/analysis.h"
#include "runtime/operation.h"
#include "tests/laws/generate.hpp"
#include "tests/laws/pictures.hpp"

#include <cmath>
#include <cstdio>
#include <format>
#include <functional>
#include <map>
#include <numbers>

namespace dt::laws
{
namespace
{
constexpr sample_format plane{ color_model::none, channel_role::coverage };

// one operation in the middle of an evaluation
struct trial
{
  const operation_spec &spec;
  std::uint64_t seed;
  operation_values values;
  input_facts facts;
  input_area frame{};
  double scale = 1;
  dt_colorspaces_color_profile_type_t working = DT_COLORSPACE_LIN_REC709;
  sensor_levels saturation{ 1, 1, 1, 1 };
  bound_target delivery;
  raw_histogram histogram{};
  std::optional<image_buffer> input{}, layer{};
  std::optional<typed_settings> view{};

  // for what a law chooses itself, whatever the settings are
  dice
  own (std::uint64_t purpose) const
  {
    return dice (seed * 1000003 + purpose);
  }

  operation_frame
  place () const
  {
    operation_frame result{ frame, scale, &facts };
    if (layer)
      result.layer_bounds = layer->bounds ();
    return result;
  }

  bool
  fits () const
  {
    if (!spec.frame_error)
      return true;
    const auto op = present (bind_operation (values));
    const auto *reason = spec.frame_error (op.settings, place ());
    if (!reason)
      return true;
    try
      {
        op.geometry (place ());
      }
    catch (const std::invalid_argument &error)
      {
        if (std::string_view (error.what ()) == reason)
          return false;
        throw;
      }
    throw std::logic_error ("a rejected operation still produced geometry");
  }

  operation_context
  context (output_area window) const
  {
    return { .frame = place (),
             .window = window,
             .working = working,
             .saturation = saturation,
             .delivery = &delivery,
             .histogram = &histogram,
             .layer = layer ? &*layer : nullptr,
             .view = view ? &*view : nullptr };
  }

  // the settings as the kernel gets them, with what is measured in the
  // complete input
  bound_operation
  bind (const image_buffer &complete, backend device = backend::cpu) const
  {
    auto op = present (bind_operation (values));
    const auto resolve = resolver_for (spec.name);
    if (!resolve)
      return op;
    const auto whole = context (op.geometry (place ()).bounds);
    if (spec.analysis)
      {
        if (!spec.analysis (op.settings, whole.frame))
          return op;
        device_stats stats{ device };
        device_chain chain (stats, memory_budget (SIZE_MAX), {});
        op.settings
            = resolve (rgb_domain{ chain, complete }, op.settings, whole);
      }
    else if (spec.reads != picture::rgb)
      op.settings = resolve (complete, op.settings, whole);
    else if (!spec.histogram || op.histogram ())
      op.settings = resolve ({}, op.settings, whole);
    return op;
  }
};

// where the sensor clips after the operations that a new edit has before this
// one
sensor_levels
_levels (const trial &t)
{
  std::map<double, const operation_spec *> before;
  for (const auto *other : operations ())
    if (other->reads != picture::rgb && other->initial && other->saturation
        && other->order < t.spec.order)
      before.emplace (other->order, other);
  auto levels = t.saturation;
  for (const auto &[order, other] : before)
    if (const auto settings = other->initial (t.facts);
        settings && settings->enabled)
      levels = other->saturation (settings->params, t.place (), levels);
  return levels;
}

trial
_trial (const operation_spec &spec, std::uint64_t seed)
{
  dice d (seed);
  const bool sensor = spec.reads != picture::rgb;
  using enum input_kind;
  const auto kind
      = sensor ? d.among ({ bayer, bayer, xtrans, four_color, monochrome })
               : d.among ({ rgb, bayer, monochrome });
  int width = d.from (24, 150), height = d.from (24, 150);
  if (!sensor && d.one_in (6))
    {
      width = d.from (1, 9);
      height = d.from (1, 9);
    }
  // long enough that a part of it is less than all for a wide filter
  if (d.one_in (3))
    {
      width = d.from (300, 700);
      height = d.from (16, 24);
      if (d.one_in (2))
        std::swap (width, height);
    }
  auto facts = any_facts (d, kind, width, height);
  if (spec.reads == picture::mosaic)
    facts.full = facts.active;
  const pixel_rect frame
      = spec.reads == picture::codes ? facts.full
        : sensor ? facts.active
                 : pixel_rect{ d.from (-9, 9), d.from (-9, 9), width, height };
  auto values = any_settings (d, spec, facts);
  auto target
      = dt_color_target_t{ DT_COLORSPACE_SRGB, "", DT_INTENT_PERCEPTUAL, 0,
                           d.among ({ 100.f, 203.f, 1000.f }) };
  trial t{ .spec = spec,
           .seed = seed,
           .values = std::move (values),
           .facts = facts,
           .frame = tag<space::input> (frame),
           .delivery = bind_target (target) };
  if (!sensor && d.one_in (2))
    t.scale = std::exp2 (-d.between (0, 5));
  while (!t.fits ())
    t.values = any_settings (d, spec, facts);
  t.working = d.among ({ DT_COLORSPACE_LIN_REC709, DT_COLORSPACE_LIN_REC2020,
                         DT_COLORSPACE_PROPHOTO_RGB });
  t.saturation = _levels (t);
  t.histogram = { facts.active, facts.black[0], facts.white,
                  std::vector<std::uint32_t> (65536) };
  for (int i = 0; i < 1000; ++i)
    ++t.histogram.counts[d.below (65536)];
  const auto light = spec.reads == picture::codes ? facts.white : 1.f;
  t.input = noise (
      d, frame,
      { spec.model, sensor ? channel_role::sensor : channel_role::alpha },
      { t.scale }, light, brightness::common);
  if (layer_of (t.values))
    t.layer = noise (d, { 0, 0, d.from (1, 150), d.from (1, 150) },
                     { color_model::rgb, channel_role::alpha }, {}, 1,
                     brightness::common);
  return t;
}

image_buffer
_run (const trial &t, const bound_operation &op, const image_buffer &input,
      output_area window, backend device = backend::cpu)
{
  const memory_budget budget (SIZE_MAX);

  const auto mask = [&] (device_chain &chain)
    {
      auto context = t.context (window);
      std::optional<image_buffer> raster;
      context.raster = &raster;
      apply_operation (chain, input, op, context);
      return std::move (raster).value ();
    };
  const auto result
      = t.view && t.spec.view_kind == view_result::mask
            ? run_device (device, budget, {}, mask)
            : run_operation (input, op, t.context (window), device, budget);
  if (result.stats.target != device)
    throw std::runtime_error (
        std::format ("the device failed with {}, and the host took over",
                     result.stats.retry_code));
  return result.pixels;
}

// the output for the whole frame, or for one window from what it needs
image_buffer
_whole (const trial &t, const bound_operation &op, const image_buffer &input,
        backend device = backend::cpu)
{
  return _run (t, op, input, op.geometry (t.place ()).bounds, device);
}

image_buffer
_evaluate (const trial &t, const image_buffer &input,
           backend device = backend::cpu)
{
  return _whole (t, t.bind (input, device), input, device);
}

image_buffer
_part (const trial &t, const bound_operation &op, const image_buffer &input,
       input_area needed, output_area window)
{
  return _run (t, op, input.crop (needed),
               t.spec.geometry ? window : tag<space::output> (needed));
}

output_area
_any_window (dice &d, output_area frame)
{
  // small ones near a corner need the least
  const auto side = [&] (int first, int extent)
    {
      const int n = d.one_in (3) ? d.from (1, extent)
                                 : d.from (1, std::min (extent, 5));
      const int start = d.one_in (2) ? d.among ({ 0, extent - n })
                                     : d.from (0, extent - n);
      return std::pair (first + start, n);
    };
  const auto [x, w] = side (frame.x, frame.width);
  const auto [y, h] = side (frame.y, frame.height);
  return { x, y, w, h };
}

// what the measurements of one run add up to
struct record
{
  const statement &said;
  backend device;
  std::uint64_t seed = 0; // of the case that runs
  // with the case that it came from
  std::map<std::string, std::pair<float, std::uint64_t>> largest{};
  int partial = 0;    // windows that need less than everything
  bool alpha = false; // whether it changed

  void
  note (const std::string &law, float difference)
  {
    const auto most = largest.try_emplace (law, difference, seed).first;
    if (difference > most->second.first)
      most->second = { difference, seed };
  }
};

// empty if the law holds
using finding = std::optional<std::string>;
using law_function = finding (*) (const trial &, record &);

finding
_compare (record &seen, const std::string &law, const image_buffer &expected,
          const image_buffer &actual, pixel_rect region, float limit)
{
  const auto d = difference (expected, actual, region);
  seen.note (law, d.relative);
  if (d.relative <= limit)
    return {};
  return std::format ("{}, but at most {} is allowed", describe (d), limit);
}

// every sample of the picture, of the size and format that was declared
finding
_frame (const trial &t, record &)
{
  const auto op = t.bind (*t.input);
  const auto out = _whole (t, op, *t.input);
  const auto wanted = op.geometry (t.place ()).bounds;
  if (out.bounds () != pixel_rect (wanted))
    return "the output has other bounds than the geometry says";
  if (out.grid ().scale != t.scale)
    return "the output has another grid";
  if (t.view && t.spec.view_kind == view_result::mask)
    {
      if (out.format () != plane)
        return "the diagnostic mask is not a coverage plane";
    }
  else if ((t.spec.gives == picture::rgb)
           != (out.format ().role == channel_role::alpha))
    return "the output is not the picture that the operation gives";
  if (const auto bad = first_not_finite (out))
    return "finite samples became " + *bad;
  return {};
}

// a window is this window of the whole, from the samples that were declared
finding
_window (const trial &t, record &seen)
{
  const auto op = t.bind (*t.input);
  const auto whole = _whole (t, op, *t.input);
  auto d = t.own (1);
  for (int i = 0; i < 3; ++i)
    {
      const auto window
          = _any_window (d, tag<space::output> (whole.bounds ()));
      const auto needed = op.needs (t.place (), window);
      const auto where
          = std::format ("window {}, needs {} of {}: ", describe (window),
                         describe (needed), describe (t.frame));
      if (!contains (t.frame, needed)
          || (t.spec.preserves_frame () && !contains (needed, next (window))))
        return where + "impossible needs";
      seen.partial += needed != t.frame;
      const auto part = _part (t, op, *t.input, needed, window);
      if (auto bad = _compare (seen, "window", whole, part, window,
                               seen.said.window.limit))
        return where + *bad;
    }
  return {};
}

// samples that were not declared do not matter, however bright they are
finding
_needs (const trial &t, record &seen)
{
  const auto op = t.bind (*t.input);
  const auto whole = _whole (t, op, *t.input);
  auto d = t.own (2);
  const auto window = _any_window (d, tag<space::output> (whole.bounds ()));
  const auto needed = op.needs (t.place (), window);
  if (needed == t.frame)
    return {};
  for (const auto light : { brightness::common, brightness::sun })
    {
      const auto out
          = _whole (t, op, replaced_outside (*t.input, needed, d, light));
      if (auto bad = _compare (
              seen, light == brightness::sun ? "bright beside" : "needs",
              whole, out, window, 0))
        return std::format ("window {}, needs {} of {}: ", describe (window),
                            describe (needed), describe (t.frame))
               + *bad;
    }
  return {};
}

// a decoder gives nothing beyond this
finding
_finite (const trial &t, record &)
{
  auto d = t.own (3);
  const auto input = noise (d, t.frame, t.input->format (), t.input->grid (),
                            t.spec.reads == picture::codes ? t.facts.white : 1,
                            brightness::any);
  if (const auto bad = first_not_finite (_evaluate (t, input)))
    return "finite samples became " + *bad;
  return {};
}

// several extreme settings after another can still exceed a float. what is no
// number spoils samples, but never the render
finding
_spoiled (const trial &t, record &)
{
  auto d = t.own (7);
  _evaluate (t, spoiled (*t.input, d));
  return {};
}

finding
_alpha (const trial &t, record &)
{
  if (t.spec.reads != picture::rgb || t.spec.geometry)
    return {};
  const auto out = _evaluate (t, *t.input);
  const auto r = out.bounds ();
  for (int y = r.y; y < r.y + r.height; ++y)
    for (int x = r.x; x < r.x + r.width; ++x)
      if (out (x, y, 3) != (*t.input) (x, y, 3))
        return std::format ("alpha at {},{} was {} and became {}", x, y,
                            (*t.input) (x, y, 3), out (x, y, 3));
  return {};
}

// a plane that holds the places of its samples shows where the kernel looks,
// and the transform says the same
finding
_geometry (const trial &t, record &seen)
{
  if (!t.spec.geometry)
    return {};
  const auto op = t.bind (*t.input);
  const auto change = op.geometry (t.place ());
  const auto to = change.bounds;
  auto d = t.own (4);
  for (int i = 0; i < 64; ++i)
    {
      const point_in<space::output> q{ to.x - .5 + d.between (0, 1) * to.width,
                                       to.y - .5
                                           + d.between (0, 1) * to.height };
      const auto back = change.forward (change.reverse (q));
      const auto off = std::hypot (back.x - q.x, back.y - q.y);
      seen.note ("round trip", float (off));
      if (seen.said.folds && off >= 1e-3)
        {
          const auto source = change.reverse (q),
                     other = change.reverse (back);
          if (std::hypot (source.x - other.x, source.y - other.y) < 1e-3)
            continue;
        }
      if (!(off < 1e-3))
        return std::format ("{},{} comes back as {},{}", q.x, q.y, back.x,
                            back.y);
    }
  if (t.spec.reads != picture::rgb)
    return {};
  constexpr double margin = 4; // of an interpolation
  const auto &f = t.frame;
  for (const bool vertical : { false, true })
    {
      auto places = image_buffer::allocate (f, plane, { t.scale });
      const double first = vertical ? f.y : f.x,
                   extent = vertical ? f.height : f.width;
      for (int y = f.y; y < f.y + f.height; ++y)
        for (int x = f.x; x < f.x + f.width; ++x)
          places (x, y) = float (((vertical ? y : x) - first + .5) / extent);
      const auto out = _whole (t, op, places);
      for (int y = to.y; y < to.y + to.height; ++y)
        for (int x = to.x; x < to.x + to.width; ++x)
          {
            const auto p = change.reverse ({ double (x), double (y) });
            const auto inside
                = std::min ({ p.x - f.x, p.y - f.y, f.x + f.width - 1 - p.x,
                              f.y + f.height - 1 - p.y });
            if (inside < -margin && out (x, y) != 0)
              return std::format ("a mask is {} beside the photograph, at "
                                  "{},{}",
                                  out (x, y), x, y);
            if (inside < margin)
              continue;
            const auto found = out (x, y) * extent - .5 + first,
                       wanted = vertical ? p.y : p.x;
            seen.note ("place", float (std::abs (found - wanted)));
            if (!(std::abs (found - wanted) < .01))
              return std::format ("{},{} shows {} and not {}", x, y, found,
                                  wanted);
          }
    }
  return {};
}

// the same trial with the last digits of its samples and settings changed
trial
_disturbed (const trial &t, dice &d, bool one_ulp)
{
  auto result = t;
  if (!one_ulp)
    {
      result.values = other_digits (d, t.values);
      if (!result.fits ())
        result.values = t.values;
    }
  const auto r = t.input->bounds ();
  auto input
      = image_buffer::allocate (r, t.input->format (), t.input->grid ());
  for (int y = r.y; y < r.y + r.height; ++y)
    for (int x = r.x; x < r.x + r.width; ++x)
      for (int c = 0; c < input.channels (); ++c)
        {
          // like every limit relative to one, or to a larger value
          const float v = (*t.input) (x, y, c),
                      unit = std::max (1.f, std::abs (v));
          const float near = v + unit * d.among ({ -1e-6f, 1e-6f });
          input (x, y, c) = one_ulp ? std::nextafter (v, near) : near;
        }
  result.input = std::move (input);
  return result;
}

// a kernel that chooses a direction or a step of a table can choose another
// one for a rounded sample. how far a device may be off for that reason shows
// in what the host does with other last digits. a tie goes either way, so
// eight pictures miss it once in 256 times. a filter also rounds relative to
// the brightest sample that it adds and takes away
image_buffer
_without_ties (const trial &t, const image_buffer &host,
               const image_buffer &out, const statement &said)
{
  const auto r = host.bounds ();
  const float peak = largest (host);
  const bool one_ulp = said.channel_drift && peak >= said.channel_drift->limit;
  std::vector<float> drift (host.channels ());
  std::vector<image_buffer> others;
  auto d = t.own (6);
  for (int i = 0; i < 8; ++i)
    {
      const auto other = _disturbed (t, d, one_ulp);
      others.push_back (_evaluate (other, *other.input));
      if (one_ulp)
        for (int y = r.y; y < r.y + r.height; ++y)
          for (int x = r.x; x < r.x + r.width; ++x)
            for (int c = 0; c < host.channels (); ++c)
              {
                const float change
                    = std::abs (others.back () (x, y, c) - host (x, y, c));
                if (std::isfinite (change)
                    && change >= said.channel_drift->limit)
                  drift[c] = std::max (drift[c], change);
              }
    }
  const float rounding = 1e-5f * peak;
  auto result = image_buffer::allocate (r, host.format (), host.grid ());
  for (int y = r.y; y < r.y + r.height; ++y)
    for (int x = r.x; x < r.x + r.width; ++x)
      for (int c = 0; c < host.channels (); ++c)
        {
          float unsure = drift[c];
          for (const auto &other : others)
            for (int j = std::max (r.y, y - 1);
                 j <= std::min (r.y + r.height - 1, y + 1); ++j)
              for (int i = std::max (r.x, x - 1);
                   i <= std::min (r.x + r.width - 1, x + 1); ++i)
                unsure = std::max (
                    unsure, std::abs (other (i, j, c) - host (i, j, c)));
          const float a = host (x, y, c), b = out (x, y, c);
          result (x, y, c)
              = std::isfinite (b) && !(one_ulp && c == 3)
                        && std::abs (b - a) <= rounding + 2 * unsure
                    ? a
                    : b;
        }
  return result;
}

finding
_device (const trial &t, record &seen)
{
  if (seen.device == backend::cpu)
    return {};
  const auto host = _evaluate (t, *t.input);
  auto out = _evaluate (t, *t.input, seen.device);
  const auto limit = seen.said.device.limit;
  if (!(difference (host, out, host.bounds ()).relative <= limit))
    out = _without_ties (t, host, out, seen.said);
  return _compare (seen, "device", host, out, host.bounds (), limit);
}

finding
_view (const trial &given, record &seen)
{
  if (!given.spec.view)
    return {};
  auto t = given;
  auto d = t.own (5);
  t.view = t.spec.view->parse (any_fields (d, *t.spec.view));
  if (seen.said.offers_view
      && !seen.said.offers_view (present (bind_operation (t.values)).settings,
                                 *t.view, t.facts.kind ()))
    {
      try
        {
          _evaluate (t, *t.input);
        }
      catch (const std::invalid_argument &)
        {
          return {};
        }
      return "the operation accepted an unavailable diagnostic view";
    }
  if (auto bad = _frame (t, seen))
    return bad;
  return _device (t, seen);
}

// the operation does not depend on the size at which a view computes. the
// picture is smooth, so that half of its samples say the same
finding
_half_size (const trial &given, record &seen)
{
  // a mosaic has no smaller version
  if (given.spec.reads != picture::rgb)
    return {};
  auto t = given;
  auto d = t.own (6);
  const pixel_rect frame{ 0, 0, 2 * d.from (64, 100), 2 * d.from (64, 100) };
  t.frame = tag<space::input> (frame);
  t.scale = 1;
  const auto seeds = std::pair{ d.next (), d.next () };
  const sample_format format{ t.spec.model, channel_role::alpha };
  // only the root is resized. both readers see the same native layer
  if (t.layer)
    t.layer = smooth (dice (seeds.second), t.frame,
                      { color_model::rgb, channel_role::alpha }, {});
  auto small = t;
  small.scale = .5;
  small.frame = { 0, 0, frame.width / 2, frame.height / 2 };
  while (!t.fits () || !small.fits ())
    t.values = small.values = any_settings (d, t.spec, t.facts);
  for (auto *now : { &t, &small })
    {
      const sample_grid grid{ now->scale };
      now->input = smooth (dice (seeds.first), now->frame, format, grid);
    }
  const auto expected = halved (_evaluate (t, *t.input));
  const auto actual = _evaluate (small, *small.input);
  // rounded edges can differ by a sample
  const auto common = intersection (expected.bounds (), actual.bounds ());
  if (!common
      || std::abs (expected.bounds ().width - actual.bounds ().width) > 1
      || std::abs (expected.bounds ().height - actual.bounds ().height) > 1)
    return "the frame has another size";
  // a clipped value and the edge of a shape have a kink or a step between two
  // samples, but these are few
  const auto off = most_differ_by (expected, actual, *common);
  seen.note ("half size", off);
  if (off <= seen.said.half_size.limit)
    return {};
  return std::format ("more than 5% of the samples are off by {}, but at most "
                      "{} is allowed",
                      off, seen.said.half_size.limit);
}

constexpr std::pair<const char *, law_function> laws[]{
  { "frame", _frame },       { "window", _window },       { "needs", _needs },
  { "finite", _finite },     { "spoiled", _spoiled },     { "alpha", _alpha },
  { "geometry", _geometry }, { "half size", _half_size }, { "view", _view },
  { "device", _device }
};

// light that differs before the operation still differs behind it
bool
_survives (const operation_spec &spec, std::initializer_list<float> levels)
{
  std::optional<image_buffer> last;
  for (const float level : levels)
    {
      auto t = _trial (spec, 1);
      t.values = defaults (spec.name);
      t.scale = 1;
      t.frame = { 0, 0, 40, 40 };
      t.input = uniform (t.frame, { spec.model, channel_role::alpha }, level);
      if (t.layer)
        t.layer = uniform (t.frame, { color_model::rgb, channel_role::alpha },
                           .5f);
      const auto out = _evaluate (t, *t.input);
      const auto r = out.bounds ();
      if (last
          && difference (*last, out,
                         { r.x + r.width / 2, r.y + r.height / 2, 1, 1 })
                     .relative
                 < 1e-4f)
        return false;
      last = out;
    }
  return true;
}

finding
_run_law (law_function law, const trial &t, record &seen)
{
  try
    {
      return law (t, seen);
    }
  catch (const device_chain::failure &error)
    {
      return std::format ("device analysis failed with {}", error.code);
    }
  catch (const std::exception &error)
    {
      return std::string ("exception: ") + error.what ();
    }
}

// the defaults replace each setting that the failure does not need
violation
_reduced (const char *name, law_function law, trial t, finding found,
          const record &seen)
{
  const auto initial = defaults (t.spec.name);
  for (const auto &[key, value] : initial.fields)
    {
      auto simpler = t;
      simpler.values.fields.at (key) = value;
      if (simpler.values == t.values || !bind_operation (simpler.values)
          || !simpler.fits ())
        continue;
      auto unused = seen;
      if (auto still = _run_law (law, simpler, unused))
        {
          t.values = std::move (simpler.values);
          found = std::move (still);
        }
    }
  return { name, t.seed,
           std::format ("{}\n  {} at scale {}\n  {}", describe (t.values),
                        describe (t.frame), t.scale, *found) };
}
}

std::optional<violation>
check_operation (const operation_spec &spec, const statement &said,
                 const effort &run)
{
  record seen{ said, run.device };
  for (int i = 0; i < run.cases; ++i)
    {
      const auto t = _trial (spec, seen.seed = run.seed + i);
      if (run.measure && run.cases == 1)
        std::printf ("%s\n", describe (t.values).c_str ());
      for (const auto &[name, law] : laws)
        {
          // the host has its own run
          if (run.device != backend::cpu && law != _device && law != _view)
            continue;
          auto found = _run_law (law, t, seen);
          if (law == _alpha && said.alpha)
            {
              seen.alpha |= found.has_value ();
              continue;
            }
          if (found && !run.measure)
            return _reduced (name, law, t, std::move (found), seen);
        }
    }
  if (run.measure)
    for (const auto &[law, most] : seen.largest)
      std::printf ("%-18s %-16s %-12g seed %llu\n", spec.name, law.c_str (),
                   most.first, (unsigned long long)most.second);
  if (run.measure || run.device != backend::cpu || run.cases < 20)
    return {};

  const auto agree = [&] (const char *law, bool holds,
                          const char *reason) -> std::optional<violation>
    {
      if (holds != !reason)
        return violation{ law, run.seed,
                          reason ? std::string ("holds, although it says: ")
                                       + reason
                                 : "does not hold, and no reason is given" };
      return {};
    };
  if (auto bad = agree ("partial windows", seen.partial > 0, said.everything))
    return bad;
  if (spec.reads != picture::rgb)
    return {};
  if (auto bad = agree ("alpha", !seen.alpha, said.alpha))
    return bad;
  const float white = spec.model == color_model::lab ? 100 : 1;
  if (auto bad
      = agree ("light above white",
               _survives (spec, { 1.5f * white, 3 * white, 6 * white }),
               said.bright))
    return bad;
  return agree (
      "light below black",
      _survives (spec, { -.05f * white, -.1f * white, -.2f * white }),
      said.negative);
}
}
