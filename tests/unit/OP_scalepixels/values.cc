/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "codecs/input.h"
#include "ir/edit_codec.h"
#include "ops/crop/settings.h"
#include "ops/exposure/settings.h"
#include "ops/scalepixels/settings.h"
#include "tests/unit/INPUT/fixtures.h"
#include "tests/unit/OP_crop/labels.h"
#include "tests/unit/support/profile.h"

#include <array>
#include <limits>
#include <numbers>

#include <jpeglib.h>

using namespace dt;
using cases::check;
using ops::scalepixels_settings;

static constexpr sample_format _rgb{ color_model::rgb, channel_role::alpha },
    _mask{ color_model::none, channel_role::coverage };

static double
_sinc (double x)
{
  return x == 0 ? 1 : std::sin (std::numbers::pi * x) / (std::numbers::pi * x);
}

static double
_cubic (double x)
{
  const double a = std::abs (x);
  if (a < 1)
    return 1 - 2.5 * a * a + 1.5 * a * a * a;
  return a < 2 ? -.5 * (a - 1) * (a - 2) * (a - 2) : 0;
}

static float
_sample (const image_buffer &image, bool vertical, int x, int y, int c,
         double center, bool coverage, pixel_filter filter)
{
  const int n = vertical ? image.bounds ().height : image.bounds ().width;
  const int start = vertical ? image.bounds ().y : image.bounds ().x;
  if (n == 1)
    return image (x, y, c);
  const int radius = filter == pixel_filter::lanczos3   ? 3
                     : filter == pixel_filter::bilinear ? 1
                                                        : 2;
  const int first = int (std::floor (center)) + 1 - radius;
  double value = 0, sum = 0;
  for (int j = first; j < first + 2 * radius; ++j)
    {
      const auto distance = center - j;
      const auto weight = filter == pixel_filter::bilinear
                              ? 1 - std::abs (distance)
                          : filter == pixel_filter::bicubic
                              ? _cubic (distance)
                              : _sinc (distance) * _sinc (distance / radius);
      int index = std::abs (j) % (2 * n - 2);
      if (index >= n)
        index = 2 * n - 2 - index;
      const auto pixel = vertical ? image (x, start + index, c)
                                  : image (start + index, y, c);
      value += weight * pixel;
      sum += weight;
    }
  return coverage ? float (std::clamp (value / sum, 0., 1.))
                  : float (value / sum);
}

static backend _device;

static image_buffer
_run (const image_buffer &in, const bound_operation &op,
      const operation_frame &frame, output_area window,
      interpolation_filters filters = {})
{
  const auto result = run_operation (in, op,
                                     { .frame = frame,
                                       .window = window,
                                       .working = DT_COLORSPACE_LIN_REC709,
                                       .filters = filters },
                                     _device, memory_budget (16 << 20));
  check (!result.stats.retry_code);
  return result.pixels;
}

