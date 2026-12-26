/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "codecs/input.h"
#include "ops/exposure/settings.h"
#include "session/edited_export.h"
#include "tests/unit/INPUT/fixtures.h"
#include "tests/unit/support/edits.h"
#include "tests/unit/support/profile.h"

#ifdef DT_TEST_EXR
#include <OpenEXR/ImfChannelList.h>
#include <OpenEXR/ImfFrameBuffer.h>
#include <OpenEXR/ImfInputFile.h>
#include <OpenEXR/ImfStandardAttributes.h>
#include <OpenEXR/ImfStringAttribute.h>
#endif
#ifdef DT_TEST_XCF
#include <zlib.h>
#endif

#include <bit>
#include <csignal>
#include <cstring>
#include <sys/resource.h>

using namespace dt;
namespace fs = std::filesystem;

#define CHECK(expr)                                                           \
  do                                                                          \
    {                                                                         \
      if (!(expr))                                                            \
        throw std::runtime_error ("layer check at line "                      \
                                  + std::to_string (__LINE__));               \
    }                                                                         \
  while (false)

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

[[maybe_unused]] static void
_full (pinned_export job)
{
  const auto before = pinned_source::read (job.output.path)->id ();
  job.output.collision = collision_policy::replace;
  struct rlimit limit;
  CHECK (getrlimit (RLIMIT_FSIZE, &limit) == 0);
  const struct rlimit full{ 64, limit.rlim_max };
  std::signal (SIGXFSZ, SIG_IGN);
  CHECK (setrlimit (RLIMIT_FSIZE, &full) == 0);
  const auto result = deliver_file (job);
  CHECK (setrlimit (RLIMIT_FSIZE, &limit) == 0);
  CHECK (result.status == file_status::failed
         && pinned_source::read (job.output.path)->id () == before);
}

#ifdef DT_TEST_EXR
static void
_exr (const pinned_export &job)
{
  _save (job);
  Imf::InputFile file (job.output.path.c_str (), 1);
  const auto &header = file.header ();
  const auto box = header.dataWindow ();
  CHECK (box.min == Imath::V2i (0, 0) && box.max == Imath::V2i (3, 2));
  CHECK (file.isComplete () && header.compression () == Imf::PIZ_COMPRESSION);
  CHECK (Imf::hasChromaticities (header)
         && Imf::whiteLuminance (header) == 203.f);
  CHECK (Imf::chromaticities (header).red == Imath::V2f (.64f, .33f));
  CHECK (header.typedAttribute<Imf::StringAttribute> ("xmp").value ().find (
             "snow &amp; sky")
         != std::string::npos);
  const auto type
      = job.request->options.depth == precision::f16 ? Imf::HALF : Imf::FLOAT;
  Imf::FrameBuffer frame;
  float data[5][12]{};
  const char *names[]{ "R", "G", "B", "A", "sky_1.Y" };
  for (int i = 0; i < 5; ++i)
    {
      CHECK (header.channels ()[names[i]].type
             == (i == 4 ? Imf::FLOAT : type));
      frame.insert (names[i],
                    Imf::Slice (Imf::FLOAT, reinterpret_cast<char *> (data[i]),
                                sizeof (float), 4 * sizeof (float)));
    }
  file.setFrameBuffer (frame);
  file.readPixels (0, 2);
  CHECK (data[0][0] == .234375f && data[1][0] == -.1875f
         && data[2][0] == 1.5f);
  CHECK (data[3][0] == .75f && data[3][1] == .375f);
  CHECK (data[4][0] == .5f && data[4][1] == 0 && data[4][4] == .5f
         && data[4][5] == 0);
}
#endif

#ifdef DT_TEST_XCF
// independent reader for the v12 single-tile fixture. verify channel offsets,
// property sizes, big-endian samples and the complete compressed payload.
struct xcf_reader
{
  std::span<const std::uint8_t> file;
  std::size_t cursor = 0;

  auto
  take (std::size_t n)
  {
    CHECK (cursor <= file.size () && n <= file.size () - cursor);
    const auto view = file.subspan (cursor, n);
    cursor += n;
    return view;
  }
  std::uint64_t
  number (unsigned n = 4)
  {
    std::uint64_t value = 0;
    for (auto b : take (n))
      value = value * 256 + b;
    return value;
  }
  std::string_view
  text (std::size_t n)
  {
    return { reinterpret_cast<const char *> (take (n).data ()), n };
  }
  auto
  name ()
  {
    auto value = text (number ());
    CHECK (!value.empty () && value.back () == 0);
    value.remove_suffix (1);
    return value;
  }
  std::map<int, std::span<const std::uint8_t>>
  properties ()
  {
    std::map<int, std::span<const std::uint8_t>> props;
    while (const auto key = number ())
      props[key] = take (number ());
    CHECK (number () == 0);
    return props;
  }

