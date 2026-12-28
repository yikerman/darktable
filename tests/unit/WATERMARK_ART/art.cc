/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "codecs/watermark.h"
#include "codecs/watermark_text.h"
#include "dt_hl_cairo_over_cpu.h"
#include "tests/unit/RECORDS/state.h"

#include <HalideBuffer.h>
#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <filesystem>
#include <limits>
#include <numbers>
#include <png.h>

using namespace dt;
using cases::check;
using cases::rejected;

namespace
{
pinned_asset
_svg (std::string_view input)
{
  return pinned_asset (
      { std::bit_cast<const std::uint8_t *> (input.data ()), input.size () });
}

std::string
_text (const pinned_asset &asset)
{
  return { std::bit_cast<const char *> (asset.bytes ().data ()),
           asset.bytes ().size () };
}

void
_substitutions ()
{
  output_variables facts{ .metadata = { { "make", "A & B <studio>" },
                                        { "title", "<tspan>mark</tspan>" } },
                          .jobcode = "export",
                          .sequence = 73,
                          .local_tags = { "places|private" },
                          .hierarchical_tags = { "places|public" },
                          .exported = { 640, 480 } };
  const auto svg = _svg (R"svg(<svg xmlns="http://www.w3.org/2000/svg">
<text fill="$(WATERMARK_COLOR)" font-family="$(WATERMARK_FONT_FAMILY)"
font-weight="$(WATERMARK_FONT_WEIGHT)" font-style="$(WATERMARK_FONT_STYLE)">$(WATERMARK_TEXT)
$(JOBCODE) $(SEQUENCE) $(EXPORT_WIDTH)x$(EXPORT_HEIGHT) $(CATEGORY[0,places])
$(UNKNOWN-$(TITLE)) $(EXIF.MAKER^^) $(EXIF.MAKER:2:1)</text></svg>)svg");
  const auto expanded = expand_watermark_svg (
      svg, "me & <you> $(EXIF.MAKER)$(NL)", "DejaVu Sans Bold Italic 10",
      { 1, .5f, .7f }, facts);
  check (_text (expanded) == R"svg(<svg xmlns="http://www.w3.org/2000/svg">
<text fill="rgb(255,128,178)" font-family="DejaVu Sans"
font-weight="700" font-style="italic">me &amp; &lt;you&gt; A &amp; B &lt;studio&gt;&#13;
infos 0000 640x480 public
&lt;tspan&gt;mark&lt;/tspan&gt; A &amp; B &lt;STUDIO&gt; &amp;</text></svg>)svg");
  check (facts.jobcode == "export" && facts.sequence == 73
         && !facts.html_newline);
  check (watermark_art (expanded).bounds ().width > 1);
  check (expand_variables ("$(TITLE)", facts, variable_context::text)
         == "<tspan>mark</tspan>");
  check (expand_variables ("$(BAD-$(TITLE)", facts, variable_context::svg)
         == "$(BAD-&lt;tspan&gt;mark&lt;/tspan&gt;");
  facts.metadata["title"] = "a \"quoted\" name &amp; &#13;";
  check (expand_variables ("$(TITLE)", facts, variable_context::svg)
         == "a &quot;quoted&quot; name &amp;amp; &amp;#13;");
  const auto style = _svg (
      "$(WATERMARK_FONT_STYLE) $(WATERMARK_FONT_WEIGHT) $(WATERMARK_TEXT)");
  check (_text (expand_watermark_svg (style, "", "Sans Oblique 10", {}, facts))
         == "oblique 400 ");
}

void
_builtins ()
{
  const std::filesystem::path path = DT_WATERMARKS;
  for (auto name :
       { "darktable", "fixed-size-text", "hasselblad", "metadata-template",
         "promo", "simple-text-shadow", "simple-text" })
    {
      const auto original
          = pinned_asset::read (path / (std::string (name) + ".svg"));
      check (original.has_value ());
      const auto expanded = expand_watermark_svg (
          *original, "A & <B>", "DejaVu Sans 10", { 1, 0, 1 },
          { .metadata = { { "creator", "D & <E>" } } });
      check (!_text (expanded).contains ("$("));
      const watermark_art art (expanded);
      const auto extent = art.bounds ();
      if (std::string_view (name) == "darktable")
        check (extent == pixel_rect{ 0, 0, 709, 66 });
      const auto scale = 240.f / std::max (extent.width, extent.height);
      const auto pixels = art.rasterize ({ 0, 0, 256, 256 }, scale, { 8, 8 });
      check (
          std::ranges::any_of (pixels, [] (auto p) { return (p >> 24) > 0; }));
    }
  const auto empty = expand_watermark_svg (
      pinned_asset::read (path / "simple-text.svg").value (), "",
      "DejaVu Sans 10", {}, {});
  const watermark_art text (empty);
  check (text.bounds () == pixel_rect{ 0, 0, 1, 1 });
  check (text.rasterize (text.bounds (), 1).front () == 0);
}

pinned_asset
_png ()
{
  png_image image{};
  image.version = PNG_IMAGE_VERSION;
  image.width = 3;
  image.height = 1;
  image.format = PNG_FORMAT_RGBA;
  constexpr std::array<std::uint8_t, 12> samples{ 255, 255, 255, 0, 255, 0,
                                                  0,   128, 0,   0, 255, 255 };
  std::array<std::uint8_t, 512> output{};
  std::size_t size = output.size ();
  check (png_image_write_to_memory (&image, output.data (), &size, 0,
                                    samples.data (), 0, nullptr));
  return pinned_asset (std::span (output).first (size));
}

void
_raster (const pinned_asset &source)
{
  const watermark_art graphic (source);
  const pixel_rect bounds{ 0, 0, 3, 1 };
  check (graphic.bounds () == bounds);
  auto words = graphic.rasterize (bounds, 1);
  check (words == std::vector<std::uint32_t>{ 0, 0x80800000, 0xff0000ff });
  check (graphic.rasterize ({ 3, 5, 1, 3 }, 1, { 4, 5 }, std::numbers::pi / 2)
         == words);
  check (graphic.rasterize ({ -1, 0, 3, 1 }, 1)
         == std::vector<std::uint32_t>{ 0, 0, 0x80800000 });
  using Halide::Runtime::Buffer;
  Buffer<std::uint32_t> layer (words.data (), 3, 1);
  auto input = Buffer<float>::make_interleaved (3, 1, 4);
  auto output = Buffer<float>::make_interleaved (3, 1, 4);
  input.fill (.25f);
  check (!dt_hl_cairo_over_cpu (input, layer, .5f, output));
  for (int x = 0; x < 3; ++x)
    {
      const double alpha = x == 0 ? 0. : x == 1 ? 64. / 255 : .5;
      for (int c = 0; c < 3; ++c)
        {
          const double source_color = (x == 1 && c == 0) || (x == 2 && c == 2);
          check (std::abs (output (x, 0, c)
                           - std::lerp (.25, source_color, alpha))
                 < 1e-6);
        }
      check (output (x, 0, 3) == .25f);
    }
}
}

