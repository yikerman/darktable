/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "codecs/encoders/encoder.h"
#include "dt_hl_layer_f16_cpu.h"
#include "dt_hl_layer_f32_cpu.h"
#include "dt_hl_layer_u16_cpu.h"
#include "dt_hl_layer_u8_cpu.h"
#include "dt_hl_pq_light_f32_cpu.h"
#include "dt_hl_pq_light_u16_cpu.h"
#include "dt_hl_pq_light_u8_cpu.h"

#include <HalideBuffer.h>
#include <algorithm>
#include <glib.h>
#include <glib/gi18n.h>
#include <set>
#include <string_view>

namespace dt
{
jpeg_sampling
yuv_sampling (const export_output &output)
{
  if (output.sampling != jpeg_sampling::automatic)
    return output.sampling;
  const int quality = output.quality.value_or (95);
  if (quality > 90)
    return jpeg_sampling::yuv444;
  return quality > 80 ? jpeg_sampling::yuv422 : jpeg_sampling::yuv420;
}

cicp_tags
yuv_tags (const encoded_image &image, bool lossless)
{
  // keep unspecified primaries and transfer for ICC-only encodings.
  // identity coefficients store RGB as GBR without a lossy YUV round trip.
  auto tags = image.cicp.value_or (cicp_tags{ 2, 2 });
  tags.matrix = lossless               ? 0
                : tags.primaries == 9  ? 9
                : tags.primaries == 12 ? 12
                                       : 1;
  return tags;
}

void
validate_yuv (const encoding_job &job)
{
  const auto &output = job.output;
  const auto depth = job.depth;
  const auto quality = output.quality.value_or (95);
  const auto sampling = yuv_sampling (output);
  if (job.delivery.model != color_model::rgb || output.discard_alpha
      || (depth != precision::u8 && depth != precision::u10
          && depth != precision::u12)
      || quality < 0 || quality > 100 || sampling == jpeg_sampling::yuv440
      || (quality == 100 && sampling != jpeg_sampling::yuv444))
    throw std::invalid_argument (
        "unsupported image depth, quality or chroma sampling");
}

metadata_support
supported_metadata (export_format format)
{
  const auto *codec = find_encoder (format);
  return codec ? codec->metadata : metadata_support{};
}

bool
supports_masks (export_format format)
{
  const auto *codec = find_encoder (format);
  return codec && codec->mask_name_limit;
}

static void
_check_name (const encoder &codec, const std::string &name)
{
  if (name.empty () || name.size () > codec.mask_name_limit
      || !g_utf8_validate (name.data (), name.size (), nullptr)
      || std::ranges::any_of (
          name, [] (unsigned char c)
            { return c < 0x20 && c != '\n' && c != '\r' && c != '\t'; }))
    throw std::invalid_argument (_ ("unsupported mask layer name or format"));
}

encoding_job
encoder::prepare (const export_output &output, const bound_target &delivery,
                  pixel_rect region, precision depth) const
{
  encoding_job job{ output, delivery, region, depth, *this };
  if (output.mask_name)
    _check_name (*this, *output.mask_name);
  if (output.selected_metadata || !output.metadata.empty ())
    {
      if (output.selected_metadata && !output.metadata.empty ())
        throw std::invalid_argument (_ ("conflicting metadata selections"));
      if (!metadata.xmp)
        throw std::invalid_argument (
            _ ("format does not support selected metadata"));
      const export_metadata legacy{ .text = output.metadata };
      const auto &selected
          = output.selected_metadata ? *output.selected_metadata : legacy;
      job.packets = encode_metadata (selected, region);
      if (!metadata.exif && !job.packets.exif.empty ())
        throw std::invalid_argument (_ ("format does not support EXIF"));
      if (!metadata.iptc && (selected.iptc || !job.packets.iptc.empty ()))
        throw std::invalid_argument (_ ("format does not support IPTC"));
    }
  validate (job);
  return job;
}

void
encoding_job::write (int fd, const encoded_image &image,
                     std::span<const mask_layer> masks,
                     std::stop_token stop) const
{
  if (output.mask_name
      && (masks.size () != 1 || masks.front ().name != *output.mask_name))
    throw std::invalid_argument (_ ("missing selected mask"));
  const auto [bounds, grid] = std::visit (
      [] (const auto &picture)
        { return std::pair{ picture.bounds (), picture.grid () }; },
      image.pixels);
  std::set<std::string_view> names;
  for (const auto &[name, plane] : masks)
    {
      _check_name (codec, name);
      if (!names.insert (name).second)
        throw std::invalid_argument (_ ("duplicate mask layer name"));
      if (plane.format ().role != channel_role::coverage
          || plane.bounds () != bounds || plane.grid () != grid)
        throw std::invalid_argument (
            _ ("mask does not match the exported image"));
    }
  codec.encode (fd, image, masks, *this, stop);
}

template <typename T>
static sample_buffer<T>
_pack (const image_buffer &source, sample_format format, auto kernel)
{
  auto data
      = sample_buffer<T>::allocate (source.bounds (), format, source.grid ());
  if (kernel (source.raw (), 0, data.raw ()))
    throw std::runtime_error (_ ("layer sample packing failed"));
  return data;
}

coded_pixels
pack_layer (const image_buffer &source, precision depth, sample_format format)
{
  switch (depth)
    {
    case precision::u8:
      return _pack<std::uint8_t> (source, format, dt_hl_layer_u8_cpu);
    case precision::u16:
      return _pack<std::uint16_t> (source, format, dt_hl_layer_u16_cpu);
    case precision::f16:
      return _pack<std::uint16_t> (source, format, dt_hl_layer_f16_cpu);
    case precision::f32:
      if (source.format () == format
          && source.row_stride ()
                 == source.bounds ().width * source.channels ())
        return source;
      return _pack<float> (source, format, dt_hl_layer_f32_cpu);
    default:
      throw std::invalid_argument ("unsupported layer precision");
    }
}

light_levels
pq_light (const encoded_image &image)
{
  float levels[2]{};
  Halide::Runtime::Buffer<float, 1> light (levels, 2);
  const auto maximum = floating_point (image.depth)
                           ? 1.f
                           : float ((1 << sample_bits (image.depth)) - 1);
  const auto measure = image.depth == precision::u8   ? dt_hl_pq_light_u8_cpu
                       : floating_point (image.depth) ? dt_hl_pq_light_f32_cpu
                                                      : dt_hl_pq_light_u16_cpu;
  const int status = std::visit (
      [&] (const auto &pixels)
        { return measure (pixels.raw (), maximum, light.raw_buffer ()); },
      image.pixels);
  if (status)
    throw std::runtime_error ("measuring PQ light failed");
  return { levels[0], levels[1] };
}
}