static void
_samples (pixel_rect input, float ratio, pixel_rect output,
          interpolation_filters filters = {})
{
  const bool vertical = ratio < 1;
  const double stretch = vertical ? double (output.height) / input.height
                                  : double (output.width) / input.width;
  const auto place = cases::frame_of (input, .5);
  const auto op = present (bind_operation (scalepixels_settings{ ratio }));
  const auto map = op.geometry (place);
  check (map.bounds == tag<space::output> (output));
  const auto landmark = map.forward ({ 31, 17 });
  check (std::abs (landmark.x
                   - (vertical ? 31 : output.x + (31 - input.x) * stretch))
         < 1e-9);
  check (std::abs (landmark.y
                   - (vertical ? output.y + (17 - input.y) * stretch : 17))
         < 1e-9);
  const auto restored = map.reverse (landmark);
  check (std::abs (restored.x - 31) < 1e-9
         && std::abs (restored.y - 17) < 1e-9);

  for (const auto format : { _rgb, _mask })
    {
      auto in = image_buffer::allocate (input, format, { .5, .25, -.25 });
      const bool coverage = format == _mask;
      const auto filter = coverage ? filters.warp : filters.scaling;
      for (int y = input.y; y < input.y + input.height; ++y)
        for (int x = input.x; x < input.x + input.width; ++x)
          {
            const bool patch = ((x - input.x) + (y - input.y) * 3) % 23 < 11;
            in (x, y) = coverage ? float (patch) : patch ? -.5f : 1.5f;
            if (!coverage)
              {
                in (x, y, 1) = patch ? 2.5f : -.125f;
                in (x, y, 2) = .25f;
                in (x, y, 3) = patch ? .2f : .85f;
              }
          }

      const auto whole = _run (in, op, place, map.bounds, filters);
      check (whole.bounds () == output && whole.format () == format
             && whole.grid () == in.grid ());
      if (ratio == 1)
        check (cases::same (whole, in, 0));
      for (int y = output.y; y < output.y + output.height; ++y)
        for (int x = output.x; x < output.x + output.width; ++x)
          {
            const auto coordinate = vertical ? y - output.y : x - output.x;
            const auto x0 = vertical ? x : input.x;
            const auto y0 = vertical ? input.y : y;
            for (int c = 0; c < in.channels (); ++c)
              {
                const auto expected
                    = _sample (in, vertical, x0, y0, c, coordinate / stretch,
                               coverage, filter);
                // compare the pinned approximate Lanczos taps to the exact
                // sinc
                check (std::abs (whole (x, y, c) - expected)
                       <= (filter == pixel_filter::bilinear
                                   || filter == pixel_filter::bicubic
                               ? 3e-5f
                               : .004f));
              }
            if (coverage)
              check (whole (x, y) >= 0 && whole (x, y) <= 1);
          }

      if (filters == interpolation_filters{}
          && input == pixel_rect{ 0, 0, 37, 23 } && ratio == 1.33f)
        {
          // pinned scalepixels.c:149-163, 238-281 with the default filters
          if (coverage)
            check (std::abs (whole (49, 11) - .85736191f) < 2e-6f);
          else
            {
              constexpr std::array expected{ -.26742449f, 2.1947448f, .25f,
                                             .27558705f };
              for (int c = 0; c < in.channels (); ++c)
                check (std::abs (whole (49, 11, c) - expected.at (c)) < 2e-6f);
            }
        }

      for (int y = output.y; y < output.y + output.height; y += 13)
        for (int x = output.x; x < output.x + output.width; x += 17)
          {
            const output_area tile{
              x, y, std::min (17, output.x + output.width - x),
              std::min (13, output.y + output.height - y)
            };
            const auto needed = op.needs (place, tile);
            check (contains (place.bounds, needed));
            const auto part
                = _run (in.crop (needed), op, place, tile, filters);
            check (cases::same (part, whole.crop (tile), 1e-6f));
          }
    }
}

static void
_orientation ()
{
  constexpr pixel_rect bounds{ 0, 0, 17, 13 };
  const auto base_frame = cases::frame_of (bounds);
  const std::array reflected_x{ false, true,  true, false,
                                false, false, true, true };
  const std::array reflected_y{ false, false, true, true,
                                false, true,  true, false };
  for (const auto &[ratio, out] :
       { std::pair{ 1.33f, pixel_rect{ 0, 0, 23, 13 } },
         std::pair{ .5f, pixel_rect{ 0, 0, 17, 26 } } })
    {
      const auto op = present (bind_operation (scalepixels_settings{ ratio }));
      for (const auto format : { _rgb, _mask })
        {
          auto base = image_buffer::allocate (bounds, format);
          for (int y = 0; y < bounds.height; ++y)
            for (int x = 0; x < bounds.width; ++x)
              for (int c = 0; c < base.channels (); ++c)
                base (x, y, c) = ((x * 11 + y * 7 + c) % 29) / 28.f;
          const auto reference
              = _run (base, op, base_frame, tag<space::output> (out));
          for (int i = 0; i < 8; ++i)
            {
              const bool transpose = i >= 4;
              const auto orient = [&] (pixel_rect b, int x, int y)
                {
                  const int u = reflected_x.at (i) ? b.width - 1 - x : x;
                  const int v = reflected_y.at (i) ? b.height - 1 - y : y;
                  return transpose ? std::pair{ v, u } : std::pair{ u, v };
                };
              const auto area = [=] (pixel_rect b)
                {
                  return transpose ? pixel_rect{ 0, 0, b.height, b.width } : b;
                };
              auto in = image_buffer::allocate (area (bounds), format);
              for (int y = 0; y < bounds.height; ++y)
                for (int x = 0; x < bounds.width; ++x)
                  {
                    const auto [u, v] = orient (bounds, x, y);
                    for (int c = 0; c < base.channels (); ++c)
                      in (u, v, c) = base (x, y, c);
                  }
              input_facts facts{};
              facts.exif_orientation = i + 1;
              const operation_frame frame{ tag<space::input> (area (bounds)),
                                           1, &facts };
              const auto change = op.geometry (frame);
              check (change.bounds == tag<space::output> (area (out)));
              const auto result = _run (in, op, frame, change.bounds);
              const auto [sample_x, sample_y] = orient (bounds, 0, 0);
              const auto [target_x, target_y] = orient (out, 0, 0);
              check (change.forward ({ double (sample_x), double (sample_y) })
                     == point_in<space::output>{ double (target_x),
                                                 double (target_y) });
              for (int y = 0; y < out.height; ++y)
                for (int x = 0; x < out.width; ++x)
                  {
                    const auto [u, v] = orient (out, x, y);
                    for (int c = 0; c < base.channels (); ++c)
                      check (std::abs (result (u, v, c) - reference (x, y, c))
                             < 1e-6);
                  }
            }
        }
    }
}