int
main ()
{
  const cases::profile paths;
  _substitutions ();
  _builtins ();
  const auto svg
      = _svg (R"(<svg xmlns="http://www.w3.org/2000/svg" width="3" height="1">
<rect x="1" width="1" height="1" fill="red" opacity="0.5"/>
<rect x="2" width="1" height="1" fill="blue"/></svg>)");
  _raster (svg);
  const watermark_art art (svg);
  check (art.rasterize ({ 4, 0, 2, 2 }, 2)
         == std::vector<std::uint32_t> (4, 0xff0000ff));
  const auto png = _png ();
  _raster (png);
  check (rejected (
      [&] { watermark_art bad (pinned_asset (png.bytes ().first (10))); }));
  check (rejected ([] { watermark_art bad (_svg ("<svg>")); }));
  check (rejected ([&] { expand_watermark_svg (svg, "\xff", "", {}, {}); }));
  check (rejected ([&] { art.rasterize ({ 0, 0, 0, 1 }, 1); }));
  check (rejected ([&] { art.rasterize (art.bounds (), 0); }));
  check (rejected (
      [&]
        {
          art.rasterize (art.bounds (),
                         std::numeric_limits<float>::infinity ());
        }));
  check (rejected ([&] { art.rasterize (art.bounds (), 1e20f); }));
}
