/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "codecs/encoders/encoder.h"
#include "codecs/input.h"
#include "ops/exposure/settings.h"
#include "runtime/delivery.h"
#include "session/edited_export.h"
#include "tests/unit/EMBED_METADATA/selection.h"
#include "tests/unit/INPUT/fixtures.h"
#include "tests/unit/support/edits.h"
#include "tests/unit/support/profile.h"

#ifdef DT_TEST_EXR
#include <OpenEXR/ImfChannelList.h>
#include <OpenEXR/ImfFrameBuffer.h>
#include <OpenEXR/ImfInputFile.h>
#include <OpenEXR/ImfOpaqueAttribute.h>
#include <OpenEXR/ImfStandardAttributes.h>
#include <OpenEXR/ImfStringAttribute.h>
#endif
#ifdef DT_TEST_XCF
#include <zlib.h>
#endif

#include <bit>
#include <cmath>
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

static pinned_export
_layers (pinned_export job, unsigned count = 2)
{
  const auto &request = *job.request;
  const auto &options = request.options;
  job.output.mask_name.reset ();
  cases::select_metadata (job.output);
  const auto format = job.output.format;
  CHECK (supports_masks (format));
  const auto encoding = find_encoder (format)->prepare (
      job.output, request.delivery, options.region, options.depth);
  constexpr sample_format coverage{ color_model::none,
                                    channel_role::coverage };
  const auto plane = [&]
    {
      return image_buffer::allocate ({ 0, 0, 6, 3 }, coverage)
          .crop (options.region);
    };
  std::vector<mask_layer> masks{ { "sky_1", plane () },
                                 { "foreground", plane () } };
  auto pixels = image_buffer::allocate (
      options.region, { color_model::rgb, channel_role::alpha });
  for (int y = 0; y < 3; ++y)
    for (int x = 0; x < 4; ++x)
      {
        for (int c = 0; c < 4; ++c)
          pixels (x, y, c) = cases::chart[y * 5 + x][c];
        masks[0].pixels (x, y) = x % 2 ? 0.f : .5f;
        masks[1].pixels (x, y) = y == 1 ? .5f : 0.f;
      }
  const auto image = deliver_pixels (request, { pixels, {} });
  const auto publish = [&] (std::span<const mask_layer> selected)
    {
      return detail::publish_file (
          job.output.path, {},
          [&] (int fd) { encoding.write (fd, image, selected, {}); });
    };
  const auto invalid = [&] (mask_layer layer)
    {
      const std::array wrong{ masks[0], std::move (layer) };
      try
        {
          publish (wrong);
          CHECK (false);
        }
      catch (const std::invalid_argument &)
        {
          CHECK (!fs::exists (job.output.path));
        }
    };
  invalid (masks[0]);
  invalid ({ "", plane () });
  invalid ({ std::string ("a\0b", 3), plane () });
  invalid ({ "image", pixels });
  invalid ({ "small", masks[1].pixels.crop ({ 0, 0, 3, 3 }) });
  invalid ({ "shifted", image_buffer::allocate (options.region, coverage,
                                                { 1, .5, 0 }) });
  if (format == export_format::exr)
    invalid ({ std::string (254, 'a'), plane () });
  CHECK (publish (std::span (masks).first (count)).status
         == file_status::delivered);
  return job;
}