  std::vector<std::uint8_t>
  object (std::size_t offset, std::size_t end, bool layer, int bytes,
          bool compressed)
  {
    cursor = offset;
    CHECK (number () == 4 && number () == 3);
    if (layer)
      CHECK (number () == 1);
    CHECK (name () == (layer ? "image" : "sky_1"));
    const auto props = properties ();
    CHECK (xcf_reader{ props.at (8) }.number () == unsigned (layer));
    cursor = number (8);
    const unsigned bpp = bytes * (layer ? 4 : 1);
    CHECK (number () == 4 && number () == 3 && number () == bpp);
    cursor = number (8);
    CHECK (number () == 4 && number () == 3);
    cursor = number (8);
    CHECK (cursor < end && end <= file.size ());
    std::vector<std::uint8_t> samples (12 * bpp);
    if (compressed)
      {
        uLongf length = samples.size ();
        uLong input = end - cursor;
        CHECK (uncompress2 (samples.data (), &length, file.data () + cursor,
                            &input)
               == Z_OK);
        CHECK (length == samples.size () && input == end - cursor);
      }
    else
      {
        CHECK (end - cursor == samples.size ());
        std::memcpy (samples.data (), file.data () + cursor, samples.size ());
      }
    return samples;
  }
};

static void
_xcf (const pinned_export &job, unsigned precision_code, int bytes,
      unsigned red, unsigned alpha, unsigned half)
{
  _save (job);
  const auto source = pinned_source::read (job.output.path).value ();
  xcf_reader reader{ source.bytes () };
  CHECK (reader.text (14) == std::string_view ("gimp xcf v012\0", 14));
  CHECK (reader.number () == 4 && reader.number () == 3
         && reader.number () == 0);
  CHECK (reader.number () == precision_code);
  const auto props = reader.properties ();
  const bool compressed = job.output.compression.value_or (2) != 0;
  CHECK (props.at (17)[0] == (compressed ? 2 : 0));
  xcf_reader parasites{ props.at (21) };
  CHECK (parasites.name () == "icc-profile" && (parasites.number () & 1));
  const auto icc = parasites.take (parasites.number ());
  CHECK (pinned_asset (icc).id ()
         == builtin_icc (job.request->delivery.settings.type).id ());
  CHECK (parasites.name () == "gimp-metadata" && (parasites.number () & 1));
  const auto xmp = parasites.text (parasites.number ());
  CHECK (xmp.starts_with ("GIMP_XMP_1")
         && xmp.find ("snow &amp; sky") != xmp.npos);
  const auto layer = reader.number (8);
  CHECK (reader.number (8) == 0);
  const auto mask = reader.number (8);
  CHECK (reader.number (8) == 0);
  const auto rgba = reader.object (layer, mask, true, bytes, compressed);
  xcf_reader pixels{ rgba };
  CHECK (pixels.number (bytes) == red);
  if (bytes == 4)
    {
      CHECK (pixels.number (bytes) == std::bit_cast<unsigned> (-.25f));
      CHECK (pixels.number (bytes) == std::bit_cast<unsigned> (2.f));
    }
  else
    pixels.take (2 * bytes);
  CHECK (pixels.number (bytes) == alpha);
  const auto field = reader.object (mask, source.bytes ().size (), false,
                                    bytes, compressed);
  xcf_reader coverage{ field };
  CHECK (coverage.number (bytes) == half && coverage.number (bytes) == 0);
  coverage.take (2 * bytes);
  CHECK (coverage.number (bytes) == half && coverage.number (bytes) == 0);
}
#endif

