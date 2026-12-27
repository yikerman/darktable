/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "codecs/input.h"
#include "session/edited_export.h"
#include "tests/unit/EMBED_METADATA/selection.h"
#include "tests/unit/INPUT/fixtures.h"
#include "tests/unit/support/edits.h"
#include "tests/unit/support/profile.h"

#ifdef DT_TEST_AVIF
#include <avif/avif.h>
#endif
#ifdef DT_TEST_HEIF
#include <libheif/heif.h>
#endif
#ifdef DT_TEST_JXL
#include <jxl/decode_cxx.h>
#endif

#include <cmath>
#include <cstdio>

using namespace dt;
namespace fs = std::filesystem;

static void
_check (bool condition, int line)
{
  if (!condition)
    throw std::runtime_error ("codec check at line " + std::to_string (line));
}

#define CHECK(test) _check ((test), __LINE__)

static bool
_rejected (const pinned_export &job)
{
  try
    {
      validate_export (job);
    }
  catch (const std::invalid_argument &)
    {
      return deliver_file (job).status == file_status::failed
             && !fs::exists (job.output.path);
    }
  return false;
}

[[maybe_unused]] static void
_save (const pinned_export &job)
{
  std::stop_source cancel;
  cancel.request_stop ();
  try
    {
      deliver_file (job, cancel.get_token ());
      CHECK (false);
    }
  catch (const job_canceled &)
    {
    }
  CHECK (!fs::exists (job.output.path));
  const auto result = deliver_file (job);
  if (result.status != file_status::delivered)
    throw std::runtime_error (result.message);
  CHECK (deliver_file (job).status == file_status::skipped);
  CHECK (pinned_source::read (job.output.path)->id () == result.content);
}

#ifdef DT_TEST_AVIF
static void
_avif (const pinned_export &job, int depth, int transfer, bool lossless)
{
  _save (job);
  const std::unique_ptr<avifDecoder, decltype (&avifDecoderDestroy)> reader (
      avifDecoderCreate (), avifDecoderDestroy);
  const std::unique_ptr<avifImage, decltype (&avifImageDestroy)> frame (
      avifImageCreateEmpty (), avifImageDestroy);
  CHECK (avifDecoderReadFile (reader.get (), frame.get (),
                              job.output.path.c_str ())
         == AVIF_RESULT_OK);
  CHECK (frame->width == 5 && frame->height == 3
         && int (frame->depth) == depth);
  CHECK (frame->colorPrimaries == 9
         && frame->transferCharacteristics == transfer
         && frame->yuvRange == AVIF_RANGE_FULL);
  const bool mono = job.output.monochrome;
  CHECK (frame->matrixCoefficients == (lossless && !mono ? 0 : 9));
  CHECK (frame->yuvFormat
         == (mono       ? AVIF_PIXEL_FORMAT_YUV400
             : lossless ? AVIF_PIXEL_FORMAT_YUV444
                        : AVIF_PIXEL_FORMAT_YUV420));
  CHECK (std::string_view (reinterpret_cast<const char *> (frame->xmp.data),
                           frame->xmp.size)
             .find ("snow &amp; sun")
         != std::string_view::npos);
  if (job.output.selected_metadata)
    cases::check_metadata (
        { frame->exif.data, frame->exif.size },
        { reinterpret_cast<const char *> (frame->xmp.data), frame->xmp.size },
        5, 3);
  CHECK (frame->alphaPlane && !frame->alphaPremultiplied);
  if (transfer == 16)
    CHECK (std::abs (int (frame->clli.maxCLL) - 812) < 6
           && frame->clli.maxPALL > 0);
  else
    CHECK (!frame->clli.maxCLL);
  if (transfer == 8 && !mono)
    CHECK (pinned_asset ({ frame->icc.data, frame->icc.size }).id ()
           == linear_icc (DT_COLORSPACE_LIN_REC2020).id ());
  if (!lossless)
    return;
  avifRGBImage rgb;
  avifRGBImageSetDefaults (&rgb, frame.get ());
  std::uint16_t samples[5 * 3 * 4]{};
  rgb.pixels = reinterpret_cast<uint8_t *> (samples);
  rgb.rowBytes = 5 * (depth == 8 ? 4 : 8);
  CHECK (avifImageYUVToRGB (frame.get (), &rgb) == AVIF_RESULT_OK);
  const auto code
      = [&] (int i) { return depth == 8 ? rgb.pixels[i] : samples[i]; };
  CHECK (code (3) == std::lround (.75 * ((1 << depth) - 1)));
  if (transfer == 16)
    CHECK (std::abs (code (4 * 4) - 594) <= 1); // 203 nits, 10-bit PQ
  if (mono)
    CHECK (code (0) == code (1) && code (1) == code (2));
  else if (transfer == 8)
    CHECK (code (0) == 80 && code (1) == 0 && code (2) == 255);
}
#endif

