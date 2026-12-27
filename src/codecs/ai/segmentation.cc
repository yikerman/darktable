/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "codecs/ai/segmentation.hpp"
#include "core/work_queue.h"
#include "dt_hl_ai_decode_cpu.h"
#include "dt_hl_ai_encode_cpu.h"

#include <HalideBuffer.h>
#include <algorithm>
#include <cmath>
#include <glib/gi18n.h>

namespace dt::ai
{
image_buffer
segment (const inference &network, const image_buffer &image,
         std::span<const prompt> points, std::stop_token stop)
{
  check_canceled (stop);
  const auto &model = network.package;
  const bool sam = model.arch == "sam" || model.arch == "sam2";
  if (model.task != "mask" || (!sam && model.arch != "segnext")
      || image.format ().model != color_model::rgb || points.empty ())
    throw std::invalid_argument (
        _ ("expected an RGB image, object model and selection points"));
  auto encoder = network.open ("encoder"),
       decoder = network.open ("decoder", true);
  const auto encoded = encoder.outputs (), ports = decoder.inputs ();
  const auto count = encoded.size ();
  if (!count || ports.size () != count + (sam ? 4 : 3)
      || decoder.outputs ().size () < std::size_t (sam ? 2 : 1))
    throw std::invalid_argument (_ ("incompatible object model"));
  const auto &prior = ports[count + 2].shape;
  if (prior.size () != 4 || prior[2] != prior[3] || prior[2] > 8192)
    throw std::invalid_argument (_ ("invalid previous mask dimensions"));
  const int n = model.input_size;
  const int feedback = prior[2] > 0 ? int (prior[2]) : sam ? 256 : n;
  const auto b = image.bounds ();
  const float scale = float (n) / std::max (b.width, b.height);
  tensor input{ { 1, 3, n, n }, std::vector<float> (3 * n * n) };
  Halide::Runtime::Buffer<float, 3> rgb (
      std::get<std::vector<float>> (input.values).data (), n, n, 3);
  if (dt_hl_ai_encode_cpu (image.raw (), scale, sam, rgb.raw_buffer ()))
    throw std::runtime_error (_ ("object preprocessing failed"));
  auto result = encoder.run ({ &input, 1 }, stop);
  std::vector<tensor> args;
  for (std::size_t i = 0; i < count; ++i)
    {
      auto match = std::ranges::find (encoded, ports[i].name, &port::name);
      args.push_back (
          std::move (result[match == encoded.end ()
                                ? i
                                : std::size_t (match - encoded.begin ())]));
    }
  std::vector<float> coords, labels;
  for (auto &p : points)
    {
      if (!std::isfinite (p.point.x) || !std::isfinite (p.point.y))
        throw std::invalid_argument (_ ("invalid object point"));
      coords.push_back (float (p.point.x - b.x) * scale);
      coords.push_back (float (p.point.y - b.y) * scale);
      labels.push_back (p.include ? 1.f : 0.f);
    }
  if (sam)
    {
      coords.insert (coords.end (), { 0, 0 });
      labels.push_back (-1);
    }
  auto k = std::int64_t (labels.size ());
  args.push_back ({ { 1, k, 2 }, std::move (coords) });
  args.push_back ({ { 1, k }, std::move (labels) });
  args.push_back ({ { 1, 1, feedback, feedback },
                    std::vector<float> (feedback * feedback) });
  if (sam)
    args.push_back ({ { 1 }, std::vector{ 0.f } });
  auto predictions = decoder.run (args, stop);
  auto &mask = predictions.front ();
  const auto &shape = mask.shape;
  if (shape.size () != 4 || shape[0] != 1 || shape[1] < 1
      || shape[2] != shape[3] || shape[2] < 1 || shape[2] > 8192)
    throw std::invalid_argument (_ ("invalid object mask dimensions"));
  std::size_t best = 0;
  if (sam)
    {
      const auto &scores
          = std::get<std::vector<float>> (predictions[1].values);
      if (std::ssize (scores) != shape[1])
        throw std::invalid_argument (_ ("invalid object mask scores"));
      best = std::ranges::max_element (scores) - scores.begin ();
    }
  const int width = int (shape[2]);
  auto *values = std::get<std::vector<float>> (mask.values).data ()
                 + best * width * width;
  Halide::Runtime::Buffer<float, 2> plane (values, width, width);
  auto coverage = image_buffer::allocate (
      b, { color_model::none, channel_role::coverage });
  if (dt_hl_ai_decode_cpu (plane.raw_buffer (), scale * width / n, sam,
                           coverage.raw ()))
    throw std::runtime_error (_ ("object mask resizing failed"));
  return coverage;
}
}
