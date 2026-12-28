/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "codecs/decoders/decoder.h"
#include "codecs/render_assets.h"
#include "dt_hl_rasterfile_import_cpu.h"
#include "kernels/blend_fill.h"
#include "kernels/rasterfile_fit.h"
#include "kernels/rasterfile_raw.h"
#include "kernels/rasterfile_rgb.h"
#include "runtime/mask_resize.h"
#include "runtime/operation.h"
#include "settings.h"

namespace dt::ops
{
namespace
{
constexpr sample_format coverage{ color_model::none, channel_role::coverage };

image_buffer
_reduce (const pinned_asset &file, rasterfile_settings::channels mode,
         bool store)
{
  const auto bytes = file.bytes ();
  const bool pfm = !bytes.empty () && bytes.front () == 'P';
  const auto rgb = pfm ? pfm_channels (bytes) : png_channels (bytes);
  constexpr std::array bits{ 7, 1, 2, 4, 3, 5, 6 };
  auto plane = image_buffer::allocate (rgb.bounds (), coverage);
  if (dt_hl_rasterfile_import_cpu (rgb.raw (), bits.at (std::size_t (mode)),
                                   store && pfm, plane.raw ()))
    throw std::runtime_error ("raster mask import failed");
  return plane;
}
}

rasterfile_import
import_rasterfile (pinned_asset file, rasterfile_settings::channels mode,
                   std::string editable_file)
{
  const auto plane = _reduce (file, mode, editable_file.empty ());
  const auto bounds = plane.bounds ();
  auto data
      = editable_file.empty () ? encode_raster (plane) : std::move (file);
  return { { mode, data.id (), bounds.width, bounds.height,
             std::move (editable_file) },
           std::move (data) };
}

image_buffer
rasterfile_plane (const rasterfile_settings &p, const pinned_asset &data)
{
  auto plane
      = p.file.empty () ? decode_raster (data) : _reduce (data, p.mode, false);
  if (plane.bounds () != pixel_rect{ 0, 0, p.width, p.height }
      || plane.grid () != sample_grid{})
    throw std::invalid_argument ("incorrect raster mask dimensions");
  return plane;
}

std::vector<stroke>
rasterfile_paths (const rasterfile_settings &p, const pinned_asset &data)
{
  std::vector<stroke> paths;
  for (auto &outline : masks::trace_coverage (rasterfile_plane (p, data), .6f,
                                              50, 0, .0005f, true))
    paths.push_back (std::move (outline.path));
  return paths;
}

image_buffer
rasterfile_mask (device_chain &chain, const rasterfile_settings &p,
                 const operation_context &context, sample_grid grid)
{
  if (!p.source)
    return invoke_image (chain, context.window, coverage, grid,
                         kernels::blend_fill, 0.f);
  const auto plane = rasterfile_plane (p, context.assets->at (*p.source));
  const auto frame = context.frame.bounds;
  if (plane.bounds () == pixel_rect (frame) && plane.grid () == grid)
    return plane.crop (context.window);
  return invoke_image (chain, context.window, coverage, grid,
                       kernels::rasterfile_fit, plane, frame.width,
                       frame.height, frame.x, frame.y);
}

image_buffer
rasterfile (device_chain &chain, const image_buffer &input,
            const rasterfile_settings &p, const operation_context &context)
{
  if (!context.view && !(context.raster && p.source))
    return input;
  auto mask = rasterfile_mask (chain, p, context, input.grid ());
  if (context.raster && p.source)
    *context.raster = mask;
  if (!context.view)
    return input;
  return invoke_image (chain, input.bounds (), input.format (), input.grid (),
                       input.channels () == 1 ? kernels::rasterfile_raw
                                              : kernels::rasterfile_rgb,
                       input, mask);
}
}