static void
_crop_and_mask ()
{
  const cases::labels photo (37, 23);
  const instance_id first{ 1 }, stretch{ 2 }, crop{ 3 };
  const mask_id selected{ 4 };
  auto image = photo.photo ({ { first, exposure_settings{ 0 } },
                              { stretch, scalepixels_settings{ 1.33f } },
                              { crop, crop_settings{ .08f, 0, .88f, 1 } } });
  image.masks
      = { { selected,
            { first, threshold{ guide::input, channel::red, 814 } } } };
  render_options options{};
  options.plane = selected;
  const auto full = photo.render (image, options);
  check (full.pixels.bounds () == pixel_rect{ 0, 0, 40, 23 });
  auto input = image_buffer::allocate ({ 0, 0, 37, 23 }, _mask);
  for (int y = 0; y < 23; ++y)
    for (int x = 0; x < 37; ++x)
      input (x, y) = cases::label (x, y) >= 814;
  for (int y = 0; y < 23; ++y)
    for (int x = 0; x < 40; ++x)
      check (std::abs ((*full.plane) (x, y)
                       - _sample (input, false, 0, y, 0, (x + 4) * 37. / 50,
                                  true, pixel_filter::bicubic))
             < 2e-5);
  tile_stats stats;
  const auto tile = evaluate_tiled (photo.request (image, options),
                                    photo.image, memory_budget (16 << 20),
                                    { 9, 7, false, &stats, _device });
  check (stats.tiles == 20 && !stats.retry_code);
  const auto whole = evaluate_tiled (photo.request (image, options),
                                     photo.image, memory_budget (16 << 20),
                                     { 40, 23, false, &stats, _device });
  check (stats.tiles == 1 && !stats.retry_code);
  check (cases::same (tile.pixels, whole.pixels, 1e-6f)
         && cases::same (*tile.plane, *whole.plane, 1e-6f));
  check (cases::same (*tile.plane, *full.plane, 1e-6f));
  // the coordinate labels reach 6711, so compare backends in relative units
  for (int y = 0; y < 23; ++y)
    for (int x = 0; x < 40; ++x)
      for (int c = 0; c < 4; ++c)
        {
          const float cpu = full.pixels (x, y, c);
          check (std::abs (tile.pixels (x, y, c) - cpu)
                 <= 1e-6f * std::max (1.f, std::abs (cpu)));
        }
  check (*decode_edit (encode_edit (cases::valid (image))) == image);
}

