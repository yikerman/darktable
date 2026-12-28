/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ir/blend_mode.h"
#include "kernels/blend_scene.h"
#include "kernels/blend_threshold.h"
#include "kernels/exposure.h"
#include "kernels/histogram_rgb.h"

#include <cstdio>
#include <cstdlib>
#include <string_view>

using namespace dt;

namespace
{
constexpr pixel_rect bounds{ 7, 13, 35, 17 };
constexpr sample_format rgba{ color_model::rgb, channel_role::alpha };
constexpr auto bytes = bounds.width * bounds.height * 4 * sizeof (float);
int fences = 0;
int releases = 0;
int expected_releases = 0;
const halide_device_interface_t *used = nullptr;
bool fail_next = false;
std::size_t held_at_completion = 0;
const memory_budget pool (1024 * 1024);
}

extern "C" void
__real_halide_device_release (void *, const halide_device_interface_t *);
extern "C" void
__wrap_halide_device_release (void *context,
                              const halide_device_interface_t *interface)
{
  if (used && used != interface)
    std::abort ();
  ++releases;
  __real_halide_device_release (context, interface);
}

// inject a deferred device loss only after the actual hardware fence
extern "C" int
__real_halide_device_sync_global (void *, const halide_device_interface_t *);
extern "C" int
__wrap_halide_device_sync_global (void *context,
                                  const halide_device_interface_t *interface)
{
  used = interface;
  ++fences;
  held_at_completion = pool.used ();
  const int code = __real_halide_device_sync_global (context, interface);
  if (std::exchange (fail_next, false))
    return halide_error_code_generic_error;
  return code;
}

static bool
_matches (const image_buffer &source, const image_buffer &edited)
{
  if (edited.bounds () != bounds || edited.format () != rgba
      || edited.grid () != source.grid ())
    return false;
  for (int y = 13; y < 30; ++y)
    for (int x = 7; x < 42; ++x)
      for (int c = 0; c < 4; ++c)
        {
          const float original = c == 3 ? .75f : (x - y + c) * .125f;
          const float expected = c == 3 || x - y < 2 ? original : original * 2;
          if (source (x, y, c) != original || edited (x, y, c) != expected)
            return false;
        }
  return true;
}

