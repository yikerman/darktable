/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "common/edit_codec.h"
#include "develop/render/operation.h"

#include <array>
#include <cmath>
#include <cstdio>

using namespace dt;

int main(int argc, char **argv)
{
  const auto target = argc == 1 ? backend::cpu :
      std::string_view(argv[1]) == "vulkan" ? backend::vulkan : backend::opencl;
  // both neighbors of a lookup boundary, then the last bin and both highlight extrapolations
  const float l[]{-3, 25, std::nextafter(50.f, 0.f), 50, std::nextafter(50.f, 100.f),
                  50 + 100.f / 65536, 75, 99.99999f, 100, 100.00001f, 125, 250};
  const pixel_rect bounds{7, 3, int(std::size(l)), 1};
  auto input = image_buffer::allocate(bounds, {color_model::lab, channel_role::alpha}, {.5});
  for(int i = 0; i < bounds.width; ++i)
  {
    const int x = bounds.x + i;
    input(x, 3, 0) = l[i];
    input(x, 3, 1) = 31;
    input(x, 3, 2) = -84;
    input(x, 3, 3) = i / 16.f;
  }

  edit image{};
  image.stack = {{instance_id{1}, defaults("colisa")}};
  auto &p = std::get<operation_values>(image.stack.front().params);
  using samples = std::array<float, std::size(l)>;
  const auto check = [&](const samples &expected, float a, float b) {
    const auto result = run_operation(input, {p, bounds, image.working}, target, memory_budget(8192));
    const auto &out = result.pixels;
    if(result.stats.target != target || out.bounds() != bounds || out.grid() != input.grid()) return false;
    for(int i = 0; i < bounds.width; ++i)
    {
      const int x = bounds.x + i;
      if(!(std::abs(out(x, 3, 0) - expected[i]) < .00025f)
         || out(x, 3, 1) != a || out(x, 3, 2) != b || out(x, 3, 3) != input(x, 3, 3))
      {
        std::fprintf(stderr, "L %.9g produced %.9g, expected %.9g\n", l[i], out(x, 3, 0), expected[i]);
        return false;
      }
    }
    return decode_edit(encode_edit(image)) == image;
  };

  // reference samples from colisa's table-based CPU process at 568e41788a
  if(!check({0, 25, 49.998474f, 50, 50, 50.001526f, 75, 99.998474f, 99.998474f, 99.998474f,
             124.99411f, 249.975403f}, 31, -84)) return 1;
  p.fields = {{"contrast", -.5f}, {"brightness", .5f}, {"saturation", -1.f}};
  if(!check({50, 61.237248f, 70.709595f, 70.710678f, 70.710678f, 70.710678f, 79.056946f,
             86.601654f, 86.601654f, 86.601654f, 93.017159f, 116.137848f}, 0, 0)) return 2;
  p.fields = {{"contrast", .5f}, {"brightness", -.5f}, {"saturation", 1.f}};
  if(!check({0, .8418264f, 24.995422f, 25, 25, 25.003052f, 82.488838f, 99.996948f,
             99.996948f, 99.996948f, 114.282669f, 173.034286f}, 62, -168)) return 3;
  p.fields = {{"contrast", -1.f}, {"brightness", 1.f}, {"saturation", .5f}};
  samples flat;
  flat.fill(79.3700485f);
  if(!check(flat, 46.5f, -126)) return 4;
  p.fields = {{"contrast", 1.f}, {"brightness", -1.f}, {"saturation", -.5f}};
  if(!check({0, .00336595f, 12.494279f, 12.5f, 12.5f, 12.504578f, 90.618813f, 99.995422f,
             99.995422f, 99.995422f, 107.029938f, 132.196991f}, 15.5f, -42)) return 5;
  for(const auto &[key, value] : p.fields)
    for(const float bad : {-1.01f, 1.01f})
    {
      auto invalid = p;
      invalid.fields.at(key) = bad;
      if(valid_operation(invalid)) return 6;
    }
}
