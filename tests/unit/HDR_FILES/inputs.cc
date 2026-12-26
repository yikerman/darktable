/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "codecs/decoders/decoder.h"
#include "codecs/input.h"
#include "runtime/photo.h"
#include "tests/unit/support/edits.h"
#include "tests/unit/support/profile.h"

#ifdef DT_READ_AVIF
#include <avif/avif.h>
#endif
#ifdef DT_READ_HEIF
#include <libheif/heif.h>
#endif
#ifdef DT_READ_JXL
#include <jxl/encode_cxx.h>
#include <lcms2.h>
#endif
#ifdef DT_READ_EXR
#include <Imath/half.h>
#include <OpenEXR/ImfChannelList.h>
#include <OpenEXR/ImfFrameBuffer.h>
#include <OpenEXR/ImfOpaqueAttribute.h>
#include <OpenEXR/ImfOutputFile.h>
#include <OpenEXR/ImfStandardAttributes.h>
#endif

#include <bit>
#include <cmath>
#include <cstring>
#include <source_location>

using namespace dt;
using bytes = std::vector<std::uint8_t>;

static void
_require (bool value,
          std::source_location where = std::source_location::current ())
{
  if (!value)
    throw std::runtime_error ("HDR file check failed on line "
                              + std::to_string (where.line ()));
}

template <class F>
static bool
_fails (F run)
{
  try
    {
      run ();
    }
  catch (const std::exception &)
    {
      return true;
    }
  return false;
}

[[maybe_unused]] static bool
_near (float value, float expected, float tolerance = .0001f)
{
  return std::abs (value - expected) < tolerance;
}

// IFD0 includes camera make, model and an orientation that differs from the
// container
[[maybe_unused]] static constexpr std::uint8_t exif[]{
  'I', 'I', 42,  0, 8, 0,  0, 0, 3, 0, 15, 1, 2, 0,   3,   0, 0,
  0,   'A', 'c', 0, 0, 16, 1, 2, 0, 3, 0,  0, 0, 'Q', '1', 0, 0,
  18,  1,   3,   0, 1, 0,  0, 0, 3, 0, 0,  0, 0, 0,   0,   0
};

[[maybe_unused]] static decoded_image
_decode (const pinned_source &source, image_decoder codec,
         dt_colorspaces_color_profile_type_t working)
{
  const auto decoded = decode_source (source, decode_quality::full, working);
  _require (decoded.source == source.id () && decoded.facts.decoder == codec);
  _require (decoded.facts.make == "Ac" && decoded.facts.model == "Q1");
  _require (_fails (
      [&] { decode_source (source, decode_quality::camera_preview); }));
  _require (_fails (
      [&]
        {
          decode_source (pinned_source (
              source.bytes ().first (source.bytes ().size () / 2)));
        }));
  bool charged = false;
  _require (_fails (
                [&]
                  {
                    decode_source (source, decode_quality::full, working,
                                   [&] (std::size_t n)
                                     {
                                       charged = n > 0;
                                       throw std::bad_alloc ();
                                     });
                  })
            && charged);
  revision_resources resources;
  resources.originals.emplace (source.id (), source);
  const auto full = decoded.rgb ().bounds ();
  const pixel_rect corner{ full.width - 1, full.height - 1, 1, 1 };
  auto request
      = capture_request (initial_edit (decoded), resources, { corner });
  const auto cold
      = decode_source (request->original (), decode_quality::full, working);
  auto evaluated = evaluate_photo (request, cold);
  _require (evaluated.pixels.bounds () == corner
            && std::isfinite (evaluated.pixels (corner.x, corner.y, 0)));
  return decoded;
}

