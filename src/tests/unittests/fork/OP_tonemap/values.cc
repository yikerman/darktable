/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "common/edit_codec.h"
#include "develop/render/operation.h"
#include "develop/render/support.h"
#include "develop/render/tiles.h"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <source_location>

using namespace dt;

static void _expect(float actual, double expected, std::source_location at = std::source_location::current())
{
  if(!(std::abs(actual - expected) <= 2e-5 * std::max(1., std::abs(expected))))
  {
    std::fprintf(stderr, "line %u: got %.9g, expected %.9g\n", at.line(), actual, expected);
    std::abort();
  }
}

static image_buffer _ramp(pixel_rect r, sample_grid grid = {})
{
  const auto rgba = sample_format{color_model::rgb, channel_role::alpha};
  auto image = image_buffer::allocate(r, rgba, grid);
  for(int y = 0; y < r.height; ++y)
    for(int x = 0; x < r.width; ++x)
    {
      const float red = x * x / 512.f + .25f + (((x + y) & 1) ? .125f : 0.f);
      image(x + r.x, y + r.y, 0) = red;
      image(x + r.x, y + r.y, 1) = red * .75f;
      image(x + r.x, y + r.y, 2) = red * 1.5f;
      image(x + r.x, y + r.y, 3) = (x % 5) * .25f;
    }
  return image;
}

int main(int argc, char **argv)
{
  const auto device = argc == 1 ? backend::cpu :
    std::string_view(argv[1]) == "vulkan" ? backend::vulkan : backend::opencl;
  const memory_budget budget(64 << 20);
  auto params = defaults("tonemap");
  const auto apply = [&](const image_buffer &in) {
    const operation_context context{params, in.bounds(), DT_COLORSPACE_LIN_REC709};
    auto result = run_operation(in, context, device, budget);
    if(result.stats.target != device || result.stats.submitted != 7 || result.pixels.grid() != in.grid())
      throw std::runtime_error("unexpected tone mapping backend or grid");
    return result.pixels;
  };
  if(params.get("contrast") != 2.5f || params.get("extent") != 30) return 1;
  auto flat = image_buffer::allocate({-5, 3, 1, 1}, {color_model::rgb, channel_role::alpha});
  for(float level : {0.f, -.125f, 16.f, .125f, .0000001f})
  {
    for(int c = 0; c < 3; ++c) flat(-5, 3, c) = level;
    flat(-5, 3, 3) = .375f;
    auto out = apply(flat);
    _expect(out(-5, 3), level * std::pow(level > 0 ? level : 1e-6, -.6) / std::exp(1.));
    if(out(-5, 3, 3) != .375f) return 2;
  }

  // sampled from 568e41788a src/iop/tonemap.cc:94 with a single splat thread
  const auto ramp = _ramp({7, -11, 67, 51}, {.5});
  struct sample { float contrast, extent; std::array<double, 5> red; };
  constexpr sample cases[]{
    {1, 30, {.06636311, .12606682, 2.04752088, 2.06783342, 4.12186337}},
    {2.5f, 0, {.170020685, .331552535, .81047350, .784704387, 1.05626583}},
    {5, 30, {.175264299, .288370609, .605701685, .603031516, 1.00060999}},
    {5, 100, {.178969592, .290531754, .659398496, .665971696, 1.07931066}}
  };
  constexpr int xs[]{0, 1, 51, 52, 66};
  for(const auto &test : cases)
  {
    params.fields.at("contrast") = test.contrast;
    params.fields.at("extent") = test.extent;
    const auto out = apply(ramp);
    for(int i = 0; i < 5; ++i)
    {
      const int x = xs[i] + 7, y = i == 4 ? 39 : -11;
      _expect(out(x, y), test.red[i]);
      _expect(out(x, y, 1), .75 * test.red[i]);
      _expect(out(x, y, 2), 1.5 * test.red[i]);
      if(out(x, y, 3) != ramp(x, y, 3)) return 3;
    }
  }
  const pixel_rect frame{0, 0, 113, 81};
  const auto rgb = _ramp(frame);
  pinned_source source(std::array<std::uint8_t, 1>{1});
  revision_resources available;
  available.originals.emplace(source.id(), source);
  edit image{};
  image.source = source.id();
  image.masks.emplace(mask_id{1}, mask{instance_id{2}, .75f});
  input_facts facts{};
  facts.decoder = image_decoder::tiff;
  facts.full = facts.active = frame;
  facts.working = image.working;
  const decoded_image original{source.id(), facts, rgb};
  for(float extent : {0.f, 8.f})
  {
    params.fields.at("extent") = extent;
    const int halo = extent == 0 ? 12 : 26;
    if(required_input(params, frame, {40, 30, 2, 1}) != pixel_rect{40-halo, 30-halo, 2+2*halo, 1+2*halo})
      return 4;
    image.stack = {{instance_id{1}, exposure{1}}, {instance_id{2}, params, true, mask_id{1}}};
    auto saved = std::make_shared<const edit>(decode_edit(encode_edit(image)));
    if(*saved != image) return 5;
    auto request = capture_request(saved, available, {frame});
    const auto whole = evaluate_photo(request, original);
    tile_stats stats;
    const auto tiled = evaluate_tiled(request, original, budget, {36, 27, false, &stats, device});
    if(stats.whole_frame || stats.tiles != 12 || stats.max_input_pixels >= 113 * 81) return 6;
    if(device != backend::cpu && (stats.device_tiles != stats.tiles || stats.downloaded < 2 * rgb.raw()->size_in_bytes()))
      return 7;
    for(int y = 0; y < frame.height; ++y)
      for(int x = 0; x < frame.width; ++x)
        for(int c = 0; c < 4; ++c) _expect(tiled.pixels(x, y, c), whole.pixels(x, y, c));
  }
  if(budget.used()) return 8;
  const auto scratch = operation_scratch(params, frame.width * frame.height, {frame.width, frame.height});
  if(!scratch) return 9;
  try
  {
    run_operation(rgb, {params, frame, image.working}, backend::cpu, memory_budget(rgb.raw()->size_in_bytes()));
    return 10;
  }
  catch(const std::bad_alloc &) {}
  params.fields.at("contrast") = 0.f;
  try { apply(flat); return 11; }
  catch(const std::invalid_argument &) {}
}