#ifdef DT_TEST_HEIF
static void
_heif (const pinned_export &job)
{
  if (!format_available (export_format::heif))
    {
      CHECK (!heif_have_encoder_for_format (heif_compression_HEVC));
      CHECK (_rejected (job));
      return;
    }
  _save (job);
  const std::unique_ptr<heif_context, decltype (&heif_context_free)> reader (
      heif_context_alloc (), heif_context_free);
  CHECK (heif_context_read_from_file (reader.get (), job.output.path.c_str (),
                                      nullptr)
             .code
         == heif_error_Ok);
  heif_image_handle *raw;
  CHECK (heif_context_get_primary_image_handle (reader.get (), &raw).code
         == heif_error_Ok);
  const std::unique_ptr<heif_image_handle,
                        decltype (&heif_image_handle_release)>
      handle (raw, heif_image_handle_release);
  CHECK (heif_image_handle_get_width (raw) == 5
         && heif_image_handle_get_height (raw) == 3);
  CHECK (heif_image_handle_has_alpha_channel (raw)
         && heif_image_handle_get_luma_bits_per_pixel (raw) == 10);
  heif_color_profile_nclx *profile;
  CHECK (heif_image_handle_get_nclx_color_profile (raw, &profile).code
         == heif_error_Ok);
  CHECK (profile->color_primaries == 9
         && profile->transfer_characteristics == 16
         && profile->full_range_flag);
  heif_nclx_color_profile_free (profile);
  const auto block = [raw] (const char *type)
    {
      heif_item_id id;
      CHECK (
          heif_image_handle_get_list_of_metadata_block_IDs (raw, type, &id, 1)
          == 1);
      std::vector<std::uint8_t> data (
          heif_image_handle_get_metadata_size (raw, id));
      CHECK (heif_image_handle_get_metadata (raw, id, data.data ()).code
             == heif_error_Ok);
      return data;
    };
  const auto exif = block ("Exif");
  const auto xml = block ("mime");
  CHECK (exif.size () > 4 && !exif[0] && !exif[1] && !exif[2] && !exif[3]);
  cases::check_metadata (
      std::span (exif).subspan (4),
      { reinterpret_cast<const char *> (xml.data ()), xml.size () }, 5, 3);
  heif_image *decoded;
  CHECK (heif_decode_image (raw, &decoded, heif_colorspace_RGB,
                            heif_chroma_interleaved_RRGGBBAA_LE, nullptr)
             .code
         == heif_error_Ok);
  std::size_t stride;
  const auto *data = heif_image_get_plane_readonly2 (
      decoded, heif_channel_interleaved, &stride);
  CHECK (data && stride >= 40
         && std::abs (int (reinterpret_cast<const uint16_t *> (data)[3]) - 767)
                < 2);
  heif_image_release (decoded);
}
#endif

