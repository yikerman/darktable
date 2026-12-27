/*
    This file is part of darktable,
    Copyright (C) 2021-2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "settings.h"
#include "ir/operation_definition.hpp"

#include <algorithm>
#include <cmath>

namespace dt::ops
{
namespace
{
constexpr float bspline_sigma = 1.0553651328015339f;
constexpr int max_bands = 10;
}

float
diffuse_scale_radius (int band)
{
  // variance adds across the successive spline passes at steps 1, 2, 4, ...
  const int steps_squared = ((1 << (2 * (band + 1))) - 1) / 3;
  return bspline_sigma * std::sqrt (float (steps_squared));
}

int
diffuse_scales (const diffuse_settings &p, double scale)
{
  const float radius = 2 * (p.radius + p.radius_center) * std::min (1., scale);
  int bands = 1;
  while (bands < max_bands && diffuse_scale_radius (bands - 1) < radius)
    ++bands;
  return bands;
}

static input_area
_needs (const diffuse_settings &p, const operation_frame &frame,
        output_area window)
{
  const int steps = (1 << diffuse_scales (p, frame.scale)) - 1;
  // each band reaches two steps during analysis and one during synthesis
  return around (window, 3 * steps * std::max (1, p.iterations), frame);
}

static operation_memory
_memory (const diffuse_settings &p, const operation_frame &frame)
{
  // the other low band is the output, and a device keeps a copy of each buffer
  return { .managed_bytes_per_pixel
           = 2 * (1 + diffuse_scales (p, frame.scale)) * 4 * sizeof (float) };
}

using s = diffuse_settings;

static field<s>
_speed (const char *key, float s::*value, const char *label,
        const char *tooltip)
{
  return { .key = key,
           .value = value,
           .label = label,
           .min = -1,
           .digits = 2,
           .display_scale = 100,
           .tooltip = tooltip,
           .suffix = "%" };
}

static field<s>
_direction (const char *key, float s::*value, const char *label,
            const char *tooltip)
{
  return { .key = key,
           .value = value,
           .label = label,
           .min = -10,
           .max = 10,
           .digits = 2,
           .display_scale = 100,
           .tooltip = tooltip,
           .suffix = "%" };
}

extern const operation_spec diffuse_spec
    = operation_definition<
        s>{ .label = N_ ("diffuse or sharpen"),
            .model = color_model::rgb,
            .fields
            = { { .key = "iterations",
                  .value = &s::iterations,
                  .label = N_ ("iterations"),
                  .max = 500,
                  .step = 1,
                  .digits = 0,
                  .tooltip
                  = N_ ("more iterations make the effect stronger but "
                        "slower\nmore iterations help reconstruct detail "
                        "when sharpening or inpainting"),
                  .soft_min = 1,
                  .soft_max = 128 },
                { .key = "radius_center",
                  .value = &s::radius_center,
                  .label = N_ ("central radius"),
                  .max = 1024,
                  .step = 1,
                  .digits = 0,
                  .tooltip
                  = N_ ("main scale of diffusion\nzero favors the finest "
                        "detail for deblurring and denoising\nincrease "
                        "to act on local contrast instead"),
                  .soft_max = 512,
                  .suffix = " px" },
                { .key = "radius",
                  .value = &s::radius,
                  .label = N_ ("radius span"),
                  .max = 2048,
                  .step = 1,
                  .digits = 0,
                  .tooltip = N_ (
                      "width of the diffusion around the central radius\nfor "
                      "deblurring, match the width of the lens blur"),
                  .soft_min = 1,
                  .soft_max = 512,
                  .suffix = " px" },
                _speed (
                    "first", &s::first, N_ ("1st order speed"),
                    N_ ("diffusion speed of low-frequency detail in the first "
                        "direction\nnegative values sharpen, positive values "
                        "blur")),
                _speed (
                    "second", &s::second, N_ ("2nd order speed"),
                    N_ ("diffusion speed of low-frequency detail in the "
                        "second direction\nnegative values sharpen, positive "
                        "values blur")),
                _speed (
                    "third", &s::third, N_ ("3rd order speed"),
                    N_ ("diffusion speed of high-frequency detail in the "
                        "third direction\nnegative values sharpen, positive "
                        "values blur")),
                _speed (
                    "fourth", &s::fourth, N_ ("4th order speed"),
                    N_ ("diffusion speed of high-frequency detail in the "
                        "fourth direction\nnegative values sharpen, positive "
                        "values blur")),
                _direction (
                    "anisotropy_first", &s::anisotropy_first,
                    N_ ("1st order anisotropy"),
                    N_ ("direction of 1st order speed\nnegative values "
                        "follow gradients, positive values avoid edges, "
                        "zero affects both equally")),
                _direction (
                    "anisotropy_second", &s::anisotropy_second,
                    N_ ("2nd order anisotropy"),
                    N_ ("direction of 2nd order speed\nnegative values "
                        "follow gradients, positive values avoid edges, "
                        "zero affects both equally")),
                _direction (
                    "anisotropy_third", &s::anisotropy_third,
                    N_ ("3rd order anisotropy"),
                    N_ ("direction of 3rd order speed\nnegative values "
                        "follow gradients, positive values avoid edges, "
                        "zero affects both equally")),
                _direction (
                    "anisotropy_fourth", &s::anisotropy_fourth,
                    N_ ("4th order anisotropy"),
                    N_ ("direction of 4th order speed\nnegative values "
                        "follow gradients, positive values avoid edges, "
                        "zero affects both equally")),
                { .key = "sharpness",
                  .value = &s::sharpness,
                  .label = N_ ("sharpness"),
                  .min = -1,
                  .digits = 1,
                  .display_scale = 100,
                  .tooltip
                  = N_ ("increase or decrease the sharpness of the highest "
                        "frequencies\nuse to keep details after blooming"),
                  .soft_min = -.25,
                  .soft_max = .25,
                  .suffix = "%" },
                { .key = "regularization",
                  .value = &s::regularization,
                  .label = N_ ("edge sensitivity"),
                  .max = 4,
                  .tooltip
                  = N_ ("increase to exclude more edges from diffusion "
                        "when fringes or halos appear") },
                { .key = "variance_threshold",
                  .value = &s::variance_threshold,
                  .label = N_ ("edge threshold"),
                  .min = -2,
                  .max = 2,
                  .tooltip
                  = N_ ("decrease to boost detail on smooth "
                        "surfaces\nincrease if smooth surfaces become "
                        "noisy or dark areas become oversharpened") },
                { .key = "threshold",
                  .value = &s::threshold,
                  .label = N_ ("luminance masking threshold"),
                  .max = 8,
                  .digits = 0,
                  .display_scale = 100,
                  .tooltip
                  = N_ ("zero disables luminance masking\nincrease to "
                        "inpaint highlights above the threshold"),
                  .suffix = "%" } },
            .needs = _needs,
            .memory = _memory,
            .order = 28.52,
            .presets = {
                { N_ ("lens deblur | soft"),
                  { .iterations = 8,
                    .first = -0.25f,
                    .second = 0.125f,
                    .third = -0.50f,
                    .fourth = 0.25f,
                    .anisotropy_first = 1.f,
                    .anisotropy_third = 1.f,
                    .regularization = 3.f,
                    .variance_threshold = 1.f } },
                { N_ ("lens deblur | medium"),
                  { .iterations = 16,
                    .radius = 10,
                    .first = -0.25f,
                    .second = 0.125f,
                    .third = -0.50f,
                    .fourth = 0.25f,
                    .anisotropy_first = 1.f,
                    .anisotropy_third = 1.f,
                    .regularization = 3.f,
                    .variance_threshold = 1.f } },
                { N_ ("lens deblur | hard"),
                  { .iterations = 24,
                    .radius = 12,
                    .first = -0.25f,
                    .second = 0.125f,
                    .third = -0.50f,
                    .fourth = 0.25f,
                    .anisotropy_first = 1.f,
                    .anisotropy_third = 1.f,
                    .regularization = 3.f,
                    .variance_threshold = 1.f } },
                { N_ ("dehaze | default"),
                  { .iterations = 10,
                    .radius = 512,
                    .first = -0.20f,
                    .second = 0.10f,
                    .third = -0.20f,
                    .fourth = 0.10f,
                    .anisotropy_first = 2.f,
                    .anisotropy_third = 2.f,
                    .regularization = 2.5f,
                    .variance_threshold = 0.25f } },
                { N_ ("dehaze | extra contrast"),
                  { .iterations = 10,
                    .radius = 512,
                    .first = -0.20f,
                    .second = 0.10f,
                    .third = -0.20f,
                    .fourth = 0.10f,
                    .anisotropy_first = 2.f,
                    .anisotropy_third = 2.f,
                    .sharpness = 0.007f,
                    .regularization = 1.0f,
                    .variance_threshold = 0.25f } },
                { N_ ("denoise | fine"),
                  { .iterations = 32,
                    .radius_center = 2,
                    .radius = 1,
                    .first = 0.06f,
                    .third = 0.06f,
                    .anisotropy_first = 2.f,
                    .anisotropy_third = 2.f,
                    .regularization = 4.f,
                    .variance_threshold = -0.25f } },
                { N_ ("denoise | medium"),
                  { .iterations = 32,
                    .radius_center = 4,
                    .radius = 3,
                    .first = 0.05f,
                    .third = 0.05f,
                    .anisotropy_first = 2.f,
                    .anisotropy_third = 2.f,
                    .regularization = 4.f,
                    .variance_threshold = -0.25f } },
                { N_ ("denoise | coarse"),
                  { .iterations = 32,
                    .radius_center = 8,
                    .radius = 6,
                    .first = 0.04f,
                    .third = 0.04f,
                    .anisotropy_first = 2.f,
                    .anisotropy_third = 2.f,
                    .regularization = 4.f,
                    .variance_threshold = -0.25f } },
                { N_ ("surface blur"),
                  { .iterations = 2,
                    .radius = 32,
                    .first = 1.0f,
                    .second = 1.0f,
                    .third = 1.0f,
                    .fourth = 1.0f,
                    .anisotropy_first = 4.f,
                    .anisotropy_second = 4.f,
                    .anisotropy_third = 4.f,
                    .anisotropy_fourth = 4.f,
                    .regularization = 4.f } },
                { N_ ("artistic effects | bloom"),
                  { .radius = 32,
                    .first = 0.5f,
                    .second = 0.5f,
                    .third = 0.5f,
                    .fourth = 0.5f } },
                { N_ ("sharpen demosaicing | no AA filter"),
                  { .radius = 4,
                    .first = -0.25f,
                    .second = -0.25f,
                    .third = -0.25f,
                    .fourth = -0.25f,
                    .anisotropy_first = 1.f,
                    .anisotropy_second = 1.f,
                    .anisotropy_third = 1.f,
                    .anisotropy_fourth = 1.f,
                    .regularization = 1.f } },
                { N_ ("sharpen demosaicing | AA filter"),
                  { .first = -0.25f,
                    .second = -0.25f,
                    .third = -0.25f,
                    .fourth = -0.25f,
                    .anisotropy_first = 1.f,
                    .anisotropy_second = 1.f,
                    .anisotropy_third = 1.f,
                    .anisotropy_fourth = 1.f,
                    .regularization = 1.f } },
                { N_ ("artistic effects | simulate watercolor"),
                  { .iterations = 4,
                    .radius = 64,
                    .third = 0.5f,
                    .fourth = 0.5f,
                    .anisotropy_third = 4.f,
                    .anisotropy_fourth = 4.f,
                    .regularization = 2.f } },
                { N_ ("artistic effects | simulate line drawing"),
                  { .iterations = 50,
                    .radius = 64,
                    .first = -1.f,
                    .second = -1.f,
                    .third = -1.f,
                    .fourth = -1.f,
                    .anisotropy_first = -5.f,
                    .anisotropy_second = -5.f,
                    .anisotropy_third = -5.f,
                    .anisotropy_fourth = -5.f,
                    .regularization = 4.f } },
                { N_ ("local contrast | normal"),
                  { .iterations = 10,
                    .radius_center = 512,
                    .radius = 384,
                    .first = -0.50f,
                    .fourth = -0.50f,
                    .anisotropy_first = -2.5f,
                    .anisotropy_fourth = -2.5f,
                    .regularization = 1.f,
                    .variance_threshold = 1.f } },
                { N_ ("local contrast | fine"),
                  { .iterations = 5,
                    .radius = 170,
                    .first = -0.15f,
                    .second = 0.05f,
                    .third = 0.05f,
                    .fourth = -0.15f,
                    .anisotropy_first = 10.f,
                    .anisotropy_fourth = 10.f,
                    .regularization = 2.f } },
                { N_ ("inpaint highlights"),
                  { .iterations = 32,
                    .radius = 4,
                    .fourth = 0.5f,
                    .anisotropy_fourth = 2.f,
                    .threshold = 1.41f } },
                { N_ ("sharpness | fast"),
                  { .radius = 128,
                    .third = -0.50f,
                    .anisotropy_third = 5.f,
                    .regularization = 0.25f,
                    .variance_threshold = 0.25f } },
                { N_ ("sharpness | normal"),
                  { .iterations = 3,
                    .radius = 3,
                    .first = 0.0065f,
                    .second = -0.25f,
                    .third = -0.25f,
                    .fourth = -0.2774f,
                    .anisotropy_first = 1.f,
                    .anisotropy_second = 1.f,
                    .anisotropy_third = 1.f,
                    .anisotropy_fourth = 1.f,
                    .regularization = 2.94f } },
                { N_ ("sharpness | strong"),
                  { .iterations = 6,
                    .radius = 3,
                    .first = 0.0065f,
                    .second = -0.25f,
                    .third = -0.25f,
                    .fourth = -0.2774f,
                    .anisotropy_first = 1.f,
                    .anisotropy_second = 1.f,
                    .anisotropy_third = 1.f,
                    .anisotropy_fourth = 1.f,
                    .regularization = 2.15f,
                    .variance_threshold = 0.22f } },
                { N_ ("local contrast | fast"),
                  { .radius_center = 512,
                    .radius = 512,
                    .third = -0.50f,
                    .anisotropy_third = 5.f,
                    .regularization = 0.01f,
                    .variance_threshold = 0.05f } },
            } };
}
