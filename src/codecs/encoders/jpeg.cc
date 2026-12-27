/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "codecs/encoders/encoder.h"
#include "codecs/encoders/stream.h"

#include <csetjmp>
#include <glib/gi18n.h>
#include <jpeglib.h>

namespace dt
{
using namespace std::string_view_literals;
static constexpr auto _xmp_header = "http://ns.adobe.com/xap/1.0/\0"sv;
static constexpr auto _iptc_header = "Photoshop 3.0\0"
                                     "8BIM\x04\x04\0\0"sv;

struct jpeg_markers
{
  std::string exif, xmp, iptc;
};

static jpeg_markers
_metadata (const metadata_packets &packets)
{
  jpeg_markers result;
  if (!packets.xmp.empty ())
    result.xmp = std::string (_xmp_header) + packets.xmp;
  result.exif = packets.exif_app1 ();
  if (!packets.iptc.empty ())
    {
      // Photoshop resource 0x0404 excludes even padding from its IIM size
      result.iptc = _iptc_header;
      for (int shift : { 24, 16, 8, 0 })
        result.iptc += char (packets.iptc.size () >> shift);
      result.iptc.append_range (packets.iptc);
      if (packets.iptc.size () % 2)
        result.iptc += '\0';
    }
  return result;
}

static void
_validate (const encoding_job &job)
{
  const auto &o = job.output;
  const auto &r = job.region;
  const auto &target = job.delivery;
  const auto quality = o.quality.value_or (95);
  if ((target.model != color_model::rgb && target.model != color_model::xyz)
      || job.depth != precision::u8
      || dt_colorspaces_hdr_transfer (target.settings.type) || !o.discard_alpha
      || o.mask_name || o.compression || quality < 1 || quality > 100
      || r.width > JPEG_MAX_DIMENSION || r.height > JPEG_MAX_DIMENSION)
    throw std::invalid_argument ("unsupported JPEG output");
  const auto &packets = job.packets;
  if (packets.exif.size () > 65533 - 6
      || packets.xmp.size () > 65533 - _xmp_header.size ()
      || packets.iptc.size () + packets.iptc.size () % 2
             > 65533 - _iptc_header.size () - 4)
    throw std::invalid_argument (_ ("metadata too large for a JPEG marker"));
  // each ICC APP2 marker needs the 12-byte identifier and two sequence bytes
  if (target.profile && target.profile->bytes ().size () > 255 * (65533 - 14))
    throw std::invalid_argument ("ICC profile too large for JPEG");
}

struct jpeg_error
{
  jpeg_error_mgr base;
  std::jmp_buf jump;
};

static void
_write (int fd, const encoded_image &image, const image_buffer *,
        const encoding_job &job, std::stop_token stop)
{
  const auto &output = job.output;
  const auto &pixels = std::get<sample_buffer<std::uint8_t>> (image.pixels);
  const auto bounds = pixels.bounds ();
  const auto metadata = _metadata (job.packets);
  const auto stream = encoder_stream (fd);
  jpeg_error error{};
  const auto destroy = [] (jpeg_compress_struct *p)
    {
      jpeg_destroy_compress (p);
      delete p;
    };
  std::unique_ptr<jpeg_compress_struct, decltype (destroy)> writer (
      new jpeg_compress_struct{}, destroy);
  auto *p = writer.get ();
  p->err = jpeg_std_error (&error.base);
  error.base.error_exit = [] (j_common_ptr c)
    { std::longjmp (reinterpret_cast<jpeg_error *> (c->err)->jump, 1); };
  if (setjmp (error.jump))
    throw std::runtime_error ("JPEG encoding failed");

  jpeg_create_compress (p);
  jpeg_stdio_dest (p, stream.get ());
  p->image_width = bounds.width;
  p->image_height = bounds.height;
  p->input_components = 4;
  p->in_color_space = JCS_EXT_RGBA;
  jpeg_set_defaults (p);
  const auto quality = output.quality.value_or (95);
  jpeg_set_quality (p, quality, TRUE);
  const auto sampling = output.sampling;
  p->comp_info[0].h_samp_factor = sampling == jpeg_sampling::automatic
                                      ? (quality <= 92 ? 2 : 1)
                                  : sampling == jpeg_sampling::yuv420
                                          || sampling == jpeg_sampling::yuv422
                                      ? 2
                                      : 1;
  p->comp_info[0].v_samp_factor = sampling == jpeg_sampling::automatic
                                      ? (quality <= 90 ? 2 : 1)
                                  : sampling == jpeg_sampling::yuv420
                                          || sampling == jpeg_sampling::yuv440
                                      ? 2
                                      : 1;
  if (output.selected_metadata && output.selected_metadata->resolution)
    {
      p->density_unit = 1;
      p->X_density = p->Y_density = *output.selected_metadata->resolution;
    }
  p->optimize_coding = TRUE;
  jpeg_start_compress (p, TRUE);
  const auto profile = image.icc->bytes ();
  jpeg_write_icc_profile (p, profile.data (), profile.size ());
  const auto marker = [&] (int id, const std::string &bytes)
    {
      if (!bytes.empty ())
        jpeg_write_marker (p, JPEG_APP0 + id,
                           reinterpret_cast<const JOCTET *> (bytes.data ()),
                           bytes.size ());
    };
  marker (1, metadata.exif);
  marker (1, metadata.xmp);
  marker (13, metadata.iptc);

  while (p->next_scanline < p->image_height)
    {
      check_canceled (stop);
      auto *row = pixels.raw ()->host
                  + std::size_t (p->next_scanline) * pixels.row_stride ();
      if (jpeg_write_scanlines (p, &row, 1) != 1)
        throw std::runtime_error ("cannot write JPEG row");
    }
  jpeg_finish_compress (p);
  if (fflush (stream.get ()))
    throw std::system_error (errno, std::generic_category ());
}

extern const encoder jpeg_encoder{
  _validate, _write, { .xmp = true, .exif = true, .iptc = true }
};
}