#ifdef DT_TEST_JXL
static void
_jxl (const pinned_export &job, int bits, int exponent, int transfer)
{
  _save (job);
  auto decoder = JxlDecoderMake (nullptr);
  auto *d = decoder.get ();
  CHECK (JxlDecoderSubscribeEvents (d, JXL_DEC_BASIC_INFO
                                           | JXL_DEC_COLOR_ENCODING
                                           | JXL_DEC_FULL_IMAGE | JXL_DEC_BOX)
         == JXL_DEC_SUCCESS);
  const auto bytes = pinned_source::read (job.output.path).value ();
  CHECK (JxlDecoderSetInput (d, bytes.bytes ().data (), bytes.bytes ().size ())
         == JXL_DEC_SUCCESS);
  JxlDecoderCloseInput (d);
  std::array<float, 5 * 3 * 4> samples;
  std::vector<std::uint8_t> exif, xmp;
  bool header = false, color = false, decoded = false;
  for (;;)
    {
      const auto status = JxlDecoderProcessInput (d);
      if (status == JXL_DEC_SUCCESS)
        break;
      if (status == JXL_DEC_BASIC_INFO)
        {
          JxlBasicInfo info;
          CHECK (JxlDecoderGetBasicInfo (d, &info) == JXL_DEC_SUCCESS);
          CHECK (info.xsize == 5 && info.ysize == 3
                 && int (info.bits_per_sample) == bits);
          CHECK (int (info.exponent_bits_per_sample) == exponent
                 && info.alpha_bits == info.bits_per_sample);
          CHECK (info.alpha_exponent_bits == info.exponent_bits_per_sample
                 && !info.alpha_premultiplied);
          if (transfer == 16)
            CHECK (std::abs (info.intensity_target - 812) < 5);
          header = true;
        }
      else if (status == JXL_DEC_COLOR_ENCODING)
        {
          JxlColorEncoding info;
          CHECK (JxlDecoderGetColorAsEncodedProfile (
                     d, JXL_COLOR_PROFILE_TARGET_ORIGINAL, &info)
                 == JXL_DEC_SUCCESS);
          CHECK (info.primaries == JXL_PRIMARIES_2100
                 && int (info.transfer_function) == transfer);
          CHECK (info.rendering_intent == JXL_RENDERING_INTENT_RELATIVE);
          color = true;
        }
      else if (status == JXL_DEC_NEED_IMAGE_OUT_BUFFER)
        {
          constexpr JxlPixelFormat format{ 4, JXL_TYPE_FLOAT,
                                           JXL_NATIVE_ENDIAN, 0 };
          CHECK (JxlDecoderSetImageOutBuffer (d, &format, samples.data (),
                                              sizeof (samples))
                 == JXL_DEC_SUCCESS);
        }
      else if (status == JXL_DEC_FULL_IMAGE)
        decoded = true;
      else if (status == JXL_DEC_BOX)
        {
          JxlBoxType name;
          CHECK (JxlDecoderGetBoxType (d, name, JXL_TRUE) == JXL_DEC_SUCCESS);
          JxlDecoderReleaseBoxBuffer (d);
          const std::string_view type (name, 4);
          if (type == "xml " || type == "Exif")
            {
              std::uint64_t size;
              CHECK (JxlDecoderGetBoxSizeContents (d, &size)
                     == JXL_DEC_SUCCESS);
              auto &box = type == "xml " ? xmp : exif;
              box.resize (size);
              CHECK (JxlDecoderSetBoxBuffer (d, box.data (), size)
                     == JXL_DEC_SUCCESS);
            }
        }
      else
        CHECK (false);
    }
  CHECK (header && color && decoded);
  const std::string_view xml (reinterpret_cast<char *> (xmp.data ()),
                              xmp.size ());
  CHECK (xml.contains ("snow &amp; sun"));
  if (job.output.selected_metadata)
    {
      CHECK (exif.size () > 4 && !exif[0] && !exif[1] && !exif[2] && !exif[3]);
      cases::check_metadata (std::span (exif).subspan (4), xml, 5, 3);
    }
  const auto tolerance = exponent ? .00001 : 1. / (1 << bits);
  CHECK (std::abs (samples[3] - .75) <= tolerance);
  if (transfer == 16)
    CHECK (std::abs (samples[16] - .580688881) < .0011);
  if (transfer == 8 && job.output.quality == 100)
    {
      CHECK (std::abs (samples[0] - .3125) <= tolerance);
      if (exponent)
        CHECK (samples[1] == -.25 && samples[2] == 2);
    }
}
#endif