#ifdef DT_READ_AVIF
static pinned_source
_avif (bool icc, avifTransferCharacteristics transfer
                 = AVIF_TRANSFER_CHARACTERISTICS_SMPTE2084)
{
  auto check = [] (avifResult r)
    {
      if (r != AVIF_RESULT_OK)
        throw std::runtime_error (avifResultToString (r));
    };
  const std::unique_ptr<avifImage, decltype (&avifImageDestroy)> frame (
      avifImageCreate (4, 2, 10, AVIF_PIXEL_FORMAT_YUV444), avifImageDestroy);
  frame->colorPrimaries = AVIF_COLOR_PRIMARIES_BT2020;
  frame->transferCharacteristics = transfer;
  frame->matrixCoefficients = AVIF_MATRIX_COEFFICIENTS_IDENTITY;
  frame->yuvRange = AVIF_RANGE_FULL;
  if (icc)
    {
      const auto profile = linear_icc (DT_COLORSPACE_LIN_REC709);
      check (avifImageSetProfileICC (frame.get (), profile.bytes ().data (),
                                     profile.bytes ().size ()));
    }
  check (avifImageSetMetadataExif (frame.get (), exif, sizeof (exif)));
  frame->transformFlags = AVIF_TRANSFORM_IROT | AVIF_TRANSFORM_CLAP;
  frame->irot.angle = 3;
  const avifCropRect crop{ 1, 0, 3, 2 };
  avifDiagnostics diagnostics{};
  _require (avifCleanApertureBoxFromCropRect (&frame->clap, &crop, 4, 2,
                                              &diagnostics));
  check (avifImageAllocatePlanes (frame.get (), AVIF_PLANES_ALL));
  constexpr std::uint16_t values[]{ 0, 512, 0, 1023, 0, 1023, 0, 512 };
  for (auto *plane : frame->yuvPlanes)
    std::memcpy (plane, values, sizeof (values));
  std::memcpy (frame->alphaPlane, values, sizeof (values));
  const std::unique_ptr<avifEncoder, decltype (&avifEncoderDestroy)> writer (
      avifEncoderCreate (), avifEncoderDestroy);
  writer->speed = AVIF_SPEED_FASTEST;
  writer->quality = writer->qualityAlpha = AVIF_QUALITY_LOSSLESS;
  avifRWData output{};
  const std::unique_ptr<avifRWData, decltype (&avifRWDataFree)> release (
      &output, avifRWDataFree);
  check (avifEncoderWrite (writer.get (), frame.get (), &output));
  return pinned_source ({ output.data, output.size });
}
#endif

#ifdef DT_READ_HEIF
static pinned_source
_heif (const std::filesystem::path &path, bool wide)
{
  auto check = [] (heif_error r)
    {
      if (r.code != heif_error_Ok)
        throw std::runtime_error (r.message);
    };
  const std::unique_ptr<heif_context, decltype (&heif_context_free)> context (
      heif_context_alloc (), heif_context_free);
  heif_encoder *raw = nullptr;
  check (heif_context_get_encoder_for_format (
      context.get (), heif_compression_uncompressed, &raw));
  const std::unique_ptr<heif_encoder, decltype (&heif_encoder_release)>
      encoder (raw, heif_encoder_release);
  heif_image *image = nullptr;
  const auto chroma = !wide ? heif_chroma_interleaved_RGBA
                      : std::endian::native == std::endian::little
                          ? heif_chroma_interleaved_RRGGBBAA_LE
                          : heif_chroma_interleaved_RRGGBBAA_BE;
  check (heif_image_create (3, 2, heif_colorspace_RGB, chroma, &image));
  const std::unique_ptr<heif_image, decltype (&heif_image_release)> frame (
      image, heif_image_release);
  check (heif_image_add_plane (image, heif_channel_interleaved, 3, 2,
                               wide ? 16 : 8));
  std::size_t stride = 0;
  auto *p = heif_image_get_plane2 (image, heif_channel_interleaved, &stride);
  constexpr std::uint8_t narrow[]{ 255, 255, 255, 255, 128, 0,
                                   0,   64,  0,   0,   0,   0 };
  constexpr std::uint16_t deep[]{ 65535, 65535, 65535, 65535, 12345, 0,
                                  0,     45678, 0,     0,     0,     0 };
  auto store = [&] (const auto &row)
    {
      std::memcpy (p, row, sizeof (row));
      std::memcpy (p + stride, row, sizeof (row));
    };
  if (wide)
    store (deep);
  else
    store (narrow);
  heif_color_profile_nclx color{};
  color.version = 1;
  check (heif_nclx_color_profile_set_color_primaries (&color, 9));
  check (heif_nclx_color_profile_set_transfer_characteristics (&color, 18));
  check (heif_nclx_color_profile_set_matrix_coefficients (&color, 0));
  color.full_range_flag = 1;
  check (heif_image_set_nclx_color_profile (image, &color));
  if (wide)
    {
      const auto profile = linear_icc (DT_COLORSPACE_LIN_REC709);
      check (heif_image_set_raw_color_profile (
          image, "prof", profile.bytes ().data (), profile.bytes ().size ()));
    }
  const std::unique_ptr<heif_encoding_options,
                        decltype (&heif_encoding_options_free)>
      options (heif_encoding_options_alloc (), heif_encoding_options_free);
  options->output_nclx_profile = &color;
  options->save_two_colr_boxes_when_ICC_and_nclx_available = true;
  options->macOS_compatibility_workaround_no_nclx_profile = false;
  options->image_orientation
      = heif_orientation_rotate_90_cw_then_flip_horizontally;
  heif_image_handle *handle = nullptr;
  check (heif_context_encode_image (context.get (), image, raw, options.get (),
                                    &handle));
  const std::unique_ptr<heif_image_handle,
                        decltype (&heif_image_handle_release)>
      owner (handle, heif_image_handle_release);
  check (heif_context_add_exif_metadata (context.get (), handle, exif,
                                         sizeof (exif)));
  check (heif_context_write_to_file (context.get (), path.c_str ()));
  return pinned_source::read (path).value ();
}
#endif

