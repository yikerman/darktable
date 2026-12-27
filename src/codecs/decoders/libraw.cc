/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "codecs/decoders/raw.h"
#include "dt_hl_fuji_mosaic_cpu.h"

#include <algorithm>
#include <libraw/libraw.h>
#include <stdexcept>

namespace dt
{
namespace
{
// the camera stream borrows its source. keep both alive through the last
// crop of the returned sensor plane, in destruction order.
struct unpacker
{
  pinned_source input;
  LibRaw camera;
  explicit unpacker (const pinned_source &source) : input (source) {}
};

void
_check (int code)
{
  if (code == LIBRAW_UNSUFFICIENT_MEMORY)
    throw std::bad_alloc ();
  if (code != LIBRAW_SUCCESS)
    throw std::invalid_argument (libraw_strerror (code));
}

void
_mosaic (const libraw_rawdata_t &raw, input_facts &f)
{
  const auto &info = raw.iparams;
  const auto &color = raw.color;
  const auto *black = color.cblack;
  const unsigned rows = black[4], cols = black[5];
  if ((rows == 0) != (cols == 0)
      || (rows && cols > (LIBRAW_CBLACK_SIZE - 6) / rows))
    throw std::invalid_argument ("invalid sensor black levels");

  if (info.filters == 9)
    {
      f.decoder = image_decoder::xtrans;
      auto &sites = f.xtrans.emplace ();
      for (int i = 0; i < 36; ++i)
        sites[i] = info.xtrans_abs[i / 6][i % 6];
      if (!std::all_of (black, black + 3,
                        [black] (auto b) { return b == black[0]; })
          || !std::all_of (black + 6, black + 6 + rows * cols,
                           [black] (auto b) { return b == black[6]; }))
        throw std::invalid_argument ("unsupported X-Trans black pattern");
      f.black.fill (float (color.black) + black[0] + (rows ? black[6] : 0));
      return;
    }
  const bool mono = !info.filters && info.colors == 1;
  if ((!mono
       && (info.filters < 1000 || (info.colors != 3 && info.colors != 4)))
      || rows > 2 || cols > 2)
    throw std::invalid_argument ("unsupported sensor pattern");
  if (mono)
    f.decoder = image_decoder::monochrome;
  if (info.colors == 4)
    f.fourth.emplace ();
  // LibRaw indexes the CFA and repeating black levels from the visible
  // origin. retain the distinct second-green black level before merging sites.
  const int left = f.fuji_rotation_pos ? 0 : raw.sizes.left_margin;
  const int top = f.fuji_rotation_pos ? 0 : raw.sizes.top_margin;
  for (int i = 0; i < 4; ++i)
    {
      const auto x = (i ^ left) & 1;
      const auto y = ((i >> 1) ^ top) & 1;
      const auto c = (info.filters >> (2 * (y * 2 + x))) & 3;
      f.cfa.sites[i] = c == 3 && !f.fourth ? 1 : c;
      f.black[i] = float (color.black) + black[c]
                   + (rows ? black[6 + (y % rows) * cols + x % cols] : 0);
    }
}
}

decoded_image
decode_libraw (const decode_context &ctx, input_facts f)
{
  auto owner = std::make_shared<unpacker> (ctx.source);
  auto &camera = owner->camera;
  camera.imgdata.rawparams.options &= ~LIBRAW_RAWOPTIONS_CONVERTFLOAT_TO_INT;
  _check (camera.open_buffer (ctx.bytes ().data (), ctx.bytes ().size ()));
  const auto &size = camera.imgdata.sizes;
  const auto pitch = std::max<std::size_t> (
      size.raw_pitch, size.raw_width * sizeof (std::uint16_t));
  const auto reserved = pitch * size.raw_height;
  if (ctx.admit)
    ctx.admit (reserved);
  _check (camera.unpack ());

  const auto &raw = camera.imgdata.rawdata;
  const auto &s = raw.sizes;
  const bool linear = !raw.iparams.filters && raw.iparams.colors == 3
                      && (raw.color3_image || raw.color4_image
                          || raw.float3_image || raw.float4_image);
  f.floating_raw = raw.float_image || raw.float3_image || raw.float4_image;
  const auto width = f.floating_raw ? sizeof (float) : sizeof (std::uint16_t);
  if ((!linear && !raw.raw_image && !raw.float_image) || s.raw_pitch % width)
    throw std::invalid_argument ("unsupported sensor samples");
  const auto bytes = std::size_t (s.raw_pitch) * s.raw_height;
  if (ctx.admit && bytes > reserved)
    ctx.admit (bytes - reserved);
  f.backend = raw_backend::libraw;
  f.make = raw.iparams.make;
  f.model = raw.iparams.model;
  f.full = { 0, 0, s.raw_width, s.raw_height };
  f.active = { s.left_margin, s.top_margin, s.width, s.height };
  const auto &crop = s.raw_inset_crops[0];
  if ((raw.iparams.filters == 9 || raw.iparams.dng_version) && crop.cwidth
      && crop.cheight && crop.cleft + crop.cwidth <= s.raw_width
      && crop.ctop + crop.cheight <= s.raw_height)
    f.active = { crop.cleft, crop.ctop, crop.cwidth, crop.cheight };
  const auto &color = raw.color;
  f.white = color.linear_max[0] > 0 ? color.linear_max[0] : color.maximum;
  const int fuji_width = camera.is_fuji_rotated ();
  if (fuji_width)
    {
      if (!raw.raw_image || fuji_width < 4)
        throw std::invalid_argument ("invalid SuperCCD sensor");
      f.fuji_rotation_pos = fuji_width - 1;
    }
  if (linear)
    {
      f.decoder = image_decoder::linear_raw;
      for (int c = 0; c < 3; ++c)
        f.black[c] = float (color.black) + color.cblack[c];
      set_linear_black (f);
    }
  else
    _mosaic (raw, f);

  if (f.decoder != image_decoder::monochrome)
    {
      auto &neutral = f.as_shot_neutral.emplace ();
      for (int i = 0; i < 3; ++i)
        neutral[i] = color.cam_mul[1] / color.cam_mul[i];
      if (f.fourth)
        f.fourth->neutral = color.cam_mul[1] / color.cam_mul[3];
      auto &matrix = f.xyz_to_camera.emplace ();
      const auto copy = [&] (const auto &m)
        {
          for (int i = 0; i < 9; ++i)
            matrix[i] = m[i / 3][i % 3];
          if (f.fourth)
            std::ranges::copy (m[3], f.fourth->xyz.begin ());
        };
      copy (color.cam_xyz);
      if (std::ranges::all_of (matrix, [] (auto v) { return v == 0; }))
        for (const auto &slot : color.dng_color)
          if (slot.illuminant == 21)
            {
              copy (slot.colormatrix);
              break;
            }
    }

  if (linear)
    {
      if (ctx.admit)
        ctx.admit (std::size_t (s.raw_width) * s.raw_height * 4
                   * sizeof (float));
      const auto convert = [&]<typename T, std::size_t N> (T (*samples)[N])
        {
          return unpack_samples<T> (
              f.full, { &samples[0][0], bytes / sizeof (T) }, N, 1.f,
              { .row_stride = int (s.raw_pitch / sizeof (T)),
                .padding = N == 4 });
        };
      auto pixels = raw.color3_image   ? convert (raw.color3_image)
                    : raw.color4_image ? convert (raw.color4_image)
                    : raw.float3_image ? convert (raw.float3_image)
                                       : convert (raw.float4_image);
      return { ctx.source.id (), std::move (f), std::move (pixels) };
    }
  const auto borrow = [&]<typename T> (T *start)
    {
      return sample_buffer<T>::borrow (
          std::shared_ptr<T[]> (owner, start), bytes / sizeof (T),
          int (s.raw_pitch / sizeof (T)), f.full,
          { color_model::none, channel_role::sensor });
    };
  if (raw.float_image)
    {
      auto plane = borrow (raw.float_image);
      return { ctx.source.id (), std::move (f), std::move (plane) };
    }

  auto plane = borrow (raw.raw_image);
  if (fuji_width)
    {
      // LibRaw reports sizes after raw2image, but unpack still has packed rows
      const bool rows
          = camera.get_internal_data_pointer ()->unpacker_data.fuji_layout;
      const pixel_rect area{ s.left_margin, s.top_margin,
                             rows ? fuji_width : 2 * fuji_width,
                             (s.width - fuji_width) * (rows ? 2 : 1) };
      const auto input = plane.crop (area);
      f.full = f.active = { 0, 0, s.width, s.height };
      if (ctx.admit)
        ctx.admit (std::size_t (s.width) * s.height * sizeof (std::uint16_t));
      plane = sample_buffer<std::uint16_t>::allocate (f.full, input.format ());
      if (dt_hl_fuji_mosaic_cpu (input.raw (), rows, f.fuji_rotation_pos,
                                 plane.raw ()))
        throw std::runtime_error ("SuperCCD decoding failed");
    }
  return { ctx.source.id (), std::move (f), std::move (plane) };
}
}
