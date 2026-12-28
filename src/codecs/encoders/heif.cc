/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "codecs/encoders/encoder.h"

#include <bit>
#include <climits>
#include <cmath>
#include <cstring>
#include <libheif/heif.h>

namespace dt
{
static void
_check (heif_error result)
{
  if (result.code != heif_error_Ok)
    throw std::runtime_error (result.message);
}

static bool
_available ()
{
  // libheif can be present without a loadable HEVC encoder
  struct library
  {
    bool initialized = heif_init (nullptr).code == heif_error_Ok;
    ~library ()
    {
      if (initialized)
        heif_deinit ();
    }
  };
  static const library runtime;
  return runtime.initialized
         && heif_have_encoder_for_format (heif_compression_HEVC);
}

static void
_validate (const encoding_job &job)
{
  validate_yuv (job);
  if (job.output.compression || job.packets.xmp.size () > INT_MAX
      || job.packets.exif.size () > INT_MAX - 4)
    throw std::invalid_argument (
        "unsupported HEIF metadata size or compression");
}

static void
_write (int fd, const encoded_image &image, std::span<const mask_layer>,
        const encoding_job &job, std::stop_token stop)
{
  const auto &output = job.output;
  const int quality = output.quality.value_or (95);
  const auto sampling = yuv_sampling (output);
  const bool lossless = quality == 100;
  const std::unique_ptr<heif_context, decltype (&heif_context_free)> context (
      heif_context_alloc (), heif_context_free);
  if (!context)
    throw std::bad_alloc ();
  heif_encoder *codec = nullptr;
  _check (heif_context_get_encoder_for_format (context.get (),
                                               heif_compression_HEVC, &codec));
  const std::unique_ptr<heif_encoder, decltype (&heif_encoder_release)>
      encoder (codec, heif_encoder_release);
  const auto chroma = sampling == jpeg_sampling::yuv444   ? "444"
                      : sampling == jpeg_sampling::yuv422 ? "422"
                                                          : "420";
  _check (heif_encoder_set_parameter_string (codec, "chroma", chroma));
  _check (heif_encoder_set_lossless (codec, lossless));
  if (!lossless)
    _check (heif_encoder_set_lossy_quality (codec, quality));

  const auto *pixels
      = std::visit ([] (const auto &p) { return p.raw (); }, image.pixels);
  const int width = pixels->dim[0].extent, height = pixels->dim[1].extent;
  const auto packed = image.depth == precision::u8
                          ? heif_chroma_interleaved_RGBA
                      : std::endian::native == std::endian::little
                          ? heif_chroma_interleaved_RRGGBBAA_LE
                          : heif_chroma_interleaved_RRGGBBAA_BE;
  heif_image *frame = nullptr;
  _check (
      heif_image_create (width, height, heif_colorspace_RGB, packed, &frame));
  const std::unique_ptr<heif_image, decltype (&heif_image_release)> release (
      frame, heif_image_release);
  _check (heif_image_add_plane (frame, heif_channel_interleaved, width, height,
                                sample_bits (image.depth)));
  size_t stride = 0;
  auto *dest
      = heif_image_get_plane2 (frame, heif_channel_interleaved, &stride);
  const size_t row = std::size_t (width) * 4 * pixels->type.bytes ();
  if (!dest || stride < row)
    throw std::runtime_error ("invalid HEIF plane");
  for (int y = 0; y < height; ++y)
    {
      check_canceled (stop);
      std::memcpy (dest + y * stride,
                   pixels->host
                       + std::size_t (y) * pixels->dim[1].stride
                             * pixels->type.bytes (),
                   row);
    }

  const auto tags = yuv_tags (image, lossless);
  heif_color_profile_nclx color{};
  color.version = 1;
  _check (
      heif_nclx_color_profile_set_color_primaries (&color, tags.primaries));
  _check (heif_nclx_color_profile_set_transfer_characteristics (
      &color, tags.transfer));
  _check (
      heif_nclx_color_profile_set_matrix_coefficients (&color, tags.matrix));
  color.full_range_flag = 1;
  _check (heif_image_set_nclx_color_profile (frame, &color));
  if (image.icc)
    {
      const auto bytes = image.icc->bytes ();
      _check (heif_image_set_raw_color_profile (frame, "prof", bytes.data (),
                                                bytes.size ()));
    }
  if (tags.transfer == 16)
    {
      const auto levels = pq_light (image);
      const heif_content_light_level light{
        uint16_t (std::lround (levels.peak)),
        uint16_t (std::lround (levels.average))
      };
      heif_image_set_content_light_level (frame, &light);
    }

  const std::unique_ptr<heif_encoding_options,
                        decltype (&heif_encoding_options_free)>
      options (heif_encoding_options_alloc (), heif_encoding_options_free);
  if (!options)
    throw std::bad_alloc ();
  options->output_nclx_profile = &color;
  options->save_two_colr_boxes_when_ICC_and_nclx_available = true;
  options->macOS_compatibility_workaround_no_nclx_profile = false;
  heif_image_handle *handle = nullptr;
  _check (heif_context_encode_image (context.get (), frame, codec,
                                     options.get (), &handle));
  const std::unique_ptr<heif_image_handle,
                        decltype (&heif_image_handle_release)>
      owner (handle, heif_image_handle_release);
  const auto &exif = job.packets.exif;
  if (!exif.empty ())
    _check (heif_context_add_exif_metadata (context.get (), handle,
                                            exif.data (), exif.size ()));
  const auto &xmp = job.packets.xmp;
  if (!xmp.empty ())
    _check (heif_context_add_XMP_metadata (context.get (), handle, xmp.data (),
                                           xmp.size ()));

  struct stream
  {
    int fd;
    std::stop_token stop;
    std::exception_ptr error;
  } target{ fd, stop, {} };
  heif_writer writer{
    1,
    [] (heif_context *, const void *data, size_t size,
        void *opaque) -> heif_error
      {
        auto &out = *static_cast<stream *> (opaque);
        try
          {
            write_bytes (out.fd, { static_cast<const uint8_t *> (data), size },
                         out.stop);
          }
        catch (...)
          {
            out.error = std::current_exception ();
            return { heif_error_Encoding_error,
                     heif_suberror_Cannot_write_output_data,
                     "HEIF output failed" };
          }
        return { heif_error_Ok, heif_suberror_Unspecified, nullptr };
      }
  };
  const auto result = heif_context_write (context.get (), &writer, &target);
  if (target.error)
    std::rethrow_exception (target.error);
  _check (result);
}

extern const encoder heif_encoder{
  _validate, _write, { .xmp = true, .exif = true }, _available
};
}