template <typename T>
static void
_tiff (pinned_export job, T half, T one, T alpha, unsigned count = 2)
{
  job.output.compression = 6;
  if (!job.request->options.all_masks)
    _layers (job, count);
  std::unique_ptr<TIFF, decltype (&TIFFClose)> file (
      TIFFOpen (job.output.path.c_str (), "r"), TIFFClose);
  auto *t = file.get ();
  CHECK (t && TIFFNumberOfDirectories (t) == 1 + count);
  const auto depth = job.request->options.depth;
  const auto sample
      = floating_point (depth) ? SAMPLEFORMAT_IEEEFP : SAMPLEFORMAT_UINT;
  const std::array names{ "image", "sky_1", "foreground" };
  for (unsigned i = 0; i <= count; ++i)
    {
      CHECK (TIFFSetDirectory (t, i));
      std::uint32_t width, height;
      std::uint16_t channels, bits, type, photo, n, *extra;
      CHECK (TIFFGetField (t, TIFFTAG_IMAGEWIDTH, &width) && width == 4
             && TIFFGetField (t, TIFFTAG_IMAGELENGTH, &height) && height == 3
             && TIFFGetField (t, TIFFTAG_SAMPLESPERPIXEL, &channels)
             && channels == 4 && TIFFGetField (t, TIFFTAG_BITSPERSAMPLE, &bits)
             && bits == sizeof (T) * 8
             && TIFFGetField (t, TIFFTAG_SAMPLEFORMAT, &type) && type == sample
             && TIFFGetField (t, TIFFTAG_PHOTOMETRIC, &photo)
             && photo == PHOTOMETRIC_RGB
             && TIFFGetField (t, TIFFTAG_EXTRASAMPLES, &n, &extra) && n == 1
             && *extra == EXTRASAMPLE_UNASSALPHA);
      char *name;
      std::uint16_t page, pages;
      if (count)
        CHECK (TIFFGetField (t, TIFFTAG_PAGENUMBER, &page, &pages) && page == i
               && pages == count + 1
               && TIFFGetField (t, TIFFTAG_PAGENAME, &name)
               && std::string_view (name) == names[i]);
      else
        CHECK (!TIFFGetField (t, TIFFTAG_PAGENUMBER, &page, &pages));
      std::array<T, 16> row;
      if (!i)
        {
          std::uint32_t size;
          const std::uint8_t *data;
          CHECK (TIFFGetField (t, TIFFTAG_ICCPROFILE, &size, &data)
                 && pinned_asset ({ data, size }).id ()
                        == builtin_icc (DT_COLORSPACE_LIN_REC709).id ());
          CHECK (
              TIFFGetField (t, TIFFTAG_XMLPACKET, &size, &data)
              && std::string_view (reinterpret_cast<const char *> (data), size)
                     .contains ("snow &amp; sky"));
          CHECK (TIFFReadScanline (t, row.data (), 0) >= 0 && row[3] == alpha
                 && row[12] == half);
          std::uint64_t exif;
          float seconds;
          CHECK (TIFFGetField (t, TIFFTAG_EXIFIFD, &exif)
                 && TIFFReadEXIFDirectory (t, exif)
                 && TIFFGetField (t, EXIFTAG_EXPOSURETIME, &seconds)
                 && seconds == .004f);
          continue;
        }
      for (int y = 0; y < 3; ++y)
        {
          CHECK (TIFFReadScanline (t, row.data (), y) >= 0);
          for (int x = 0; x < 4; ++x)
            {
              const auto value = (i == 1 ? x % 2 == 0 : y == 1) ? half : T{};
              CHECK (row[4 * x] == value && row[4 * x + 1] == value
                     && row[4 * x + 2] == value && row[4 * x + 3] == one);
            }
        }
    }
}