static void
_jpeg (const cases::profile &paths)
{
  const auto file = paths.output / "rotated.jpg";
  auto *stream = std::fopen (file.c_str (), "wb");
  check (stream != nullptr);
  jpeg_compress_struct writer{};
  jpeg_error_mgr error{};
  writer.err = jpeg_std_error (&error);
  jpeg_create_compress (&writer);
  jpeg_stdio_dest (&writer, stream);
  writer.image_width = 39;
  writer.image_height = 27;
  writer.input_components = 1;
  writer.in_color_space = JCS_GRAYSCALE;
  jpeg_set_defaults (&writer);
  jpeg_start_compress (&writer, TRUE);
  // TIFF EXIF IFD0, one SHORT orientation tag with value 6
  constexpr std::array<JOCTET, 32> orientation{
    'E',  'x', 'i', 'f', 0, 0, 'I', 'I', 42, 0, 8, 0, 0, 0, 1, 0,
    0x12, 1,   3,   0,   1, 0, 0,   0,   6,  0, 0, 0, 0, 0, 0, 0
  };
  jpeg_write_marker (&writer, JPEG_APP0 + 1, orientation.data (),
                     orientation.size ());
  std::array<JSAMPLE, 39> gray{};
  for (unsigned j = 0; j < writer.image_height; ++j)
    {
      for (unsigned x = 0; x < gray.size (); ++x)
        gray.at (x) = 48 + 2 * j + 3 * x;
      auto *row = gray.data ();
      check (jpeg_write_scanlines (&writer, &row, 1) == 1);
    }
  jpeg_finish_compress (&writer);
  jpeg_destroy_compress (&writer);
  check (!std::fclose (stream));

  const auto source = present (pinned_source::read (file));
  const auto decoded = decode_source (source);
  check (decoded.facts.exif_orientation == 6);
  check (decoded.rgb ().bounds () == pixel_rect{ 0, 0, 27, 39 });
  auto image = *initial_edit (decoded);
  check (image.stack.empty ());
  image.stack = { { instance_id{ 1 }, scalepixels_settings{ 2 } } };
  check (photo_bounds (image, decoded) == pixel_rect{ 0, 0, 27, 78 });
  revision_resources resources{};
  resources.originals.emplace (source.id (), source);
  const auto request = capture_request (cases::valid (image), resources,
                                        { .region = { 0, 0, 27, 78 } });
  const auto result = evaluate_photo (request, decoded);
  check (result.pixels.bounds () == pixel_rect{ 0, 0, 27, 78 });
  check (std::abs (result.pixels (5, 48) - decoded.rgb () (5, 24)) < 1e-6);
}

static void
_sensor_defaults (const cases::profile &paths)
{
  const auto file = paths.output / "bayer.dng";
  cases::write_bayer (file);
  const auto decoded = decode_source (present (pinned_source::read (file)));
  const auto defaults = initial_edit (decoded);
  check (decoded.facts.exif_orientation == 6);
  check (photo_bounds (*defaults, decoded) == pixel_rect{ 0, 0, 3, 5 });
  for (const auto &item : defaults->stack)
    check (!item.params.is<scalepixels_settings> ());
}

int
main (int argc, char **argv)
{
  const cases::profile paths;
  _device = argc == 1                                ? backend::cpu
            : std::string_view (argv[1]) == "vulkan" ? backend::vulkan
                                                     : backend::opencl;
  const auto &spec = operation ("scalepixels");
  check (spec.instances == instance_policy::single && spec.version () == 1
         && spec.presets.empty () && !spec.initial
         && defaults ("scalepixels").get ("pixel_aspect_ratio") == 1);
  for (const auto bad : { .49f, 2.01f, std::numeric_limits<float>::infinity (),
                          std::numeric_limits<float>::quiet_NaN () })
    {
      auto values = defaults ("scalepixels");
      values.fields.at ("pixel_aspect_ratio") = bad;
      check (!bind_operation (values));
    }
  const pixel_rect square{ 0, 0, 128, 128 }, odd{ 0, 0, 37, 23 };
  _samples (square, .5f, { 0, 0, 128, 256 });
  _samples (square, 1, square);
  _samples (square, 1.33f, { 0, 0, 171, 128 });
  _samples (square, 2, { 0, 0, 256, 128 });
  _samples (odd, .5f, { 0, 0, 37, 46 });
  _samples (odd, 1, odd);
  _samples (odd, 1.33f, { 0, 0, 50, 23 });
  _samples (odd, 2, { 0, 0, 74, 23 });
  _samples ({ -3, 9, 15, 17 }, 1.2f, { -4, 9, 18, 17 });
  _samples ({ 0, 0, 1, 1 }, 2, { 0, 0, 2, 1 });
  for (const auto warp : { pixel_filter::bilinear, pixel_filter::bicubic,
                           pixel_filter::lanczos2 })
    for (const auto scaling :
         { pixel_filter::bilinear, pixel_filter::bicubic,
           pixel_filter::lanczos2, pixel_filter::lanczos3 })
      _samples (odd, 1.33f, { 0, 0, 50, 23 }, { warp, scaling });
  _orientation ();
  _crop_and_mask ();
  _jpeg (paths);
  _sensor_defaults (paths);
}