int
main ()
{
  cases::profile paths;
  const auto original = paths.home / "source.tif";
  cases::write_chart (original);
  const auto bytes = pinned_source::read (original).value ();
  edit image{};
  image.working = DT_COLORSPACE_LIN_REC709;
  image.source = bytes.id ();
  image.stack
      = { { instance_id{ 1 }, exposure_settings{}, true, mask_id{ 2 } } };
  image.masks = { { mask_id{ 2 },
                    { instance_id{ 1 },
                      threshold{ guide::input, channel::red, .25f }, .5f } } };
  const auto root = cases::valid (image);
  revision_resources assets;
  assets.originals.emplace (root->source, bytes);
  const auto job
      = [&] (export_format format, precision depth, const char *name,
             dt_colorspaces_color_profile_type_t target
             = DT_COLORSPACE_LIN_REC709)
    {
      render_options options{ { 0, 0, 4, 3 } };
      options.depth = depth;
      options.plane = mask_id{ 2 };
      export_output output{ paths.output / name, format };
      output.metadata["title"] = "snow & sky";
      output.mask_name = "sky_1";
      return pin_export (
          root, assets, options, output,
          bind_target ({ target, "", DT_INTENT_PERCEPTUAL, 0, 203 }));
    };

  const auto exr = job (export_format::exr, precision::f32, "full.exr");
  const auto xcf = job (export_format::xcf, precision::f32, "full.xcf");
#ifdef DT_TEST_EXR
  CHECK (format_available (export_format::exr));
  _exr (exr);
  _exr (job (export_format::exr, precision::f16, "half.exr"));
  for (auto type : { DT_COLORSPACE_LIN_REC2020, DT_COLORSPACE_PROPHOTO_RGB })
    {
      const bool wide = type == DT_COLORSPACE_LIN_REC2020;
      auto plain = job (export_format::exr, precision::f32,
                        wide ? "wide.exr" : "matrix.exr", type);
      plain.output.metadata.clear ();
      plain.output.mask_name.reset ();
      plain.output.compression = 0;
      _save (plain);
      Imf::InputFile source (plain.output.path.c_str (), 1);
      const auto &header = source.header ();
      CHECK (!header.channels ().findChannel ("sky_1.Y")
             && header.compression () == Imf::NO_COMPRESSION);
      const auto &primaries = Imf::chromaticities (header);
      if (wide)
        CHECK (primaries.red == Imath::V2f (.708f, .292f));
      else
        CHECK (std::abs (primaries.white.x - .3457f) < .0002f);
    }
  _full (exr);
  auto long_name = job (export_format::exr, precision::f32, "long.exr");
  long_name.output.mask_name = std::string (254, 'a');
  CHECK (_rejected (long_name));
  CHECK (_rejected (job (export_format::exr, precision::u16, "integer.exr")));
  CHECK (_rejected (job (export_format::exr, precision::f32, "nonlinear.exr",
                         DT_COLORSPACE_SRGB)));
#else
  CHECK (!format_available (export_format::exr) && _rejected (exr));
#endif
#ifdef DT_TEST_XCF
  CHECK (format_available (export_format::xcf));
  _xcf (xcf, 600, 4, 0x3ea00000, 0x3f400000, 0x3f000000);
  _xcf (job (export_format::xcf, precision::f16, "half.xcf"), 500, 2, 0x3500,
        0x3a00, 0x3800);
  _xcf (job (export_format::xcf, precision::u16, "high.xcf"), 200, 2, 20480,
        49151, 32768);
  auto low
      = job (export_format::xcf, precision::u8, "low.xcf", DT_COLORSPACE_SRGB);
  low.output.compression = 0;
  _xcf (low, 150, 1, 152, 191, 128);
  auto plain = job (export_format::xcf, precision::u8, "plain.xcf");
  plain.output.metadata.clear ();
  plain.output.mask_name.reset ();
  _save (plain);
  const auto content = pinned_source::read (plain.output.path).value ();
  xcf_reader reader{ content.bytes () };
  reader.cursor = 26;
  CHECK (reader.number () == 100);
  reader.properties ();
  const auto layer = reader.number (8);
  CHECK (reader.number (8) == 0 && reader.number (8) == 0);
  CHECK (reader.object (layer, content.bytes ().size (), true, 1, true).at (3)
         == 191);
  _full (xcf);
  CHECK (_rejected (job (export_format::xcf, precision::u10, "invalid.xcf")));
  CHECK (_rejected (job (export_format::xcf, precision::u16, "hdr.xcf",
                         DT_COLORSPACE_PQ_REC2020)));
#else
  CHECK (!format_available (export_format::xcf) && _rejected (xcf));
#endif
  for (const auto &entry : fs::directory_iterator (paths.output))
    CHECK (!entry.path ().filename ().string ().starts_with (".darktable-"));
}