#ifdef DT_TEST_EXR
static void
_exr (const pinned_export &job)
{
  const bool single = job.output.mask_name.has_value ();
  if (single)
    _save (job);
  Imf::InputFile file (job.output.path.c_str (), 1);
  const auto &header = file.header ();
  const auto box = header.dataWindow ();
  CHECK (box.min == Imath::V2i (0, 0) && box.max == Imath::V2i (3, 2));
  CHECK (file.isComplete () && header.compression () == Imf::PIZ_COMPRESSION);
  CHECK (Imf::hasChromaticities (header)
         && Imf::whiteLuminance (header) == 203.f);
  CHECK (Imf::chromaticities (header).red == Imath::V2f (.64f, .33f));
  const auto &xmp
      = header.typedAttribute<Imf::StringAttribute> ("xmp").value ();
  CHECK (xmp.contains ("snow &amp; sky"));
  if (job.output.selected_metadata)
    {
      const auto &blob = header.typedAttribute<Imf::OpaqueAttribute> ("exif");
      CHECK (std::string_view (blob.typeName ()) == "blob"
             && blob.dataSize () > 4);
      const auto *data
          = reinterpret_cast<const std::uint8_t *> (&blob.data ()[0]);
      CHECK (Exiv2::getULong (data, Exiv2::littleEndian)
             == unsigned (blob.dataSize () - 4));
      cases::check_metadata ({ data + 4, std::size_t (blob.dataSize () - 4) },
                             xmp, 4, 3);
    }
  const auto type
      = job.request->options.depth == precision::f16 ? Imf::HALF : Imf::FLOAT;
  Imf::FrameBuffer frame;
  float data[6][12]{};
  const char *names[]{ "R", "G", "B", "A", "sky_1.Y", "foreground.Y" };
  auto channel = header.channels ().begin ();
  for (auto key : { "A", "B", "G", "R", "foreground.Y", "sky_1.Y" })
    {
      if (single && std::string_view (key) == "foreground.Y")
        continue;
      CHECK (channel != header.channels ().end ()
             && std::string_view (channel.name ()) == key);
      ++channel;
    }
  CHECK (channel == header.channels ().end ());
  for (int i = 0; i < (single ? 5 : 6); ++i)
    {
      CHECK (header.channels ()[names[i]].type
             == (single && i == 4 ? Imf::FLOAT : type));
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
  if (!single)
    for (int i = 0; i < 12; ++i)
      CHECK (data[4][i] == (i % 2 ? 0.f : .5f)
             && data[5][i] == (i / 4 == 1 ? .5f : 0.f));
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
          bool compressed, std::string_view channel = "sky_1")
  {
    cursor = offset;
    CHECK (number () == 4 && number () == 3);
    if (layer)
      CHECK (number () == 1);
    CHECK (name () == (layer ? "image" : channel));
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

static std::vector<std::uint8_t>
_layer (const pinned_export &job, unsigned precision_code, int bytes,
        unsigned half)
{
  if (job.output.mask_name)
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
  std::span<const std::uint8_t> exif;
  if (job.output.selected_metadata)
    {
      CHECK (parasites.name () == "exif-data" && (parasites.number () & 1));
      xcf_reader blob{ parasites.take (parasites.number ()) };
      CHECK (blob.text (6) == std::string_view ("Exif\0\0", 6));
      exif = blob.file.subspan (6);
    }
  CHECK (parasites.name () == "gimp-metadata" && (parasites.number () & 1));
  const auto xmp = parasites.text (parasites.number ());
  CHECK (xmp.starts_with ("GIMP_XMP_1")
         && xmp.find ("snow &amp; sky") != xmp.npos);
  if (job.output.selected_metadata)
    cases::check_metadata (exif, xmp.substr (10), 4, 3);
  const auto layer = reader.number (8);
  CHECK (reader.number (8) == 0);
  const auto mask = reader.number (8);
  const auto end
      = job.output.mask_name ? source.bytes ().size () : reader.number (8);
  CHECK (reader.number (8) == 0);
  if (!job.output.mask_name)
    {
      const auto second = reader.object (end, source.bytes ().size (), false,
                                         bytes, compressed, "foreground");
      xcf_reader channel{ second };
      for (int i = 0; i < 12; ++i)
        CHECK (channel.number (bytes) == (i / 4 == 1 ? half : 0));
    }
  const auto field = reader.object (mask, end, false, bytes, compressed);
  xcf_reader coverage{ field };
  if (job.output.mask_name)
    {
      CHECK (coverage.number (bytes) == half && coverage.number (bytes) == 0);
      coverage.take (2 * bytes);
      CHECK (coverage.number (bytes) == half && coverage.number (bytes) == 0);
    }
  else
    for (int i = 0; i < 12; ++i)
      CHECK (coverage.number (bytes) == (i % 2 ? 0 : half));
  return reader.object (layer, mask, true, bytes, compressed);
}

static void
_xcf (const pinned_export &job, unsigned precision_code, int bytes,
      unsigned red, unsigned alpha, unsigned half)
{
  const auto rgba = _layer (job, precision_code, bytes, half);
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
}
#endif

// the half-size tent has weights 1,3,3,1 over eight with repeated edges.
// the green band and blue stripes become the same two masks as in _layers
static void
_resized (const cases::profile &paths)
{
  const auto path = paths.home / "double.tif";
  {
    auto file = cases::create_tiff (path);
    auto *t = file.get ();
    TIFFSetField (t, TIFFTAG_IMAGEWIDTH, 8);
    TIFFSetField (t, TIFFTAG_IMAGELENGTH, 6);
    TIFFSetField (t, TIFFTAG_PHOTOMETRIC, PHOTOMETRIC_RGB);
    TIFFSetField (t, TIFFTAG_SAMPLEFORMAT, SAMPLEFORMAT_IEEEFP);
    TIFFSetField (t, TIFFTAG_BITSPERSAMPLE, 32);
    TIFFSetField (t, TIFFTAG_SAMPLESPERPIXEL, 4);
    TIFFSetField (t, TIFFTAG_PLANARCONFIG, PLANARCONFIG_CONTIG);
    std::uint16_t extra = EXTRASAMPLE_UNASSALPHA;
    TIFFSetField (t, TIFFTAG_EXTRASAMPLES, 1, &extra);
    constexpr std::array green{ -.5f, 0.f, 0.f, 2.f, 2.f, -2.f };
    constexpr std::array alpha{
      .875f, .75f, .25f, .375f, .375f, 1.f, 1.f, 1.f
    };
    for (int y = 0; y < 6; ++y)
      {
        std::array<cases::rgba, 8> row;
        for (int x = 0; x < 8; ++x)
          row[x] = { x < 3 ? .3125f : .5f, green[y], x % 4 ? 0.f : 4.f,
                     alpha[x] };
        CHECK (TIFFWriteScanline (t, row.data (), y) >= 0);
      }
  }
  const auto source = pinned_source::read (path).value ();
  revision_resources assets;
  assets.originals.emplace (source.id (), source);
  edit image;
  image.source = source.id ();
  image.working = DT_COLORSPACE_LIN_REC709;
  image.stack = { { { 4 }, exposure_settings{}, true, mask_id{ 5 }, .5f },
                  { { 1 }, exposure_settings{}, true, mask_id{ 2 }, .5f } };
  image.masks
      = { { mask_id{ 5 },
            mask{ .producer = { 4 },
                  .value = threshold{ guide::input, channel::blue, 1.f },
                  .name = "sky_1" } },
          { mask_id{ 2 },
            mask{ .producer = { 1 },
                  .value = threshold{ guide::candidate, channel::green, .5f },
                  .name = "foreground" } } };
  const auto job = [&] (export_format format, const char *name)
    {
      render_options options{ { 0, 0, 4, 3 } };
      options.grid.scale = .5;
      options.filters.scaling = pixel_filter::bilinear;
      options.resize_early = true;
      options.all_masks = true;
      export_output output{ paths.output / name, format };
      output.metadata["title"] = "snow & sky";
      cases::select_metadata (output);
      auto request
          = pin_export (cases::valid (image), assets, options, output,
                        bind_target ({ DT_COLORSPACE_LIN_REC709, "",
                                       DT_INTENT_PERCEPTUAL, 0, 203 }));
      _save (request);
      return request;
    };
  _tiff (job (export_format::tiff, "resized.tif"), .5f, 1.f, .75f);
#ifdef DT_TEST_EXR
  _exr (job (export_format::exr, "resized.exr"));
#endif
#ifdef DT_TEST_XCF
  _xcf (job (export_format::xcf, "resized.xcf"), 600, 4, 0x3ea00000,
        0x3f400000, 0x3f000000);
#endif

  for (auto &step : image.stack)
    step.blend_enabled = false;
  _tiff (job (export_format::tiff, "inactive.tif"), .5f, 1.f, .75f, 0);
#ifdef DT_TEST_EXR
  const auto plain = job (export_format::exr, "inactive.exr");
  Imf::InputFile file (plain.output.path.c_str (), 1);
  auto channel = file.header ().channels ().begin ();
  for (auto name : { "A", "B", "G", "R" })
    {
      CHECK (channel != file.header ().channels ().end ()
             && std::string_view (channel.name ()) == name);
      ++channel;
    }
  CHECK (channel == file.header ().channels ().end ());
#endif
#ifdef DT_TEST_XCF
  const auto xcf = job (export_format::xcf, "inactive.xcf");
  const auto content = pinned_source::read (xcf.output.path).value ();
  xcf_reader reader{ content.bytes (), 30 };
  reader.properties ();
  CHECK (reader.number (8) != 0 && reader.number (8) == 0
         && reader.number (8) == 0);
#endif
}

int
main (int argc, char **argv)
{
  cases::profile paths;
  _resized (paths);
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
      = [&] (export_format format, precision depth, const std::string &name,
             dt_colorspaces_color_profile_type_t target
             = DT_COLORSPACE_LIN_REC709,
             float peak = 203)
    {
      render_options options{ { 0, 0, 4, 3 } };
      options.depth = depth;
      options.plane = mask_id{ 2 };
      export_output output{ paths.output / name, format };
      output.metadata["title"] = "snow & sky";
      output.mask_name = "sky_1";
      return pin_export (
          root, assets, options, output,
          bind_target ({ target, "", DT_INTENT_PERCEPTUAL, 0, peak }));
    };

  _tiff<std::uint8_t> (job (export_format::tiff, precision::u8, "eight.tif"),
                       128, 255, 191);
  _tiff<std::uint16_t> (job (export_format::tiff, precision::u16, "high.tif"),
                        32768, 65535, 49151);
  _tiff<std::uint16_t> (job (export_format::tiff, precision::f16, "half.tif"),
                        0x3800, 0x3c00, 0x3a00);
  _tiff (job (export_format::tiff, precision::f32, "full.tif"), .5f, 1.f,
         .75f);
  _tiff<std::uint8_t> (job (export_format::tiff, precision::u8, "one.tif"),
                       128, 255, 191, 1);
  _tiff<std::uint8_t> (job (export_format::tiff, precision::u8, "plain.tif"),
                       128, 255, 191, 0);

  if (argc > 1)
    {
      const auto printer = bind_target (
          { DT_COLORSPACE_FILE, "printer.icc", DT_INTENT_PERCEPTUAL, 0, 203 },
          pinned_asset::read (argv[1]));
      render_options options{ { 0, 0, 4, 3 } };
      options.depth = precision::u16;
      options.format = { color_model::cmyk, channel_role::ink };
      const auto path = paths.output / "inks.tif";
      _layers (pin_export (root, assets, options, { path }, printer));
      std::unique_ptr<TIFF, decltype (&TIFFClose)> file (
          TIFFOpen (path.c_str (), "r"), TIFFClose);
      auto *t = file.get ();
      std::uint16_t channels, photo, bits;
      CHECK (t && TIFFNumberOfDirectories (t) == 3
             && TIFFGetField (t, TIFFTAG_PHOTOMETRIC, &photo)
             && photo == PHOTOMETRIC_SEPARATED);
      for (int page = 1; page <= 2; ++page)
        {
          std::array<std::uint16_t, 4> row;
          CHECK (TIFFReadDirectory (t)
                 && TIFFGetField (t, TIFFTAG_SAMPLESPERPIXEL, &channels)
                 && channels == 1
                 && TIFFGetField (t, TIFFTAG_PHOTOMETRIC, &photo)
                 && photo == PHOTOMETRIC_MINISBLACK
                 && TIFFGetField (t, TIFFTAG_BITSPERSAMPLE, &bits)
                 && bits == 16 && TIFFReadScanline (t, row.data (), 1) >= 0
                 && row[0] == 32768 && row[1] == (page == 1 ? 0 : 32768));
        }
    }

  auto exr = job (export_format::exr, precision::f32, "full.exr");
  const auto xcf = job (export_format::xcf, precision::f32, "full.xcf",
                        DT_COLORSPACE_LIN_REC709, 406);
#ifdef DT_TEST_EXR
  CHECK (format_available (export_format::exr));
  cases::select_metadata (exr.output);
  _exr (exr);
  _exr (_layers (job (export_format::exr, precision::f16, "layers16.exr")));
  _exr (_layers (job (export_format::exr, precision::f32, "layers32.exr")));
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
  CHECK (_rejected (job (export_format::xcf, precision::u16, "linear.xcf",
                         DT_COLORSPACE_LIN_REC709, 406)));
  _xcf (_layers (job (export_format::xcf, precision::u16, "layers16.xcf")),
        200, 2, 20480, 49151, 32768);
  _xcf (_layers (job (export_format::xcf, precision::f32, "layers32.xcf")),
        600, 4, 0x3ea00000, 0x3f400000, 0x3f000000);
  _xcf (xcf, 600, 4, 0x3ea00000, 0x3f400000, 0x3f000000);
  _xcf (job (export_format::xcf, precision::f16, "half.xcf",
             DT_COLORSPACE_LIN_REC709, 406),
        500, 2, 0x3500, 0x3a00, 0x3800);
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
  for (auto type : { DT_COLORSPACE_PQ_REC2020, DT_COLORSPACE_PQ_P3,
                     DT_COLORSPACE_HLG_REC2020, DT_COLORSPACE_HLG_P3 })
    {
      const auto signal = [&] (precision depth)
        {
          auto hdr = job (export_format::xcf, depth,
                          "signal-" + std::to_string (type) + "-"
                              + std::to_string (int (depth)) + ".xcf",
                          type, 1000);
          cases::select_metadata (hdr.output);
          return hdr;
        };
      CHECK (_rejected (signal (precision::u8)));
      const auto integer = _layer (signal (precision::u16), 250, 2, 32768);
      const auto half = _layer (signal (precision::f16), 550, 2, 0x3800);
      const auto real = _layer (signal (precision::f32), 650, 4, 0x3f000000);
      // fourth pixel is a neutral at 101.5 nits, alpha 0.875
      const bool pq
          = type == DT_COLORSPACE_PQ_REC2020 || type == DT_COLORSPACE_PQ_P3;
      const double gray = pq ? .50957344 : .63226372;
      xcf_reader u16{ integer, 24 }, f16{ half, 24 }, f32{ real, 48 };
      for (int c = 0; c < 3; ++c)
        {
          CHECK (std::abs (u16.number (2) / 65535. - gray) < .00003);
          CHECK (f16.number (2) == (pq ? 0x3814 : 0x390f));
          CHECK (std::abs (std::bit_cast<float> (std::uint32_t (f32.number ()))
                           - gray)
                 < .000025);
        }
      CHECK (u16.number (2) == 57343 && f16.number (2) == 0x3b00
             && f32.number () == 0x3f600000);
    }
#else
  CHECK (!format_available (export_format::xcf) && _rejected (xcf));
#endif
  for (const auto &entry : fs::directory_iterator (paths.output))
    CHECK (!entry.path ().filename ().string ().starts_with (".darktable-"));
}