#ifdef DT_READ_JXL
static pinned_asset
_asymmetric_icc ()
{
  const std::unique_ptr<void, decltype (&cmsCloseProfile)> profile (
      cmsCreate_sRGBProfile (), cmsCloseProfile);
  const std::unique_ptr<cmsToneCurve, decltype (&cmsFreeToneCurve)> curve (
      cmsBuildGamma (nullptr, 3), cmsFreeToneCurve);
  _require (cmsWriteTag (profile.get (), cmsSigBlueTRCTag, curve.get ()));
  cmsUInt32Number size = 0;
  _require (cmsSaveProfileToMem (profile.get (), nullptr, &size));
  bytes data (size);
  _require (cmsSaveProfileToMem (profile.get (), data.data (), &size));
  return pinned_asset (data);
}

static pinned_source
_jxl (std::optional<pinned_asset> profile, bool lossless = true)
{
  auto check = [] (JxlEncoderStatus r) { _require (r == JXL_ENC_SUCCESS); };
  const auto writer = JxlEncoderMake (nullptr);
  auto *enc = writer.get ();
  JxlBasicInfo info;
  JxlEncoderInitBasicInfo (&info);
  info.xsize = 3;
  info.ysize = 1;
  info.num_extra_channels = 1;
  info.alpha_bits = info.bits_per_sample = 16;
  info.uses_original_profile = lossless;
  info.orientation = JXL_ORIENT_ROTATE_90_CCW;
  check (JxlEncoderSetBasicInfo (enc, &info));
  if (profile)
    check (JxlEncoderSetICCProfile (enc, profile->bytes ().data (),
                                    profile->bytes ().size ()));
  else
    {
      JxlColorEncoding color;
      JxlColorEncodingSetToSRGB (&color, JXL_FALSE);
      color.primaries = JXL_PRIMARIES_P3;
      color.transfer_function = JXL_TRANSFER_FUNCTION_HLG;
      check (JxlEncoderSetColorEncoding (enc, &color));
    }
  check (JxlEncoderUseBoxes (enc));
  bytes box (4);
  box.insert (box.end (), std::begin (exif), std::end (exif));
  box.resize (5000);
  check (JxlEncoderAddBox (enc, "Exif", box.data (), box.size (), JXL_TRUE));
  auto *settings = JxlEncoderFrameSettingsCreate (enc, nullptr);
  if (lossless)
    check (JxlEncoderSetFrameLossless (settings, JXL_TRUE));
  else
    check (JxlEncoderSetFrameDistance (settings, .1f));
  const JxlPixelFormat format{ 4, JXL_TYPE_UINT16, JXL_NATIVE_ENDIAN, 0 };
  constexpr std::uint16_t values[]{ 65535, 65535, 65535, 65535, 32768, 0,
                                    0,     16384, 0,     0,     0,     0 };
  check (JxlEncoderAddImageFrame (settings, &format, values, sizeof (values)));
  JxlEncoderCloseInput (enc);
  bytes data (16384);
  auto *next = data.data ();
  auto size = data.size ();
  check (JxlEncoderProcessOutput (enc, &next, &size));
  return pinned_source ({ data.data (), data.size () - size });
}
#endif

