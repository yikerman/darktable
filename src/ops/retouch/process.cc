/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "kernels/bilateral_grid.h"
#include "kernels/copy_window.h"
#include "kernels/retouch_combine.h"
#include "kernels/retouch_count.h"
#include "kernels/retouch_gaussian.h"
#include "kernels/retouch_heal.h"
#include "kernels/retouch_heal_next.h"
#include "kernels/retouch_layer.h"
#include "kernels/retouch_levels.h"
#include "kernels/retouch_measure.h"
#include "kernels/retouch_mix.h"
#include "kernels/retouch_rotate.h"
#include "kernels/retouch_stamp.h"
#include "kernels/retouch_tint.h"
#include "kernels/retouch_wavelet.h"
#include "ops/retouch/settings.h"
#include "runtime/bilateral.h"
#include "runtime/gaussian.h"
#include "runtime/masks/draw.h"
#include "runtime/operation.h"
#include "runtime/point.h"

#include <algorithm>
#include <cmath>

namespace dt::ops
{
namespace
{
struct painter
{
  device_chain &chain;
  const image_buffer &input;
  const operation_context &context;
  const retouch_settings settings{ context.params };
  const std::optional<retouch_view> view{
    context.view ? std::optional<retouch_view> (*context.view) : std::nullopt
  };

  image_buffer
  image (pixel_rect area)
  {
    return chain.allocate (area, input.format (), input.grid ());
  }

  image_buffer
  copy_source (const image_buffer &layer, const placed_repair &p)
  {
    auto patch = image (p.area);
    if (p.angle == 0)
      chain.submit (kernels::copy_window, layer, p.dx, p.dy, patch);
    else
      chain.submit (kernels::retouch_rotate, layer, -p.dx, -p.dy,
                    float (p.x + p.dx - layer.bounds ().x),
                    float (p.y + p.dy - layer.bounds ().y),
                    float (std::cos (p.angle)), float (std::sin (p.angle)),
                    patch);
    return patch;
  }

  image_buffer
  heal (const image_buffer &layer, const image_buffer &source,
        const image_buffer &mask)
  {
    const auto count = chain.array<std::int32_t> ({});
    chain.submit (kernels::retouch_count, mask, count);
    chain.read_host (count);
    constexpr int iterations = 2000;
    const float weight
        = (2.f - 1.f / (.1575f * std::sqrt (float ((*count) ())) + .8f))
          * .25f;
    constexpr float epsilon = .1f / 255.f;
    const float threshold = epsilon * epsilon * weight * weight;
    // reading the error stalls a device. groups of sqrt(n) bound both the
    // number of reads and of the steps after convergence by sqrt(n)
    const int interval = chain.target () == backend::cpu
                             ? 1
                             : int (std::ceil (std::sqrt (iterations)));

    const std::array diff{ image (mask.bounds ()), image (mask.bounds ()) };
    const std::array error{ chain.array<float> ({}), chain.array<float> ({}) };
    chain.submit (kernels::retouch_combine, layer, source, -1.f, diff[0]);
    int now = 0;
    for (int i = 0; i < iterations; ++i)
      {
        const int next = 1 - now;
        chain.reuse (diff[next]);
        chain.reuse (error[next]);
        if (i % interval == 0)
          chain.submit<2> (kernels::retouch_heal, diff[now], mask, weight,
                           diff[next], error[next]);
        else
          chain.submit<2> (kernels::retouch_heal_next, diff[now], mask, weight,
                           error[now], threshold, diff[next], error[next]);
        now = next;
        if ((i + 1) % interval)
          continue;
        chain.read_host (error[now]);
        if ((*error[now]) () < threshold)
          break;
      }
    auto result = image (mask.bounds ());
    chain.submit (kernels::retouch_combine, source, diff[now], 1.f, result);
    chain.release (diff[0]);
    chain.release (diff[1]);
    return result;
  }

  image_buffer
  blur (const image_buffer &layer, const retouch_stroke &s, pixel_rect reach)
  {
    const auto frame = context.domain;
    const auto scale = input.grid ().scale;
    const auto part = image (reach);
    if (!s.bilateral)
      {
        const auto k = gaussian_coefficients (s.radius * scale);
        chain.submit (kernels::retouch_gaussian, layer, k[0], k[1], k[2], k[3],
                      k[4], k[5], k[6], k[7], part);
        return part;
      }
    chain.submit (kernels::copy_window, layer, 0, 0, part);
    const auto lab = rgb_to_lab (part, context.working, &chain);
    const auto base = chain.allocate (reach, lab.format (), lab.grid ());
    const bilateral_grid g ({ frame.width, frame.height, scale }, s.radius,
                            100);
    const int dx = reach.x - frame.x, dy = reach.y - frame.y;
    chain.submit (kernels::bilateral_grid, lab, g.extent (dx, reach.width),
                  g.extent (dy, reach.height), g.depth, g.sigma, g.spatial,
                  g.range, g.gain (-1), dx, dy, 0, base);
    chain.release (part);
    chain.release (lab);
    auto result = lab_to_rgb (base, context.working, &chain);
    chain.release (base);
    return result;
  }

