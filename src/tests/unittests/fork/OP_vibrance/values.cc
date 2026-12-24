/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "common/edit_codec.h"
#include "develop/render/operation.h"

using namespace dt;

int main()
{
  // chroma 0, 40, 64, 160 and 320. the last swatch exceeds the nominal Lab range
  constexpr float source[][4] = {{64, 0, 0, 1}, {64, 24, -32, .25f}, {64, -64, 0, .5f},
                                 {64, -96, 128, .75f}, {64, 0, 320, 0}};
  constexpr float normal[][3] = {{64, 0, 0}, {63.375f, 24.9375f, -33.25f}, {63, -68, 0},
                                 {61.5f, -111, 148}, {59, 0, 420}};
  constexpr float full[][3] = {{64, 0, 0}, {61.5f, 27.75f, -37}, {60, -80, 0},
                               {54, -156, 208}, {44, 0, 720}};
  const pixel_rect bounds{7, 3, 5, 1};
  auto input = image_buffer::allocate(bounds, {color_model::lab, channel_role::alpha});
  for(int x = 0; x < bounds.width; ++x)
    for(int c = 0; c < 4; ++c) input(bounds.x + x, bounds.y, c) = source[x][c];

  edit image{};
  image.stack = {{instance_id{1}, defaults("vibrance")}};
  auto &params = std::get<operation_values>(image.stack.front().params);
  const auto check = [&](const auto &expected) {
    const auto out = run_operation(input, {params, bounds, image.working}, backend::cpu, memory_budget(1024)).pixels;
    for(int x = 0; x < bounds.width; ++x)
    {
      for(int c = 0; c < 3; ++c)
        if(out(bounds.x + x, bounds.y, c) != expected[x][c]) return false;
      if(out(bounds.x + x, bounds.y, 3) != source[x][3]) return false;
    }
    return decode_edit(encode_edit(image)) == image;
  };

  if(params.get("amount") != 25.f || !check(normal)) return 1;
  params.fields.at("amount") = 100.f;
  if(!check(full)) return 2;
  params.fields.at("amount") = 0.f;
  if(!check(source)) return 3;
  for(float invalid : {-1.f, 101.f})
  {
    params.fields.at("amount") = invalid;
    if(valid_operation(params)) return 4;
  }
}
