/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "imageio/encoders/encoder.h"
#include "imageio/encoders/stream.h"

#include <csetjmp>
#include <glib.h>
#include <jpeglib.h>

namespace dt
{
static std::string _metadata(const export_output &output)
{
  if(output.metadata.empty()) return {};
  constexpr char signature[] = "http://ns.adobe.com/xap/1.0/";
  std::string packet(signature, sizeof(signature));
  packet += R"(<x:xmpmeta xmlns:x="adobe:ns:meta/"><rdf:RDF xmlns:rdf="http://www.w3.org/1999/02/22-rdf-syntax-ns#"><rdf:Description rdf:about="" xmlns:dc="http://purl.org/dc/elements/1.1/">)";
  for(const auto &[key, value] : output.metadata)
  {
    const std::string field = key == "artist" ? "creator" : key == "copyright" ? "rights" : key;
    const bool author = key == "artist";
    packet += "<dc:" + field + ">";
    packet += author ? "<rdf:Seq><rdf:li>" : "<rdf:Alt><rdf:li xml:lang=\"x-default\">";
    const std::unique_ptr<char, decltype(&g_free)> escaped(g_markup_escape_text(value.c_str(), value.size()),
                                                            g_free);
    packet += escaped.get();
    packet += author ? "</rdf:li></rdf:Seq>" : "</rdf:li></rdf:Alt>";
    packet += "</dc:" + field + ">";
  }
  packet += "</rdf:Description></rdf:RDF></x:xmpmeta>";
  return packet;
}

static void _validate(const pinned_export &job)
{
  const auto &o = job.output;
  const auto &r = job.request->options.region;
  const auto &target = job.request->delivery;
  const auto quality = o.quality.value_or(95);
  if(target.model != color_model::rgb || job.request->options.depth != precision::u8
     || dt_colorspaces_hdr_transfer(target.settings.type) || !o.discard_alpha || o.mask_name
     || o.compression || quality < 1 || quality > 100 || r.width > JPEG_MAX_DIMENSION
     || r.height > JPEG_MAX_DIMENSION || _metadata(o).size() > 65533)
    throw std::invalid_argument("unsupported JPEG output");
  // each ICC APP2 marker needs the 12-byte identifier and two sequence bytes
  if(target.profile && target.profile->bytes().size() > 255 * (65533 - 14))
    throw std::invalid_argument("ICC profile too large for JPEG");
}

struct jpeg_error
{
  jpeg_error_mgr base;
  std::jmp_buf jump;
};

static void _write(int fd, const encoded_image &image, const image_buffer *,
                   const export_output &output, std::stop_token stop)
{
  const auto &pixels = std::get<sample_buffer<std::uint8_t>>(image.pixels);
  const auto bounds = pixels.bounds();
  const auto metadata = _metadata(output);
  const auto stream = encoder_stream(fd);
  jpeg_error error{};
  const auto destroy = [](jpeg_compress_struct *p) {
    jpeg_destroy_compress(p);
    delete p;
  };
  std::unique_ptr<jpeg_compress_struct, decltype(destroy)> writer(new jpeg_compress_struct{}, destroy);
  auto *p = writer.get();
  p->err = jpeg_std_error(&error.base);
  error.base.error_exit = [](j_common_ptr c) {
    std::longjmp(reinterpret_cast<jpeg_error *>(c->err)->jump, 1);
  };
  if(setjmp(error.jump)) throw std::runtime_error("JPEG encoding failed");

  jpeg_create_compress(p);
  jpeg_stdio_dest(p, stream.get());
  p->image_width = bounds.width;
  p->image_height = bounds.height;
  p->input_components = 4;
  p->in_color_space = JCS_EXT_RGBA;
  jpeg_set_defaults(p);
  const auto quality = output.quality.value_or(95);
  jpeg_set_quality(p, quality, TRUE);
  const auto sampling = output.sampling;
  p->comp_info[0].h_samp_factor = sampling == jpeg_sampling::automatic ? (quality <= 92 ? 2 : 1)
    : sampling == jpeg_sampling::yuv420 || sampling == jpeg_sampling::yuv422 ? 2 : 1;
  p->comp_info[0].v_samp_factor = sampling == jpeg_sampling::automatic ? (quality <= 90 ? 2 : 1)
    : sampling == jpeg_sampling::yuv420 || sampling == jpeg_sampling::yuv440 ? 2 : 1;
  p->optimize_coding = TRUE;
  jpeg_start_compress(p, TRUE);
  const auto profile = image.icc->bytes();
  jpeg_write_icc_profile(p, profile.data(), profile.size());
  if(!metadata.empty())
    jpeg_write_marker(p, JPEG_APP0 + 1, reinterpret_cast<const JOCTET *>(metadata.data()), metadata.size());

  while(p->next_scanline < p->image_height)
  {
    check_canceled(stop);
    auto *row = pixels.raw()->host + std::size_t(p->next_scanline) * pixels.row_stride();
    if(jpeg_write_scanlines(p, &row, 1) != 1) throw std::runtime_error("cannot write JPEG row");
  }
  jpeg_finish_compress(p);
  if(fflush(stream.get())) throw std::system_error(errno, std::generic_category());
}

extern const encoder jpeg_encoder{_validate, _write};
}