#ifdef DT_READ_EXR
template <typename T>
static pinned_source
_exr (const std::filesystem::path &path)
{
  constexpr bool half = std::is_same_v<T, Imath::half>;
  constexpr auto type = half ? Imf::HALF : Imf::FLOAT;
  const Imath::Box2i area{ { -2, 4 }, { 0, 5 } };
  Imf::Header header (12, 10, area);
  if (half)
    {
      Imf::addCameraMake (header, "Ac");
      Imf::addCameraModel (header, "Q1");
      Imf::addChromaticities (header, Imf::Chromaticities ());
    }
  else
    {
      bytes blob{ sizeof (exif), 0, 0, 0 };
      blob.insert (blob.end (), std::begin (exif), std::end (exif));
      header.insert (
          "exif", Imf::OpaqueAttribute ("blob", blob.size (), blob.data ()));
    }
  const T samples[]{ -.25f, .5f,      1.f, .25f, 0, 0, 0, 0, 1, 2, 3, 1,
                     NAN,   INFINITY, 4,   1,    3, 4, 5, 1, 4, 5, 6, 1 };
  Imf::FrameBuffer frame;
  const char *names[]{ "R", "G", "B", "A" };
  for (int c = 0; c < 4; ++c)
    {
      header.channels ().insert (names[c], Imf::Channel (type));
      frame.insert (names[c], Imf::Slice::Make (type, samples + c, area,
                                                4 * sizeof (T)));
    }
  {
    Imf::OutputFile out (path.c_str (), header);
    out.setFrameBuffer (frame);
    out.writePixels (2);
  }
  return pinned_source::read (path).value ();
}
#endif

