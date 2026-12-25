/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "codecs/decoders/isobmff.h"

#include <cstring>
#include <jxl/decode_cxx.h>

namespace dt
{
namespace
{
bool
_matches (encoded_bytes bytes)
{
  const auto signature = JxlSignatureCheck (bytes.data (), bytes.size ());
  return signature == JXL_SIG_CODESTREAM || signature == JXL_SIG_CONTAINER;
}

void
_check (JxlDecoderStatus result)
{
  if (result != JXL_DEC_SUCCESS)
    throw std::invalid_argument ("invalid JPEG XL stream");
}

pinned_asset
_icc (JxlDecoder *reader, const decode_admission &admit)
{
  constexpr auto original = JXL_COLOR_PROFILE_TARGET_ORIGINAL;
  std::size_t size;
  _check (JxlDecoderGetICCProfileSize (reader, original, &size));
  if (admit)
    admit (2 * size);
  std::vector<std::uint8_t> bytes (size);
  _check (
      JxlDecoderGetColorAsICCProfile (reader, original, bytes.data (), size));
  return pinned_asset (bytes);
}

void
_profile (JxlDecoder *reader, input_facts &facts,
          const decode_admission &admit, bool native,
          std::optional<pinned_asset> &xyb_profile)
{
  JxlColorEncoding color;
  if (JxlDecoderGetColorAsEncodedProfile (
          reader, JXL_COLOR_PROFILE_TARGET_ORIGINAL, &color)
      == JXL_DEC_SUCCESS)
    _check (JxlDecoderSetPreferredColorProfile (reader, &color));
  else if (native)
    {
      facts.embedded_profile = _icc (reader, admit);
      return;
    }
  else
    xyb_profile = _icc (reader, admit);

  // XYB data can differ from the original encoding. apply only the
  // profile of the actual samples and keep the original ICC as metadata.
  _check (JxlDecoderGetColorAsEncodedProfile (
      reader, JXL_COLOR_PROFILE_TARGET_DATA, &color));
  if (color.color_space != JXL_COLOR_SPACE_RGB
      && color.color_space != JXL_COLOR_SPACE_GRAY)
    throw std::invalid_argument ("unsupported JPEG XL color model");
  // generated ICC approximations of PQ and HLG lose the absolute luminance
  // scale
  const int primaries = color.color_space == JXL_COLOR_SPACE_GRAY ? 1
                        : color.primaries == JXL_PRIMARIES_P3
                            ? 12
                            : int (color.primaries);
  if (color.white_point == JXL_WHITE_POINT_D65
      && primaries != JXL_PRIMARIES_CUSTOM
      && color.transfer_function != JXL_TRANSFER_FUNCTION_GAMMA
      && !(primaries == 12
           && color.transfer_function == JXL_TRANSFER_FUNCTION_LINEAR))
    {
      facts.cicp = input_cicp (primaries, color.transfer_function);
      return;
    }
  if (color.color_space != JXL_COLOR_SPACE_RGB
      || (color.transfer_function != JXL_TRANSFER_FUNCTION_GAMMA
          && color.transfer_function != JXL_TRANSFER_FUNCTION_LINEAR))
    throw std::invalid_argument ("unsupported JPEG XL color encoding");
  facts.embedded_profile = input_profile (
      { color.primaries_red_xy[0], color.primaries_red_xy[1],
        color.primaries_green_xy[0], color.primaries_green_xy[1],
        color.primaries_blue_xy[0], color.primaries_blue_xy[1],
        color.white_point_xy[0], color.white_point_xy[1] },
      color.transfer_function == JXL_TRANSFER_FUNCTION_LINEAR
          ? 1
          : 1 / color.gamma);
}

decoded_image
_read (const decode_context &ctx)
{
  const auto decoder = JxlDecoderMake (nullptr);
  auto *reader = decoder.get ();
  if (!reader)
    throw std::bad_alloc ();
  _check (JxlDecoderSubscribeEvents (
      reader, JXL_DEC_BASIC_INFO | JXL_DEC_COLOR_ENCODING | JXL_DEC_FULL_IMAGE
                  | JXL_DEC_BOX | JXL_DEC_BOX_COMPLETE));
  _check (JxlDecoderSetKeepOrientation (reader, JXL_TRUE));
  _check (JxlDecoderSetUnpremultiplyAlpha (reader, JXL_TRUE));
  _check (JxlDecoderSetDecompressBoxes (reader, JXL_TRUE));
  _check (
      JxlDecoderSetInput (reader, ctx.bytes ().data (), ctx.bytes ().size ()));
  JxlDecoderCloseInput (reader);

  input_facts facts{};
  JxlBasicInfo info{};
  std::optional<image_buffer> pixels;
  std::optional<pinned_asset> xyb_profile;
  std::vector<std::uint8_t> exif;
  bool complete = false;
  for (;;)
    switch (JxlDecoderProcessInput (reader))
      {
      case JXL_DEC_BASIC_INFO:
        _check (JxlDecoderGetBasicInfo (reader, &info));
        if (info.have_animation
            || info.num_extra_channels > unsigned (info.alpha_bits != 0))
          throw std::invalid_argument (
              "unsupported JPEG XL animation or extra channels");
        facts = ctx.facts (image_decoder::jxl, info.xsize, info.ysize);
        ctx.admit_rgb (facts.full);
        break;
      case JXL_DEC_COLOR_ENCODING:
        _profile (reader, facts, ctx.admit, info.uses_original_profile,
                  xyb_profile);
        break;
      case JXL_DEC_NEED_IMAGE_OUT_BUFFER:
        {
          const JxlPixelFormat format{ 4, JXL_TYPE_FLOAT, JXL_NATIVE_ENDIAN,
                                       0 };
          pixels = image_buffer::allocate (
              facts.full, { color_model::rgb, channel_role::alpha });
          auto *buffer = pixels->raw ();
          _check (JxlDecoderSetImageOutBuffer (reader, &format, buffer->host,
                                               buffer->size_in_bytes ()));
          break;
        }
      case JXL_DEC_FULL_IMAGE:
        complete = true;
        break;
      case JXL_DEC_BOX:
        {
          JxlBoxType type;
          _check (JxlDecoderGetBoxType (reader, type, JXL_TRUE));
          if (std::memcmp (type, "Exif", 4))
            break;
          exif.clear ();
          [[fallthrough]];
        }
      case JXL_DEC_BOX_NEED_MORE_OUTPUT:
        {
          const auto used = exif.size () - JxlDecoderReleaseBoxBuffer (reader);
          const auto size = exif.empty () ? 4096 : 2 * exif.size ();
          if (size > UINT32_MAX)
            throw std::length_error ("JPEG XL EXIF too large");
          if (ctx.admit)
            ctx.admit (size);
          exif.resize (size);
          _check (JxlDecoderSetBoxBuffer (reader, exif.data () + used,
                                          size - used));
          break;
        }
      case JXL_DEC_BOX_COMPLETE:
        exif.resize (exif.size () - JxlDecoderReleaseBoxBuffer (reader));
        break;
      case JXL_DEC_SUCCESS:
        {
          if (!complete)
            throw std::invalid_argument ("missing JPEG XL image");
          if (!exif.empty ())
            read_item_exif (facts, exif);
          facts.exif_orientation = info.orientation;
          pixels->raw ()->set_host_dirty ();
          const auto profile = facts.cicp.value_or (DT_COLORSPACE_SRGB);
          auto result = ctx.finish_rgb (std::move (facts), std::move (*pixels),
                                        profile);
          if (xyb_profile)
            {
              result.facts.cicp.reset ();
              result.facts.embedded_profile = std::move (xyb_profile);
            }
          return result;
        }
      default:
        throw std::invalid_argument ("invalid JPEG XL stream");
      }
}
}
extern const decoder jxl_decoder{ _matches, _read };
}
