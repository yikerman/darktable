/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "codecs/ai/restore.hpp"
#include "core/work_queue.h"
#include "dt_hl_ai_bayer_codes_cpu.h"
#include "dt_hl_ai_bayer_pack_cpu.h"
#include "dt_hl_ai_bayer_unpack_cpu.h"
#include "dt_hl_ai_pack_cpu.h"
#include "dt_hl_ai_recover_cpu.h"
#include "dt_hl_ai_shadows_cpu.h"
#include "dt_hl_ai_unpack_cpu.h"

#include <HalideBuffer.h>
#include <algorithm>
#include <glib/gi18n.h>

namespace dt::ai
{
namespace
{
void
_check (int status)
{
  if (status)
    throw std::runtime_error (_ ("neural restoration failed"));
}

using plane = Halide::Runtime::Buffer<float, 3>;
void
_tiles (const session &net, const image_buffer &src, image_buffer &dst,
        int scale, int channels, int overlap, int tile, int dx, int dy,
        auto pack, auto unpack, std::stop_token stop)
{
  auto in = net.inputs ();
  if (in.empty () || in.size () > 2 || in[0].shape.size () != 4
      || net.outputs ().size () != 1)
    throw std::invalid_argument (_ ("invalid restoration model"));
  auto &shape = in[0].shape;
  if (shape[2] > 0 || shape[3] > 0)
    {
      if (shape[2] != shape[3] || shape[2] > 8192)
        throw std::invalid_argument (_ ("unsupported model patch size"));
      tile = int (shape[2]);
    }
  if (tile <= 2 * overlap || tile > 8192 / scale)
    throw std::invalid_argument (_ ("invalid model tile size"));
  int stride = tile - 2 * overlap;
  const auto b = src.bounds ();
  const int unit = channels == 4 ? 2 : 1;
  const int width = tile * scale;
  std::vector<tensor> inputs{ { { 1, channels, tile, tile },
                                std::vector<float> (std::size_t (tile) * tile
                                                    * channels) } };
  if (in.size () == 2)
    inputs.push_back (
        { { 1, 1, tile, tile },
          std::vector<float> (std::size_t (tile) * tile, 25.f / 255) });
  plane data (std::get<std::vector<float>> (inputs[0].values).data (), tile,
              tile, channels);
  auto bounds = dst.bounds ();
  for (int y = -dy; y < b.height; y += stride * unit)
    for (int x = -dx; x < b.width; x += stride * unit)
      {
        check_canceled (stop);
        const int left = x - unit * overlap, top = y - unit * overlap;
        pack (left, top, data.raw_buffer ());
        auto results = net.run (inputs, stop);
        auto &result = results.front ();
        auto *values = std::get_if<std::vector<float>> (&result.values);
        if (!values
            || result.shape != std::vector<std::int64_t>{ 1, 3, width, width })
          throw std::invalid_argument (_ ("unexpected restoration output"));
        plane output (values->data (), width, width, 3);
        int u = std::max (0, x), v = std::max (0, y);
        auto window = dst.crop (
            { bounds.x + u * (scale / unit), bounds.y + v * (scale / unit),
              (std::min (b.width, x + stride * unit) - u) * (scale / unit),
              (std::min (b.height, y + stride * unit) - v) * (scale / unit) });
        unpack (left, top, data.raw_buffer (), output.raw_buffer (),
                window.raw ());
      }
}

void
_validate (const restoration &options)
{
  if (!(options.strength >= 0 && options.strength <= 1)
      || (options.scale != 1 && options.scale != 2 && options.scale != 4))
    throw std::invalid_argument (_ ("invalid restoration settings"));
}
}

image_buffer
restore (const inference &network, const image_buffer &image,
         const restoration &o, std::stop_token stop)
{
  _validate (o);
  check_canceled (stop);
  const int scale = o.scale;
  if (image.format ().model != color_model::rgb
      || network.package.task != (scale > 1 ? "upscale" : "denoise"))
    throw std::invalid_argument (_ ("incompatible restoration model"));
  auto net = network.open (scale == 1   ? "model"
                           : scale == 2 ? "model_x2"
                                        : "model_x4");
  const auto b = image.bounds ();
  if (std::max (b.width, b.height) > INT_MAX / scale)
    throw std::length_error (_ ("upscaled image is too large"));
  auto result = image_buffer::allocate (
      { b.x, b.y, b.width * scale, b.height * scale }, image.format ());
  Halide::Runtime::Buffer<int, 1> dark (1);
  if (network.package.shadow_boost)
    _check (dt_hl_ai_shadows_cpu (image.raw (), dark.raw_buffer ()));
  const bool boost = network.package.shadow_boost && dark (0);
  _tiles (
      net, image, result, scale, 3, scale == 1 ? 64 : 16, o.tile, 0, 0,
      [&] (int left, int top, auto *out)
        { _check (dt_hl_ai_pack_cpu (image.raw (), left, top, boost, out)); },
      [&] (int left, int top, auto *, auto *prediction, auto *out)
        {
          _check (dt_hl_ai_unpack_cpu (prediction, image.raw (), left * scale,
                                       top * scale, scale, boost, out));
        },
      stop);
  if (scale == 1 && (o.strength < 1 || o.preserve))
    {
      check_canceled (stop);
      auto recovered = image_buffer::allocate (b, image.format ());
      _check (dt_hl_ai_recover_cpu (image.raw (), result.raw (), o.preserve,
                                    1 - o.strength, recovered.raw ()));
      return recovered;
    }
  return result;
}

image_buffer
restore_bayer (const inference &network, const image_buffer &raw,
               const input_facts &f, std::array<float, 4> gains,
               const restoration &o, std::stop_token stop)
{
  _validate (o);
  check_canceled (stop);
  if (network.package.task != "rawdenoise" || o.scale != 1
      || f.kind () != input_kind::bayer || f.fuji_rotation_pos
      || raw.bounds () != f.active
      || raw.format ()
             != sample_format{ color_model::none, channel_role::sensor }
      || f.active.width < 2 || f.active.height < 2)
    throw std::invalid_argument (_ ("raw denoise requires a Bayer sensor"));
  auto net = network.open ("model_bayer");
  auto out = image_buffer::allocate (f.active, raw.format ());
  int dx = 0, dy = 0;
  for (int i = 0; i < 4; ++i)
    if (f.cfa.at (f.active.x + i % 2, f.active.y + i / 2) == 0)
      {
        dx = i % 2;
        dy = i / 2;
      }
  _tiles (
      net, raw, out, 2, 4, 32, o.tile, dx, dy,
      [&] (int left, int top, auto *input)
        {
          _check (dt_hl_ai_bayer_pack_cpu (raw.raw (), left, top, gains[0],
                                           gains[1], gains[2], input));
        },
      [&] (int left, int top, auto *input, auto *prediction, auto *window)
        {
          _check (dt_hl_ai_bayer_unpack_cpu (
              raw.raw (), input, prediction, left, top, f.cfa.filters (),
              gains[0], gains[1], gains[2], o.strength,
              network.package.match_gain, window));
        },
      stop);
  return out;
}
sample_buffer<std::uint16_t>
restore_codes (const decoded_image &original, const image_buffer &restored)
{
  const auto &f = original.facts;
  const auto &b = f.black;
  auto result
      = sample_buffer<std::uint16_t>::allocate (f.full, restored.format ());
  _check (dt_hl_ai_bayer_codes_cpu (original.raw ().raw (), restored.raw (),
                                    b[0], b[1], b[2], b[3], f.white,
                                    result.raw ()));
  return result;
}
}