  void
  apply (const image_buffer &layer, const retouch_stroke &s, bool cover)
  {
    const auto frame = context.domain, window = layer.bounds ();
    auto placed = place (s, frame);
    if (!placed)
      return;

    // a window that lacks some of the needed input was chosen for an output
    // that does not depend on this repair, see operation_spec::region
    std::optional<pixel_rect> reach;
    if (s.algorithm == repair::blur)
      reach = blur_area (s, placed->area, frame, input.grid ().scale);
    else if (s.algorithm == repair::heal)
      reach = hull (placed->area, placed->source (placed->area, frame));
    if (reach && !contains (window, *reach))
      return;
    auto part = intersection (placed->area, window);
    if (part && s.algorithm == repair::clone && placed->angle == 0)
      part = intersection (*part,
                           { window.x - placed->dx, window.y - placed->dy,
                             window.width, window.height });
    if (!part)
      return;
    placed->area = *part;

    const auto mask
        = draw_shape (s.shape, frame, placed->area, input.grid (), &chain);
    auto patch = layer;
    if (s.algorithm == repair::blur)
      patch = blur (layer, s, *reach);
    else if (s.algorithm != repair::fill)
      patch = copy_source (layer, *placed);
    if (s.algorithm == repair::heal)
      {
        const auto source = patch;
        patch = heal (layer, source, mask);
        chain.release (source);
      }

    // finish reading the source before writing any part of an overlapping
    // destination
    const auto result = image (placed->area);
    chain.submit (kernels::retouch_mix, layer, patch, mask, s.opacity,
                  int (cover), int (s.algorithm == repair::fill), s.color[0],
                  s.color[1], s.color[2], result);
    chain.reuse (layer);
    chain.submit (kernels::retouch_stamp, result, layer);
    chain.release (result);
    chain.release (mask);
    if (s.algorithm != repair::fill)
      chain.release (patch);
  }

  void
  paint (const image_buffer &layer, int number)
  {
    if (view && view->suppress)
      return;
    for (const auto &s : settings.strokes)
      if (s.layer == number)
        apply (layer, s, view && view->coverage && view->layer == number);
  }

  void
  add (std::optional<image_buffer> &sum, const image_buffer &part)
  {
    if (!sum)
      {
        sum = part;
        return;
      }
    const auto total = image (part.bounds ());
    chain.submit (kernels::retouch_combine, *sum, part, 1.f, total);
    chain.release (*sum);
    chain.release (part);
    sum = total;
  }

  image_buffer
  stretch (const image_buffer &detail)
  {
    const auto lab = rgb_to_lab (detail, context.working, &chain);
    auto levels = view->levels;
    if (levels.empty ())
      {
        const auto measured = chain.array<float> ({ 3 });
        chain.submit (kernels::retouch_measure, lab, measured);
        chain.read_host (measured);
        const float low = (*measured) (0),
                    high = std::max ((*measured) (2), low + .11f);
        levels = { low, std::clamp ((*measured) (1), low + .05f, high - .05f),
                   high };
      }
    const float half = (levels[2] - levels[0]) / 2;
    const float gamma = std::pow (10.f, (levels[1] - levels[0] - half) / half);
    const auto adjusted
        = chain.allocate (detail.bounds (), lab.format (), lab.grid ());
    chain.submit (kernels::retouch_levels, lab, levels[0], levels[2], gamma,
                  adjusted);
    return lab_to_rgb (adjusted, context.working, &chain);
  }

  // the image is the sum of its details and the residual. repairs of merged
  // details act on their running sum
  image_buffer
  compose ()
  {
    const auto window = input.bounds ();
    const auto scale = input.grid ().scale;
    const int isolated = view && view->isolate ? view->layer : 0;
    auto low = image (window);
    chain.submit (kernels::retouch_layer, input, input,
                  int (view && view->coverage), low);
    paint (low, 0);
    std::optional<image_buffer> sum, merged;
    for (int s = 1;
         s <= detail_layers (settings.scales, context.domain, scale); ++s)
      {
        auto next = image (window), detail = image (window);
        chain.submit<2> (kernels::retouch_wavelet, low,
                         wavelet_step (s, scale), next, detail);
        chain.release (low);
        low = next;
        const bool merging = settings.merge > 0 && s >= settings.merge;
        if (merging)
          add (merged, detail);
        const auto &layer = merging ? *merged : detail;
        paint (layer, s);
        if (isolated == s)
          return stretch (layer);
        if (!merging)
          add (sum, detail);
      }
    paint (low, residual);
    if (isolated)
      return low;
    if (merged)
      add (sum, *merged);
    add (sum, low);
    return *sum;
  }
};
}

image_buffer
retouch (device_chain &chain, const image_buffer &input,
         const operation_context &context)
{
  painter p{ chain, input, context };
  const auto layer = p.compose ();
  auto output = p.image (input.bounds ());
  if (p.view && p.view->coverage)
    chain.submit (kernels::retouch_tint, layer, input, output);
  else
    chain.submit (kernels::retouch_layer, layer, input, 0, output);
  return output;
}
}