int
main (int argc, char **argv)
{
  const auto target = argc == 1 ? backend::cpu
                      : std::string_view (argv[1]) == "vulkan"
                          ? backend::vulkan
                          : backend::opencl;
  const bool gpu = target != backend::cpu;
  expected_releases = int (gpu);
  if (std::atexit (
          []
            {
              if (releases != expected_releases)
                std::abort ();
            }))
    return 23;
  backend_built (backend::opencl);
  backend_built (backend::vulkan);
  if (!backend_built (target))
    return 17;
  constexpr sample_grid grid{ .5, .25, .75 };
  auto input = image_buffer::allocate (bounds, rgba, grid);
  for (int y = 13; y < 30; ++y)
    for (int x = 7; x < 42; ++x)
      for (int c = 0; c < 4; ++c)
        input (x, y, c) = c == 3 ? .75f : (x - y + c) * .125f;

  // a pass-through evaluation can precede lazy driver loading
  run_device (target, pool, {}, [&] (device_chain &) { return input; });

  // even a host-current input whose dirty flag is clear must upload once
  input.raw ()->set_host_dirty (false);
  int attempts = 0;
  const auto render = [&] (device_chain &chain)
    {
      ++attempts;
      auto a = chain.allocate (bounds, rgba, grid);
      auto mask = chain.allocate (
          bounds, { color_model::none, channel_role::coverage }, grid);
      auto b = chain.allocate (bounds, rgba, grid);
      chain.submit (kernels::exposure, input, 0.f, 2.f, a);
      chain.submit (kernels::blend_threshold, a, 0, .5f, mask);
      chain.submit (kernels::blend_scene, input, a, mask,
                    DEVELOP_BLEND_NORMAL2, 1.f, 1, b);
      return b;
    };
  {
    auto result = run_device (target, pool, {}, render);
    const auto &s = result.stats;
    if (argc == 3)
      return s.target == backend::cpu && attempts == 2 && s.retry_code
                     && _matches (input, result.pixels)
                 ? 0
                 : 18;
    if (s.target != target || s.retry_code || s.submitted != 3
        || attempts != 1)
      return 1;
    if (s.uploaded != (gpu ? bytes : 0) || s.downloaded != s.uploaded
        || fences != int (gpu))
      return 2;
    if (!_matches (input, result.pixels) || input.raw ()->flags
        || input.raw ()->device)
      return 3;
    if (result.pixels.raw ()->device || result.pixels.raw ()->device_dirty ()
        || pool.used () != bytes)
      return 4;
    std::printf ("submitted %zu, uploaded %zu, downloaded %zu\n", s.submitted,
                 s.uploaded, s.downloaded);
  }
  if (pool.used ())
    return 5;

  {
    auto result = run_device (
        target, pool, {},
        [&] (device_chain &chain)
          {
            auto edited = render (chain);
            auto histogram = chain.array<std::uint32_t> ({ 4, 256 });
            chain.submit (kernels::histogram_rgb, edited, histogram);
            return histogram;
          });
    if (result.stats.target != target
        || result.stats.downloaded != (gpu ? 4096 : 0))
      return 6;
    for (int c = 0; c < 3; ++c)
      {
        unsigned sum = 0;
        for (int bin = 0; bin < 256; ++bin)
          sum += (*result.pixels) (c, bin);
        if (sum != bounds.width * bounds.height)
          return 7;
      }
  }
  if (pool.used ())
    return 8;

  fences = 0;
  {
    auto result = run_device (
        target, pool, {},
        [&] (device_chain &chain)
          {
            chain.read_host (input);
            auto first = chain.allocate (bounds, rgba, grid);
            try
              {
                chain.read_host (first);
                throw std::logic_error ("unwritten input accepted");
              }
            catch (const std::invalid_argument &)
              {
              }
            auto missing = std::make_shared<Halide::Runtime::Buffer<float>> ();
            try
              {
                chain.read_host (missing);
                throw std::logic_error ("missing input accepted");
              }
            catch (const std::invalid_argument &)
              {
              }
            chain.submit (kernels::exposure, input, 0.f, 2.f, first);
            chain.read_host (first);
            chain.read_host (first);
            if (std::as_const (first) (20, 13, 0) != 1.75f)
              throw std::runtime_error ("stale host image");
            auto histogram = chain.array<std::uint32_t> ({ 4, 256 });
            chain.submit (kernels::histogram_rgb, first, histogram);
            chain.read_host (histogram);
            chain.read_host (histogram);
            return histogram;
          });
    if (result.stats.target != target
        || result.stats.downloaded != (gpu ? bytes + 4096 : 0)
        || result.stats.uploaded != (gpu ? bytes : 0)
        || fences != 2 * int (gpu))
      return 20;
  }
  if (pool.used ())
    return 21;

  // two buffers carry any number of iterations. one that nobody refers to any
  // more makes room for the next
  fences = 0;
  {
    const memory_budget tight (gpu ? 6 * bytes : 3 * bytes);
    auto result = run_device (
        target, tight, {},
        [&] (device_chain &chain)
          {
            try
              {
                chain.reuse (input);
                throw std::logic_error ("external input overwritten");
              }
            catch (const std::invalid_argument &)
              {
              }
            auto a = chain.allocate (bounds, rgba, grid),
                 b = chain.allocate (bounds, rgba, grid);
            chain.submit (kernels::exposure, input, 0.f, 2.f, a);
            for (int i = 0; i < 4; ++i)
              {
                chain.reuse (b);
                chain.submit (kernels::exposure, a, 0.f, i % 2 ? 2.f : .5f, b);
                std::swap (a, b);
              }
            // the second one finds the budget full
            for (int i = 0; i < 2; ++i)
              {
                b = a;
                a = chain.allocate (bounds, rgba, grid);
                chain.submit (kernels::exposure, b, 0.f, 1.f, a);
              }
            return a;
          });
    // one fence to make room and one for the result
    if (result.stats.target != target || result.stats.submitted != 7
        || fences != 2 * int (gpu) || result.pixels (20, 13, 0) != 1.75f
        || result.pixels (20, 13, 3) != .75f)
      return 22;
  }

  // rejection and cancellation must never become retries
  std::stop_source cancel;
  attempts = fences = 0;
  try
    {
      run_device (target, pool, cancel.get_token (),
                  [&] (device_chain &chain)
                    {
                      auto out = render (chain);
                      cancel.request_stop ();
                      check_canceled (cancel.get_token ());
                      return out;
                    });
      return 9;
    }
  catch (const job_canceled &)
    {
    }
  if (attempts != 1 || fences != int (gpu) || pool.used ()
      || (gpu && held_at_completion < bytes * 3))
    return 10;
  try
    {
      run_device (target, pool, {},
                  [&] (device_chain &chain)
                    {
                      chain.submit (kernels::exposure, input, 0.f, 2.f, input);
                      return input;
                    });
      return 11;
    }
  catch (const std::invalid_argument &)
    {
    }
  if (input.raw ()->flags || input.raw ()->device || pool.used ())
    return 12;
  if (!gpu)
    return 0;

  attempts = fences = 0;
  fail_next = true;
  {
    auto retried = run_device (target, pool, {}, render);
    if (retried.stats.target != backend::cpu
        || retried.stats.retry_code != halide_error_code_device_sync_failed
        || attempts != 2 || fences != 1 || retried.stats.submitted != 6
        || retried.stats.downloaded != 0)
      return 13;
    if (!_matches (input, retried.pixels) || input.raw ()->flags
        || input.raw ()->device)
      return 14;
  }
  if (pool.used ())
    return 15;

  // the CPU can complete with no room for a second copy on the device
  {
    attempts = 0;
    memory_budget limited (2 * bytes + bytes / 4);
    auto result = run_device (target, limited, {}, render);
    if (result.stats.target != backend::cpu
        || result.stats.retry_code != halide_error_code_out_of_memory
        || attempts != 2 || limited.used () != bytes
        || !_matches (input, result.pixels))
      return 19;
  }
  // never publish stale host data after a successful earlier dispatch
  input (20, 13, 0) = .125f;
  const auto again = run_device (target, pool, {}, render);
  if (releases || again.stats.target != target || again.stats.retry_code
      || again.pixels (20, 13, 0) != .125f || !input.raw ()->host_dirty ())
    return 16;
}
