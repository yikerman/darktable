/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "runtime/coverage.h"
#include "runtime/gaussian.h"
#include "runtime/masks/draw.h"
#include "runtime/point.h"

#include "kernels/blend_fill.h"
#include "kernels/blend_mask_lab.h"
#include "kernels/blend_mask_rgb.h"
#include "kernels/blend_opacity.h"
#include "kernels/blend_raw.h"
#include "kernels/blend_scene.h"
#include "kernels/blend_threshold.h"
#include "kernels/detail_mask.h"
#include "kernels/mask_blur.h"
#include "kernels/mask_combine.h"
#include "kernels/mask_feather.h"
#include "kernels/mask_tone.h"
#include "kernels/mask_value_lab.h"
#include "kernels/mask_value_rgb.h"
#include "kernels/scharr.h"

#include <algorithm>
#include <stdexcept>
#include <utility>

namespace dt
{
static constexpr sample_format _coverage{ color_model::none,
                                          channel_role::coverage };

static void
_check_grid (const image_buffer &input, const image_buffer &other)
{
  if (input.bounds () != other.bounds () || input.grid () != other.grid ())
    throw std::invalid_argument ("incompatible blend inputs");
}

static void
_check_plane (const image_buffer &input, const image_buffer &plane)
{
  _check_grid (input, plane);
  if (plane.format () != _coverage)
    throw std::invalid_argument ("expected a coverage plane");
}

static image_buffer
_fill (device_chain &chain, const image_buffer &input, float value)
{
  return invoke_image (chain, input.bounds (), _coverage, input.grid (),
                       kernels::blend_fill, value);
}

static image_buffer
_opacity (device_chain &chain, const image_buffer &plane, float opacity,
          bool invert)
{
  if (!invert && opacity == 1.f)
    return plane;
  return invoke_image (chain, plane.bounds (), _coverage, plane.grid (),
                       kernels::blend_opacity, plane, opacity, int (invert));
}

static const std::optional<image_buffer> &
_lookup (const image_buffer &input, const coverage_planes &planes, mask_id id)
{
  const auto it = planes.find (id);
  if (it == planes.end ())
    throw std::invalid_argument ("missing coverage plane");
  if (it->second)
    _check_plane (input, *it->second);
  return it->second;
}

static int
_slot (mask_channel component)
{
  constexpr std::array slots{ 0, 1, 2, 3, 8, 9, 10, 8, 9, 10, 0, 1, 2, 8, 9 };
  return slots[int (component)];
}

image_buffer
channel_values (device_chain &chain, const image_buffer &source,
                mask_channel component,
                dt_colorspaces_color_profile_type_t working)
{
  const int channel = _slot (component);
  if (component >= mask_channel::lab_l)
    return invoke_image (chain, source.bounds (), _coverage, source.grid (),
                         kernels::mask_value_lab,
                         rgb_to_lab (chain, source, working), channel);
  const auto &m = working_profile (working).to_xyz;
  return invoke_image (chain, source.bounds (), _coverage, source.grid (),
                       kernels::mask_value_rgb, source, channel, m[1], m[4],
                       m[7], m[0], m[1], m[2], m[3], m[4], m[5], m[6], m[7],
                       m[8], int (component >= mask_channel::jz));
}

static image_buffer
_band (device_chain &chain, const parametric &band, const image_buffer &input,
       const image_buffer *candidate, const mask_domain &domain)
{
  const int channel = _slot (band.component);
  auto table = std::make_shared<Halide::Runtime::Buffer<float>> (
      DEVELOP_BLENDIF_SIZE * DEVELOP_BLENDIF_PARAMETER_ITEMS);
  table->fill (0.f);
  std::uint32_t flags = 0;
  for (const auto side : { 0, 1 })
    {
      const auto &b = band.bands[side];
      if (!b.enabled)
        continue;
      const int slot = channel + side * DEVELOP_BLENDIF_GRAY_out;
      flags |= std::uint32_t (1) << slot;
      if (b.invert)
        flags |= std::uint32_t (1) << (16 + slot);
      auto *v = table->data () + slot * DEVELOP_BLENDIF_PARAMETER_ITEMS;
      std::ranges::copy (b.limits, v);
      if (v[1] > v[0])
        v[4] = 1.f / (v[1] - v[0]);
      if (v[3] > v[2])
        v[5] = 1.f / (v[3] - v[2]);
    }
  auto full = _fill (chain, input, 1.f);
  if (!flags)
    return full;
  const auto &first = domain.samples (
      band.bands[0].enabled ? input : *candidate, band.component);
  const auto &second = band.bands[1].enabled
                           ? domain.samples (*candidate, band.component)
                           : first;
  if (band.component >= mask_channel::lab_l)
    {
      const auto lab = rgb_to_lab (chain, first, domain.working);
      const auto other = &first == &second
                             ? lab
                             : rgb_to_lab (chain, second, domain.working);
      return invoke_image (chain, input.bounds (), _coverage, input.grid (),
                           kernels::blend_mask_lab, lab, other, full, table,
                           flags, 0, 0, 1.f);
    }
  const auto &m = working_profile (domain.working).to_xyz;
  return invoke_image (chain, input.bounds (), _coverage, input.grid (),
                       kernels::blend_mask_rgb, first, second, full, table,
                       flags, 0, 0, 1.f, m[1], m[4], m[7], m[0], m[1], m[2],
                       m[3], m[4], m[5], m[6], m[7], m[8],
                       int (band.component >= mask_channel::jz));
}

int
feather_radius (float radius, double scale, pixel_rect frame)
{
  const double size = std::ceil (2. * radius * std::sqrt (scale));
  return int (
      std::clamp (size, 1., double (std::max (frame.width, frame.height))));
}

std::optional<image_buffer>
make_coverage (device_chain &chain, const mask &part,
               const image_buffer &input, const image_buffer *candidate,
               const coverage_planes &planes, const image_buffer *raster,
               std::optional<mask_domain> domain)
{
  if (!part.enabled)
    return {};
  const auto frame = domain.value_or (
      mask_domain{ input.bounds (), DT_COLORSPACE_LIN_REC709 });
  const auto guided = [&] (guide side) -> const image_buffer &
    {
      const auto *source = side == guide::candidate ? candidate : &input;
      if (!source || source->format ().model != color_model::rgb)
        throw std::invalid_argument ("mask requires an RGB guide");
      _check_grid (input, *source);
      return *source;
    };
  const auto apply = [&] (const auto &kernel, const auto &...args)
    {
      return invoke_image (chain, input.bounds (), _coverage, input.grid (),
                           kernel, args...);
    };
  const auto refine = [&] (image_buffer plane, const refinement &r)
    {
      if (r.details != 0)
        {
          const auto detail
              = frame.detail ? *frame.detail
                             : apply (kernels::scharr, input, 1.f, 1.f, 1.f);
          const float level = .005f
                              * (r.details > 0 ? r.details * r.details
                                               : 1.f - std::sqrt (-r.details));
          const auto weights = apply (kernels::detail_mask, detail, level,
                                      int (r.details > 0));
          plane = apply (kernels::mask_combine, plane, weights,
                         DT_MASKS_COMBINE_PRODUCT, 1.f, 0);
        }
      const auto feather = [&]
        {
          const int radius
              = feather_radius (r.feather, input.grid ().scale, frame.bounds);
          plane = apply (kernels::mask_feather, plane, guided (r.from), radius,
                         .5f, 10.f);
        };
      if (r.feather > 0 && r.feather_first)
        feather ();
      if (r.blur > 0)
        {
          if (frame.bounds != input.bounds ())
            throw std::invalid_argument (
                "recursive mask blur needs full frame");
          const auto k = gaussian_coefficients (r.blur * input.grid ().scale);
          plane = apply (kernels::mask_blur, plane, k[0], k[1], k[2], k[3],
                         k[4], k[5], k[6], k[7]);
        }
      if (r.feather > 0 && !r.feather_first)
        feather ();
      if (r.contrast != 0 || r.brightness != 0)
        plane = apply (kernels::mask_tone, plane, std::exp (3.f * r.contrast),
                       r.brightness, 1.f);
      return plane;
    };
  std::optional<image_buffer> plane;
  if (const auto *value = std::get_if<float> (&part.value))
    plane = _fill (chain, input, *value);
  else if (const auto *t = std::get_if<threshold> (&part.value))
    plane = apply (kernels::blend_threshold, guided (t->from),
                   int (t->component), t->minimum);
  else if (const auto *p = std::get_if<parametric> (&part.value))
    plane = _band (chain, *p, input,
                   p->bands[1].enabled ? &guided (guide::candidate) : nullptr,
                   frame);
  else if (const auto *group = std::get_if<mask_group> (&part.value))
    {
      for (const auto &member : group->members)
        {
          if (!member.enabled)
            continue;
          const auto &child = _lookup (input, planes, member.child);
          if (!child)
            continue;
          const auto layer = refine (*child, member.refine);
          if (!plane || member.combine == DT_MASKS_COMBINE_REPLACE)
            plane = _opacity (chain, layer, member.opacity, member.invert);
          else
            plane
                = apply (kernels::mask_combine, *plane, layer, member.combine,
                         member.opacity, int (member.invert));
        }
    }
  else if (std::holds_alternative<asset_id> (part.value)
           || std::holds_alternative<operation_raster> (part.value))
    {
      if (!raster)
        {
          // an unavailable raster applies nowhere, even in reverse polarity
          // (568e41788a src/develop/blend.c:1152-1157)
          if (std::holds_alternative<operation_raster> (part.value))
            return _fill (chain, input, 0);
          throw std::invalid_argument ("missing raster mask");
        }
      plane = frame.warp && std::holds_alternative<asset_id> (part.value)
                  ? frame.warp (*raster)
                  : *raster;
      _check_plane (input, *plane);
    }
  else
    {
      plane = draw_shape (chain, *drawing (part), frame.bounds,
                          frame.warp ? frame.source : input.bounds (),
                          input.grid ());
      if (frame.warp)
        plane = frame.warp (*plane);
    }
  if (!plane)
    return {};
  return _opacity (chain, refine (*plane, part.refine), part.opacity,
                   part.invert);
}

image_buffer
blend_scene (device_chain &chain, const image_buffer &input,
             const image_buffer &candidate, const instance &item,
             const coverage_planes &planes,
             std::optional<image_buffer> *finished, bool suppress_mask)
{
  if (!item.enabled)
    return input;
  if (!item.blend_enabled)
    return candidate;
  const bool sensor = input.format ().role == channel_role::sensor;
  if ((!sensor && input.format ().model != color_model::rgb)
      || candidate.format () != input.format ())
    throw std::invalid_argument (
        "blend requires matching sensor or RGB images");
  _check_grid (input, candidate);

  if (!supports_blend (item.mode, sensor))
    throw std::invalid_argument ("invalid blend mode");
  const auto plane = item.coverage && !suppress_mask
                         ? _lookup (input, planes, *item.coverage)
                         : std::nullopt;
  const auto coverage = plane ? _opacity (chain, *plane, item.opacity, false)
                              : _fill (chain, input, item.opacity);
  if (finished)
    *finished = coverage;
  if (sensor)
    return invoke_image (chain, input.bounds (), input.format (),
                         input.grid (), kernels::blend_raw, input, candidate,
                         coverage, item.mode);
  return invoke_image (chain, input.bounds (), input.format (), input.grid (),
                       kernels::blend_scene, input, candidate, coverage,
                       item.mode, std::exp2 (item.blend_ev), 1);
}
}
