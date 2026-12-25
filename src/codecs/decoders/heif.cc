/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "codecs/decoders/isobmff.h"

#include <libheif/heif.h>
#include <libheif/heif_properties.h>

#include <bit>
#include <cstring>

namespace dt
{
namespace
{
void
_check (heif_error result)
{
  if (result.code != heif_error_Ok)
    throw std::invalid_argument (result.message);
}

bool
_matches (encoded_bytes bytes)
{
  if (bytes.size () < 12)
    return false;
  const std::string_view mime = heif_get_file_mime_type (bytes.data (), 12);
  return mime == "image/heic" || mime == "image/heif";
}

void
_metadata (heif_image_handle *image, input_facts &facts,
           const decode_admission &admit)
{
  heif_item_id exif;
  if (heif_image_handle_get_list_of_metadata_block_IDs (image, "Exif", &exif,
                                                        1)
      == 1)
    {
      const auto size = heif_image_handle_get_metadata_size (image, exif);
      if (admit)
        admit (size);
      std::vector<std::uint8_t> bytes (size);
      _check (heif_image_handle_get_metadata (image, exif, bytes.data ()));
      read_item_exif (facts, bytes);
    }
  if (const auto size = heif_image_handle_get_raw_color_profile_size (image))
    {
      if (admit)
        admit (2 * size);
      std::vector<std::uint8_t> bytes (size);
      _check (heif_image_handle_get_raw_color_profile (image, bytes.data ()));
      facts.embedded_profile.emplace (bytes);
    }
}

void
_color (heif_image_handle *handle, heif_image *decoded, input_facts &facts)
{
  heif_color_profile_nclx *raw = nullptr;
  auto status = heif_image_handle_get_nclx_color_profile (handle, &raw);
  // a bitstream VUI may be the only source of color information
  if (status.code == heif_error_Color_profile_does_not_exist)
    status = heif_image_get_nclx_color_profile (decoded, &raw);
  if (status.code == heif_error_Color_profile_does_not_exist)
    return;
  _check (status);
  const std::unique_ptr<heif_color_profile_nclx,
                        decltype (&heif_nclx_color_profile_free)>
      profile (raw, heif_nclx_color_profile_free);
  read_nclx (facts, raw->color_primaries, raw->transfer_characteristics);
}

// compose the container's transforms in item order. the shared input
// orientation pass consumes the resulting transform exactly once.
pixel_rect
_transforms (heif_context *context, heif_item_id id, input_facts &facts)
{
  const int n
      = heif_item_get_transformation_properties (context, id, nullptr, 0);
  std::vector<heif_property_id> transforms (n);
  heif_item_get_transformation_properties (context, id, transforms.data (), n);
  auto area = facts.full;
  int turns = 0, mirror = -1;
  for (const auto property : transforms)
    {
      switch (heif_item_get_property_type (context, id, property))
        {
        case heif_item_property_type_transform_rotation:
          {
            const int angle = heif_item_get_property_transform_rotation_ccw (
                context, id, property);
            if (angle < 0)
              throw std::invalid_argument ("invalid HEIF rotation");
            const int q = angle / 90;
            turns = (turns + (mirror == -1 ? q : 4 - q)) % 4;
            break;
          }
        case heif_item_property_type_transform_mirror:
          {
            const int axis = heif_item_get_property_transform_mirror (
                context, id, property);
            if (axis < 0)
              throw std::invalid_argument ("invalid HEIF reflection");
            if (mirror != -1 && mirror != axis)
              turns = (turns + 2) % 4;
            mirror = mirror == -1 ? axis : -1;
            break;
          }
        case heif_item_property_type_transform_crop:
          {
            const grid_map transform (area, item_orientation (turns, mirror));
            const auto bounds = transform.bounds ();
            int left, top, right, bottom;
            heif_item_get_property_transform_crop_borders (
                context, id, property, bounds.width, bounds.height, &left,
                &top, &right, &bottom);
            if (left < 0 || top < 0 || right < 0 || bottom < 0
                || left >= bounds.width - right
                || top >= bounds.height - bottom)
              throw std::invalid_argument ("invalid HEIF clean aperture");
            area = transform
                       .required ({ left, top, bounds.width - right - left,
                                    bounds.height - bottom - top })
                       .value ();
            break;
          }
        default:
          throw std::invalid_argument ("unsupported HEIF transform");
        }
    }
  facts.exif_orientation = item_orientation (turns, mirror);
  facts.full = facts.active = { 0, 0, area.width, area.height };
  return area;
}

template <typename T>
image_buffer
_unpack (heif_image *image, pixel_rect full, pixel_rect area, int bits)
{
  const auto channel = heif_channel_interleaved;
  std::size_t stride;
  const auto *plane = heif_image_get_plane_readonly2 (image, channel, &stride);
  const auto width = heif_image_get_width (image, channel),
             height = heif_image_get_height (image, channel);
  if (!plane || width < area.x + area.width || height < area.y + area.height
      || stride < std::size_t (width) * 4 * sizeof (T) || bits <= 0
      || bits > int (8 * sizeof (T)))
    throw std::invalid_argument ("invalid HEIF sample layout");
  std::vector<T> samples (std::size_t (full.width) * full.height * 4);
  const auto row = std::size_t (full.width) * 4;
  for (int y = 0; y < full.height; ++y)
    std::memcpy (samples.data () + row * y,
                 plane + (area.y + y) * stride + area.x * 4 * sizeof (T),
                 row * sizeof (T));
  return unpack_samples<T> (
      full, samples, 4, 1.f / ((1 << bits) - 1),
      { .premultiplied = bool (heif_image_is_premultiplied_alpha (image)) });
}

decoded_image
_read (const decode_context &ctx)
{
  struct library
  {
    library () { _check (heif_init (nullptr)); }
    ~library () { heif_deinit (); }
  };
  static const library runtime;
  const std::unique_ptr<heif_context, decltype (&heif_context_free)> context (
      heif_context_alloc (), heif_context_free);
  if (!context)
    throw std::bad_alloc ();
  _check (heif_context_read_from_memory_without_copy (
      context.get (), ctx.bytes ().data (), ctx.bytes ().size (), nullptr));
  heif_image_handle *primary = nullptr;
  _check (heif_context_get_primary_image_handle (context.get (), &primary));
  const std::unique_ptr<heif_image_handle,
                        decltype (&heif_image_handle_release)>
      owner (primary, heif_image_handle_release);
  auto facts = ctx.facts (image_decoder::heif,
                          heif_image_handle_get_ispe_width (primary),
                          heif_image_handle_get_ispe_height (primary));
  ctx.admit_rgb (facts.full,
                 std::size_t (facts.full.width) * facts.full.height * 8);
  _metadata (primary, facts, ctx.admit);
  const auto area = _transforms (
      context.get (), heif_image_handle_get_item_id (primary), facts);
  const std::unique_ptr<heif_decoding_options,
                        decltype (&heif_decoding_options_free)>
      options (heif_decoding_options_alloc (), heif_decoding_options_free);
  if (!options)
    throw std::bad_alloc ();
  options->strict_decoding = true;
  options->ignore_transformations = true;
  // without passthrough libheif defaults the output to sRGB, losing HDR
  options->output_image_nclx_profile_passthrough = true;
  const bool wide = heif_image_handle_get_luma_bits_per_pixel (primary) != 8;
  const auto chroma = !wide ? heif_chroma_interleaved_RGBA
                      : std::endian::native == std::endian::little
                          ? heif_chroma_interleaved_RRGGBBAA_LE
                          : heif_chroma_interleaved_RRGGBBAA_BE;
  heif_image *image = nullptr;
  _check (heif_decode_image (primary, &image, heif_colorspace_RGB, chroma,
                             options.get ()));
  const std::unique_ptr<heif_image, decltype (&heif_image_release)> decoded (
      image, heif_image_release);
  _color (primary, image, facts);
  const int bits
      = heif_image_get_bits_per_pixel_range (image, heif_channel_interleaved);
  if (heif_image_get_chroma_format (image) != chroma)
    throw std::invalid_argument ("unsupported HEIF samples");
  auto pixels = wide ? _unpack<std::uint16_t> (image, facts.full, area, bits)
                     : _unpack<std::uint8_t> (image, facts.full, area, bits);
  const auto profile = facts.cicp.value_or (DT_COLORSPACE_SRGB);
  return ctx.finish_rgb (std::move (facts), std::move (pixels), profile);
}
}
extern const decoder heif_decoder{ _matches, _read };
}