int
main ()
{
  cases::profile profile;
  const auto input = profile.home / "original.tif";
  cases::write_chart (input, 1, true,
                      linear_icc (DT_COLORSPACE_LIN_REC2020).bytes ());
  const auto source = pinned_source::read (input).value ();
  edit image{};
  image.source = source.id ();
  image.working = DT_COLORSPACE_LIN_REC2020;
  const auto root = cases::valid (image);
  revision_resources available;
  available.originals.emplace (source.id (), source);
  auto job = [&] (export_format format, precision depth, const char *name,
                  dt_colorspaces_color_profile_type_t profile_type
                  = DT_COLORSPACE_LIN_REC2020,
                  float peak = 0)
    {
      render_options options{ { 0, 0, 5, 3 } };
      options.depth = depth;
      export_output output{ profile.output / name, format };
      output.quality = 100;
      output.metadata["title"] = "snow & sun";
      if (profile_type == DT_COLORSPACE_PQ_REC2020)
        cases::select_metadata (output);
      return pin_export (
          root, available, options, output,
          bind_target (
              { profile_type, "", DT_INTENT_RELATIVE_COLORIMETRIC, 0, peak }));
    };
  auto png = job (export_format::png, precision::u10, "invalid.png");
  auto tiff = job (export_format::tiff, precision::u12, "invalid.tif");
  png.output.quality.reset ();
  tiff.output.quality.reset ();
  CHECK (_rejected (png) && _rejected (tiff));
  for (auto format : { export_format::avif, export_format::jxl })
    CHECK (_rejected (job (format, precision::u8, "linear-hdr",
                           DT_COLORSPACE_LIN_REC2020, 1000)));
  auto avif = job (export_format::avif, precision::u10, "test.avif",
                   DT_COLORSPACE_PQ_REC2020);
#ifdef DT_TEST_AVIF
  CHECK (format_available (export_format::avif)
         == bool (avifCodecName (AVIF_CODEC_CHOICE_AUTO,
                                 AVIF_CODEC_FLAG_CAN_ENCODE)));
  if (format_available (export_format::avif))
    {
      _avif (avif, 10, 16, true);
      _avif (job (export_format::avif, precision::u8, "linear.avif"), 8, 8,
             true);
      _avif (job (export_format::avif, precision::u12, "hlg.avif",
                  DT_COLORSPACE_HLG_REC2020),
             12, 18, true);
      auto mono = job (export_format::avif, precision::u8, "gray.avif");
      mono.output.monochrome = true;
      _avif (mono, 8, 8, true);
      auto lossy = job (export_format::avif, precision::u8, "lossy.avif");
      lossy.output.quality = 68;
      _avif (lossy, 8, 8, false);
      CHECK (_rejected (
          job (export_format::avif, precision::u16, "invalid.avif")));
      avif.output.path = profile.output / "subsampled.avif";
      avif.output.sampling = jpeg_sampling::yuv420;
      CHECK (_rejected (avif));
    }
#else
  CHECK (!format_available (export_format::avif) && _rejected (avif));
#endif
  auto heif = job (export_format::heif, precision::u10, "test.heic",
                   DT_COLORSPACE_PQ_REC2020);
#ifdef DT_TEST_HEIF
  _heif (heif);
#else
  CHECK (!format_available (export_format::heif) && _rejected (heif));
#endif
  auto jxl = job (export_format::jxl, precision::u10, "test.jxl",
                  DT_COLORSPACE_PQ_REC2020);
#ifdef DT_TEST_JXL
  CHECK (format_available (export_format::jxl));
  _jxl (jxl, 10, 0, 16);
  _jxl (job (export_format::jxl, precision::u12, "hlg.jxl",
             DT_COLORSPACE_HLG_REC2020),
        12, 0, 18);
  _jxl (job (export_format::jxl, precision::u16, "int.jxl"), 16, 0, 8);
  _jxl (job (export_format::jxl, precision::f16, "half.jxl"), 16, 5, 8);
  _jxl (job (export_format::jxl, precision::f32, "float.jxl"), 32, 8, 8);
  auto lossy = job (export_format::jxl, precision::u8, "lossy.jxl");
  lossy.output.quality = 80;
  lossy.output.compression = 4;
  lossy.output.decoding_speed = 1;
  lossy.output.keep_profile = false;
  _jxl (lossy, 8, 0, 8);
  jxl.output.path = profile.output / "wrong.jxl";
  jxl.output.compression = 11;
  CHECK (_rejected (jxl));
#else
  CHECK (!format_available (export_format::jxl) && _rejected (jxl));
#endif
}
