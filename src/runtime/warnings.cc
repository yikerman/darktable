/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "dt_hl_raw_warning_cpu.h"
#include "runtime/frame_output.h"
#include "runtime/mosaic.h"
#include "runtime/photo.h"

#include <numeric>

namespace dt
{
render_frame
make_frame (const render_request &request, const evaluated_image &image,
            const decoded_image *original, std::stop_token stop,
            bool check_display)
{
  auto frame = make_frame (request, image, check_display);
  const auto &raw = request.options.raw;
  if (!raw || frame.mask_displayed || image.channel
      || !original->integer_mosaic ()
      || (original->facts.kind () != input_kind::bayer
          && original->facts.kind () != input_kind::xtrans))
    return frame;
  const auto &root = request.closure.root;
  const auto &facts = original->facts;
  const auto sensor = read_sensor (root, facts);
  const auto black = int (
      std::accumulate (sensor.black.begin (), sensor.black.end (), 0.f) / 4.f);
  const int level = int (raw->threshold * (sensor.white - black) + black);
  const mosaic_pattern pattern (facts);
  const edit_projection view (*root, root->stack.front ().id,
                              original_frame (*original), request.options);
  constexpr std::array<std::array<float, 4>, 4> marks{
    { { 1, 0, 0, 1 }, { 0, 1, 0, 1 }, { 0, 0, 1, 1 }, { 0, 0, 0, 1 } }
  };
  const auto colors = warning_palette (*frame.display, marks);
  const auto codes = frame.warnings ? *frame.warnings : encode_frame (frame);
  const auto bounds = codes.bounds ();
  auto output
      = image_buffer::allocate (bounds, codes.format (), codes.grid ());
  // arbitrary lens and perspective mappings need the edit's exact inverse
  // at each sample. bound the coordinate table independently of frame height
  constexpr int rows = 32;
  Halide::Runtime::Buffer<float, 3> positions (bounds.width, rows, 2);
  for (int y = bounds.y; y < bounds.y + bounds.height;)
    {
      check_canceled (stop);
      const auto height = std::min (rows, bounds.y + bounds.height - y);
      positions.set_min (bounds.x, y, 0);
      for (int j = y; j < y + height; ++j)
        for (int x = bounds.x; x < bounds.x + bounds.width; ++x)
          {
            const auto p = view.reverse ({ double (x), double (j) });
            positions (x, j, 0) = float (p.x);
            positions (x, j, 1) = float (p.y);
          }
      auto strip = output.crop ({ bounds.x, y, bounds.width, height });
      if (dt_hl_raw_warning_cpu (
              codes.raw (), positions.raw_buffer (), original->raw ().raw (),
              pattern.filters, pattern.words[0], pattern.words[1],
              pattern.words[2], level, raw->mode, raw->colorscheme,
              colors.raw (), strip.raw ()))
        throw std::runtime_error ("raw warning failed");
      y += height;
    }
  frame.warnings = std::move (output);
  return frame;
}
}