int
main ()
{
  cases::profile paths;
#ifdef DT_READ_AVIF
  const auto pq = _decode (_avif (false), image_decoder::avif,
                           DT_COLORSPACE_LIN_REC2020);
  _require (pq.facts.cicp == DT_COLORSPACE_PQ_REC2020
            && !pq.facts.embedded_profile);
  _require (pq.facts.exif_orientation == 6
            && pq.rgb ().bounds () == pixel_rect{ 0, 0, 2, 3 });
  _require (_near (pq.rgb () (0, 0, 0), 10000.f / 203, .002f));
  _require (_near (pq.rgb () (1, 0, 3), 512.f / 1023));
  const auto avif
      = _decode (_avif (true), image_decoder::avif, DT_COLORSPACE_LIN_REC709);
  _require (avif.facts.embedded_profile.value ().id ()
            == linear_icc (DT_COLORSPACE_LIN_REC709).id ());
  _require (_near (avif.rgb () (1, 0, 0), 512.f / 1023));
  const auto unsupported
      = _avif (false, AVIF_TRANSFER_CHARACTERISTICS_SMPTE428);
  _require (_fails ([&] { decode_source (unsupported); }));
  const auto tagged
      = decode_source (_avif (true, AVIF_TRANSFER_CHARACTERISTICS_SMPTE428));
  _require (!tagged.facts.cicp
            && _near (tagged.rgb () (1, 0, 0), 512.f / 1023));
#else
  _require (_fails (
      []
        {
          select_decoder (bytes{ 0, 0, 0, 16, 'f', 't', 'y', 'p', 'a', 'v',
                                 'i', 'f', 0, 0, 0, 0 });
        }));
#endif
#ifdef DT_READ_HEIF
  _require (heif_init (nullptr).code == heif_error_Ok);
  const auto source = _heif (paths.home / "uncompressed.heif", false);
  const auto wide = _heif (paths.home / "wide.heif", true);
  heif_deinit ();
  const auto heif
      = _decode (source, image_decoder::heif, DT_COLORSPACE_LIN_REC2020);
  _require (heif.facts.cicp == DT_COLORSPACE_HLG_REC2020);
  _require (heif.facts.exif_orientation == 5
            && heif.rgb ().bounds () == pixel_rect{ 0, 0, 2, 3 });
  _require (_near (heif.rgb () (0, 0, 0), 1000.f / 203));
  _require (_near (heif.rgb () (0, 1, 3), 64.f / 255));
  const auto deep
      = _decode (wide, image_decoder::heif, DT_COLORSPACE_LIN_REC709);
  _require (deep.facts.embedded_profile.value ().id ()
            == linear_icc (DT_COLORSPACE_LIN_REC709).id ());
  _require (_near (deep.rgb () (1, 1, 0), 12345.f / 65535));
  _require (_near (deep.rgb () (1, 1, 3), 45678.f / 65535));
#else
  _require (_fails (
      []
        {
          select_decoder (bytes{ 0, 0, 0, 16, 'f', 't', 'y', 'p', 'h', 'e',
                                 'i', 'c', 0, 0, 0, 0 });
        }));
#endif
#ifdef DT_READ_JXL
  const auto hlg
      = _decode (_jxl ({}), image_decoder::jxl, DT_COLORSPACE_LIN_REC709);
  _require (hlg.facts.cicp == DT_COLORSPACE_HLG_P3
            && !hlg.facts.embedded_profile);
  _require (hlg.facts.exif_orientation == 8
            && hlg.rgb ().bounds () == pixel_rect{ 0, 0, 1, 3 });
  _require (_near (hlg.rgb () (0, 2, 0), 1000.f / 203, .001f));
  _require (_near (hlg.rgb () (0, 1, 3), 16384.f / 65535));
  const auto jxl = _decode (_jxl (linear_icc (DT_COLORSPACE_LIN_REC709)),
                            image_decoder::jxl, DT_COLORSPACE_LIN_REC709);
  _require (jxl.facts.embedded_profile.value ().id ()
            == linear_icc (DT_COLORSPACE_LIN_REC709).id ());
  _require (_near (jxl.rgb () (0, 1, 0), 32768.f / 65535));
  const auto asymmetric = _asymmetric_icc ();
  const auto xyb = _decode (_jxl (asymmetric, false), image_decoder::jxl,
                            DT_COLORSPACE_LIN_REC709);
  _require (xyb.facts.embedded_profile.value ().id () == asymmetric.id ()
            && !xyb.facts.cicp);
  _require (_near (xyb.rgb () (0, 1, 0), .214f, .01f));
  const auto lossy = _decode (_jxl ({}, false), image_decoder::jxl,
                              DT_COLORSPACE_LIN_REC709);
  _require (lossy.facts.cicp == DT_COLORSPACE_HLG_P3
            && _near (lossy.rgb () (0, 2, 0), 1000.f / 203, .02f));
#else
  _require (_fails ([] { select_decoder (bytes{ 0xff, 0x0a }); }));
#endif
#ifdef DT_READ_EXR
  const auto half = _decode (_exr<Imath::half> (paths.home / "half.exr"),
                             image_decoder::exr, DT_COLORSPACE_LIN_REC709);
  _require (half.facts.embedded_profile
            && half.rgb ().bounds () == pixel_rect{ 0, 0, 3, 2 });
  _require (_near (half.rgb () (0, 0, 0), -1, .001f)
            && _near (half.rgb () (0, 0, 2), 4, .001f));
  _require (half.rgb () (0, 0, 3) == .25f && half.rgb () (1, 0, 0) == 0);
  // the largest half float in place of infinity
  _require (_near (half.rgb () (0, 1, 1), 65504, 100));
  const auto exr = _decode (_exr<float> (paths.home / "float.exr"),
                            image_decoder::exr, DT_COLORSPACE_LIN_REC709);
  _require (exr.facts.exif_orientation == 3 && exr.rgb () (2, 1, 0) == -1
            && exr.rgb () (0, 0, 2) == 6 && exr.rgb () (2, 0, 0) == 0
            && exr.rgb () (2, 0, 1) == 1e9f);
#else
  _require (_fails ([] { select_decoder (bytes{ 0x76, 0x2f, 0x31, 0x01 }); }));
#endif
}
