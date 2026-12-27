/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ir/edit_codec.h"
#include "tests/laws/op_laws.hpp"
#include "tests/unit/OP_spektrafilm/fixture.h"
#include "tests/unit/support/edits.h"
#include "tests/unit/support/operations.h"
#include "tests/unit/support/profile.h"
#include <algorithm>
#include <cmath>
#include <print>

using namespace dt;
using cases::require_film;

int
main (int argc, char **argv)
{
  const cases::profile profile;
  const auto device = argc == 1 ? backend::cpu
                      : std::string_view (argv[1]) == "vulkan"
                          ? backend::vulkan
                          : backend::opencl;
  namespace film = dt::ops::film;
  auto dir = profile.output / "film";
  require_film (!film::installed (dir));
  cases::write_film (dir);
  auto pack = film::pin (dir);
  auto index = film::inspect (film::unpack (pack));
  require_film (!ops::spektrafilm_published (pack)
                && index.tables.front ().hash == 2
                && index.stocks.size () == 3);
  const std::map assets{ std::pair{ pack.id (), pack } };
  const auto &spec = operation ("spektrafilm");
  require_film (spec.presets.size () == 17);
  for (const auto &look : spec.presets)
    require_film (!std::ranges::contains (look.keys, "pack")
                  && valid_operation (preset (spec.name, look)));
  auto p = defaults (spec.name).as<ops::spektrafilm_settings> ();
  require_film (p.grain_on && p.halation_on && p.adaptation_bandwidth
                && p.gamut_compress && !p.scan_film
                && p.grain_blur_base == .89f);
  p.pack = pack.id ();
  p.scan_film = true;
  require_film (index.negative (p).id == "slide"
                && index.paper (p)->id == "paper");
  p.film = "kodak_gold_200";
  p.halation_on = p.grain_on = p.gamut_compress = false;
  p.couplers_amount = p.scan_usm_amount = 0;
  constexpr std::array<std::array<float, 3>, 9> samples{
    { { 0, 0, 0 },
      { .01f, .01f, .01f },
      { .184f, .184f, .184f },
      { 1, 1, 1 },
      { 2, 2, 2 },
      { 1, 0, 0 },
      { 0, 1, 0 },
      { 0, 0, 1 },
      { -.25f, -.25f, -.25f } }
  };
  const pixel_rect frame{ -4, 3, int (samples.size ()), 3 };
  auto input = image_buffer::allocate (
      frame, { color_model::rgb, channel_role::alpha }, { .5 });
  for (int i = 0; i < frame.width; ++i)
    for (int y = 3; y < 6; ++y)
      {
        for (int c = 0; c < 3; ++c)
          input (i - 4, y, c) = samples[i][c];
        input (i - 4, y, 3) = i * .1f;
      }
  auto context = cases::context_of (input);
  context.assets = &assets;
  auto render = [&] (const ops::spektrafilm_settings &params)
    {
      const auto result
          = run_operation (input, present (bind_operation (params)), context,
                           device, memory_budget (128u << 20));
      require_film (result.stats.target == device && !result.stats.retry_code);
      const auto &out = result.pixels;
      require_film (out.bounds () == frame && out.grid () == input.grid ());
      for (int x = -4; x < 5; ++x)
        for (int y = 3; y < 6; ++y)
          {
            require_film (out (x, y, 3) == input (x, y, 3));
            for (int c = 0; c < 3; ++c)
              require_film (std::isfinite (out (x, y, c)));
          }
      return out;
    };
  for (bool reflectance : { false, true })
    for (bool slide : { false, true })
      {
        p.upsampling = reflectance ? "surface" : "hanatos2025";
        p.film = slide ? "slide" : "kodak_gold_200";
        const auto out = render (p);
        for (int i = 0; i < frame.width; ++i)
          {
            // flat spectra and unit sensitivity give X + Y + Z. a reflectance
            // table maps middle gray to one
            const auto rgb = samples[i];
            double raw
                = .672441 * rgb[0] + 1.199115 * rgb[1] + .917544 * rgb[2];
            if (reflectance)
              raw /= .184 * 2.7891;
            const double lograw = std::clamp (
                std::log10 (std::max (1e-10, raw)), -127.5 / 32., 127.5 / 32.);
            const auto density
                = (127.5 / 32. + (slide ? -lograw : lograw)) * .25;
            // round-trip white uses the D50 xy white point versus the rounded
            // ICC PCS
            const auto expected = std::pow (10., -density);
            for (int c = 0; c < 3; ++c)
              if (std::abs (out (i - 4, 3, c) - expected) > .001)
                {
                  std::println (stderr,
                                "sample {} channel {} got {} expected {}", i,
                                c, out (i - 4, 3, c), expected);
                  return 1;
                }
          }
      }
  p.film = "kodak_gold_200";
  p.scan_film = false;
  const auto plain = render (p);
  require_film (plain (-2, 3, 1) < plain (-1, 3, 1));
  const pixel_rect crop{ -2, 3, 3, 2 };
  require_film (cases::needs (p, frame, crop, .5) == crop);
  const auto tile = input.crop (crop);
  auto crop_context = cases::context_of (tile, frame);
  crop_context.assets = &assets;
  const auto part
      = run_operation (tile, present (bind_operation (p)), crop_context,
                       device, memory_budget (128u << 20));
  float peak = 0;
  for (int y = 3; y < 5; ++y)
    for (int x = -2; x < 1; ++x)
      {
        require_film (part.pixels (x, y, 3) == plain (x, y, 3));
        for (int c = 0; c < 3; ++c)
          {
            const float diff
                = std::abs (part.pixels (x, y, c) - plain (x, y, c));
            require_film (std::isfinite (diff));
            peak = std::max (peak, diff);
          }
      }
  std::println (stderr, "film window maximum difference {}", peak);
  require_film (peak <= laws::statement{}.window.limit);
  p.output_scale = 2;
  const auto scaled = render (p);
  require_film (scaled (0, 3, 1) == 2 * plain (0, 3, 1));
  p = ops::spektrafilm_settings{ .pack = pack.id () };
  p.diffusion_on = p.print_diffusion_on = true;
  p.glare_percent = .3f;
  p.boost_ev = 1;
  for (int i = 0; i < 4; ++i)
    {
      p.diffusion_filter_family = i;
      p.print_diffusion_filter_family = 3 - i;
      auto a = render (p);
      auto b = render (p);
      require_film (a (1, 4, 0) == b (1, 4, 0));
      context.source.bytes[0]++;
      auto c = render (p);
      require_film (a (1, 4, 0) != c (1, 4, 0));
      edit image{};
      image.stack.push_back ({ instance_id{ 1 }, p });
      require_film (*decode_edit (encode_edit (cases::valid (image)))
                    == image);
    }
  for (bool scale : { false, true })
    {
      auto correction = film::match_white (pack, p, context.working,
                                           { .1f, .5f, 1.f }, scale);
      require_film (correction >= .5f && correction <= 4.f);
    }
  // a full-width frame makes the inhibitor tail take the reduced-grid path
  const pixel_rect wide{ -15, -1, 257, 4 };
  auto source = image_buffer::allocate (wide, input.format ());
  for (int y = -1; y < 3; ++y)
    for (int x = -15; x < 242; ++x)
      for (int c = 0; c < 4; ++c)
        source (x, y, c) = x == 100 ? 2 : .184f;
  auto wide_context = cases::context_of (source);
  wide_context.assets = &assets;
  p.film_format_mm = 5;
  p.couplers_tail_um = 400;
  auto response
      = run_operation (source, present (bind_operation (p)), wide_context,
                       device, memory_budget (128u << 20));
  require_film (!response.stats.retry_code
                && std::isfinite (response.pixels (1, 0, 1)));
  auto manifest = std::string (
      R"({"format":1,"packs":[{"pack_format":3,"pack_hash":"feed0001","lut_hash":"00000002","base":"pack","files":[)");
  std::map<std::string, std::vector<uint8_t>> files;
  for (auto &[name, bytes] : film::unpack (pack))
    {
      if (!files.empty ())
        manifest += ",";
      files.emplace ("pack/" + name,
                     std::vector<uint8_t> (bytes.begin (), bytes.end ()));
      const auto id = pinned_asset (bytes).id ();
      std::string sha;
      for (auto b : id.bytes)
        sha += std::format ("{:02x}", b);
      manifest += std::format (R"({{"path":"{}","sha256":"{}"}})", name, sha);
    }
  manifest += "]}]}";
  const auto release = film::available (
      { std::bit_cast<const uint8_t *> (manifest.data ()), manifest.size () });
  const auto root = profile.output / "install";
  auto read = [&] (const auto &name) { return files.at (name); };
  files.begin ()->second.front () ^= 1;
  try
    {
      film::install (root, release, read);
      return 2;
    }
  catch (const std::invalid_argument &)
    {
    }
  require_film (!film::installed (root));
  files.begin ()->second.front () ^= 1;
  const auto downloaded = film::install (root, release, read);
  require_film (ops::spektrafilm_published (downloaded)
                && film::installed (root) == downloaded);
  std::filesystem::resize_file (dir / "surface.bin", 34);
  try
    {
      film::pin (dir);
      return 3;
    }
  catch (const std::invalid_argument &)
    {
    }
  require_film (std::isfinite (render (p) (0, 3, 0)));
  auto &json = files.at ("pack/pack.json");
  std::string metadata (json.begin (), json.end ());
  const auto format = metadata.find ("\"pack_format\":3")
                      + std::string_view ("\"pack_format\":").size ();
  metadata.at (format) = '2';
  std::ofstream (dir / "pack.json") << metadata;
  auto old = film::pin (dir);
  require_film (film::inspect (film::unpack (old)).tables.size () == 1);
  metadata.at (format) = '4';
  std::ofstream (dir / "pack.json") << metadata;
  try
    {
      film::pin (dir);
      return 4;
    }
  catch (const std::invalid_argument &)
    {
    }
}
