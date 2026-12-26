/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

// operations that each break one law, and the law that has to notice. it
// defines them in place of the generated list

#include "ir/operation_definition.hpp"
#include "kernels/copy_window.h"
#include "runtime/operation.h"
#include "tests/laws/op_laws.hpp"

#include <cmath>
#include <cstdio>

using namespace dt;

namespace
{
enum class fault
{
  none,
  reach,     // reads a sample more than it says
  alpha,     // averages alpha as well
  relative,  // noise that starts with the window
  undefined, // the logarithm of black
  scale,     // the same radius at any size
  place,     // a crop that is off by one
  clipped,   // ends at white
  dark       // starts at black
};
constexpr const char *names[]{ "none",     "reach",     "alpha",
                               "relative", "undefined", "scale",
                               "place",    "clipped",   "dark" };

// a blur with some noise
template <fault F> struct toy
{
  static constexpr auto name = names[int (F)];
  float radius = 6, noise = .01f;

  int
  reach (double scale) const
  {
    return F == fault::scale ? int (radius)
                             : int (std::lround (radius * scale));
  }
};

template <fault F>
input_area
_needs (const toy<F> &p, const operation_frame &frame, output_area window)
{
  return around (window, p.reach (frame.scale), frame);
}

// smooth over the picture, so that it is the same at any size, and keyed by
// the place in it
float
_noise (double x, double y)
{
  return float (std::sin (x * .031 + 1) * std::sin (y * .027 + 2));
}

// a chain only takes what a kernel has written
image_buffer
_hand_over (device_chain &chain, const image_buffer &samples)
{
  return invoke_image (chain, samples.bounds (), samples.format (),
                       samples.grid (), kernels::copy_window, samples, 0, 0);
}

template <fault F>
image_buffer
_run (device_chain &chain, const image_buffer &input, const toy<F> &p,
      const operation_context &context)
{
  chain.read_host (input);
  const auto r = input.bounds ();
  const auto scale = context.frame.scale;
  const int reach = p.reach (scale) + (F == fault::reach);
  auto out = image_buffer::allocate (r, input.format (), input.grid ());
  for (int y = r.y; y < r.y + r.height; ++y)
    for (int x = r.x; x < r.x + r.width; ++x)
      for (int c = 0; c < 4; ++c)
        {
          double sum = 0;
          for (int i = -reach; i <= reach; ++i)
            sum += input (std::clamp (x + i, r.x, r.x + r.width - 1), y, c);
          double v = sum / (2 * reach + 1);
          const auto origin
              = F == fault::relative ? r : pixel_rect (context.frame.bounds);
          v += p.noise
               * _noise ((x - origin.x + .5) / scale,
                         (y - origin.y + .5) / scale);
          if (F == fault::undefined)
            v = std::log (v);
          if (F == fault::clipped)
            v = std::min (v, 1.);
          if (F == fault::dark)
            v = std::max (v, 0.);
          out (x, y, c)
              = c < 3 || F == fault::alpha ? float (v) : input (x, y, 3);
        }
  return _hand_over (chain, out);
}

template <fault F>
constexpr auto definition = [] -> operation_spec
  {
    using s = toy<F>;
    return operation_definition<s>{
      .label = "toy",
      .model = color_model::rgb,
      .fields = { { "radius", &s::radius, "radius", 0, 20 },
                  { "noise", &s::noise, "noise", 0, .1 } },
      .needs = _needs<F>,
      .order = 1
    };
  };

using half = toy<fault::place>;

frame_change
_halves (const half &, const operation_frame &frame)
{
  const auto in = frame.bounds;
  const int left = in.width / 2;
  return {
    .bounds = { 0, 0, in.width - left, in.height },
    .forward = [=] (point_in<space::input> p)
      { return point_in<space::output>{ p.x - in.x - left, p.y - in.y }; },
    .reverse = [=] (point_in<space::output> p)
      { return point_in<space::input>{ p.x + in.x + left, p.y + in.y }; }
  };
}

image_buffer
_half (device_chain &chain, const image_buffer &input, const half &p,
       const operation_context &context)
{
  chain.read_host (input);
  const auto change = _halves (p, context.frame);
  const auto r = context.window, in = tag<space::output> (input.bounds ());
  auto out = image_buffer::allocate (r, input.format (), input.grid ());
  for (int y = r.y; y < r.y + r.height; ++y)
    for (int x = r.x; x < r.x + r.width; ++x)
      {
        const auto q = change.reverse ({ double (x), double (y) });
        const int from = std::max (int (q.x) - 1, in.x);
        for (int c = 0; c < input.channels (); ++c)
          out (x, y, c) = input (from, int (q.y), c);
      }
  return _hand_over (chain, out);
}

operation_spec
_place ()
{
  return operation_definition<half>{
    .label = "half",
    .model = color_model::rgb,
    .needs
    = [] (const half &p, const operation_frame &frame, output_area window)
      { return source_area (_halves (p, frame), frame.bounds, window, 1); },
    .geometry = _halves,
    .order = 1
  };
}

const operation_spec specs[]{ definition<fault::none> (),
                              definition<fault::reach> (),
                              definition<fault::alpha> (),
                              definition<fault::relative> (),
                              definition<fault::undefined> (),
                              definition<fault::scale> (),
                              _place (),
                              definition<fault::clipped> (),
                              definition<fault::dark> () };
}

