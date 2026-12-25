/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "codecs/encoders/encoder.h"
#include "dt_hl_pq_light_f32_cpu.h"
#include "dt_hl_pq_light_u16_cpu.h"
#include "dt_hl_pq_light_u8_cpu.h"

#include <HalideBuffer.h>
#include <glib.h>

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
      || output.mask_name
      || (depth != precision::u8 && depth != precision::u10
          && depth != precision::u12)
      || quality < 0 || quality > 100 || sampling == jpeg_sampling::yuv440
      || (quality == 100 && sampling != jpeg_sampling::yuv444))
    throw std::invalid_argument (
        "unsupported image depth, quality or chroma sampling");
}

std::string
xmp_packet (const export_output &output)
{
  if (output.metadata.empty ())
    return {};
  std::string packet
      = R"(<x:xmpmeta xmlns:x="adobe:ns:meta/"><rdf:RDF xmlns:rdf="http://www.w3.org/1999/02/22-rdf-syntax-ns#"><rdf:Description rdf:about="" xmlns:dc="http://purl.org/dc/elements/1.1/">)";
  for (const auto &[key, value] : output.metadata)
    {
      const std::string field = key == "artist"      ? "creator"
                                : key == "copyright" ? "rights"
                                                     : key;
      const bool author = key == "artist";
      packet += "<dc:" + field + ">";
      packet += author ? "<rdf:Seq><rdf:li>"
                       : "<rdf:Alt><rdf:li xml:lang=\"x-default\">";
      const std::unique_ptr<char, decltype (&g_free)> escaped (
          g_markup_escape_text (value.c_str (), value.size ()), g_free);
      packet += escaped.get ();
      packet += author ? "</rdf:li></rdf:Seq>" : "</rdf:li></rdf:Alt>";
      packet += "</dc:" + field + ">";
    }
  packet += "</rdf:Description></rdf:RDF></x:xmpmeta>";
  return packet;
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