namespace dt
{
std::span<const operation_spec *const>
operations ()
{
  static const auto list = []
    {
      std::array<const operation_spec *, std::size (specs)> all{};
      for (std::size_t i = 0; i < all.size (); ++i)
        all[i] = &specs[i];
      return all;
    }();
  return list;
}

operation_kernel &
kernel_for (std::string_view name)
{
  using enum fault;
  return name == names[1]   ? erased_kernel<_run<reach>>::run
         : name == names[2] ? erased_kernel<_run<alpha>>::run
         : name == names[3] ? erased_kernel<_run<relative>>::run
         : name == names[4] ? erased_kernel<_run<undefined>>::run
         : name == names[5] ? erased_kernel<_run<scale>>::run
         : name == names[6] ? erased_kernel<_half>::run
         : name == names[7] ? erased_kernel<_run<clipped>>::run
         : name == names[8] ? erased_kernel<_run<dark>>::run
                            : erased_kernel<_run<none>>::run;
}

operation_resolver *
resolver_for (std::string_view)
{
  return nullptr;
}
}

int
main ()
{
  int failures = 0;
  const auto expect
      = [&] (fault f, std::string_view law, const laws::statement &said = {})
    {
      const auto found
          = laws::check_operation (specs[int (f)], said, { .cases = 20 });
      if (found ? found->law == law : law.empty ())
        return;
      ++failures;
      std::printf ("'%s' breaks '%s' and not '%.*s'\n  %s\n", names[int (f)],
                   found ? found->law.c_str () : "", int (law.size ()),
                   law.data (), found ? found->what.c_str () : "");
    };
  const laws::statement blurred{ .half_size
                                 = { .02f, "the radius is a whole number" } };
  expect (fault::none, "", blurred);
  expect (fault::reach, "window", blurred);
  expect (fault::alpha, "alpha", blurred);
  expect (fault::relative, "window", blurred);
  expect (fault::undefined, "frame", blurred);
  expect (fault::scale, "half size", blurred);
  expect (fault::place, "geometry", { .half_size = { 1, "it is off" } });
  expect (fault::clipped, "light above white", blurred);
  expect (fault::dark, "light below black", blurred);

  // a reason that nothing needs is as wrong as a missing one
  auto excused = blurred;
  excused.alpha = "no reason";
  expect (fault::none, "alpha", excused);
  expect (fault::alpha, "", excused);
  excused = blurred;
  excused.bright = "no reason";
  expect (fault::none, "light above white", excused);
  excused = blurred;
  excused.everything = "no reason";
  expect (fault::none, "partial windows", excused);
  return failures;
}
