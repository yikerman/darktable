/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "codecs/encoders/dng.h"
#include "codecs/decoders/raw.h"
#include "tests/unit/support/profile.h"

#include <algorithm>
#include <exiv2/exiv2.hpp>
#include <fcntl.h>
#include <source_location>
#include <tiffio.h>
#include <unistd.h>

namespace dt
{
extern const decoder rawspeed_decoder;
}

namespace
{
using namespace dt;
void
_check (bool ok, std::source_location where = std::source_location::current ())
{
  if (!ok)
    throw std::runtime_error ("DNG round trip failed at "
                              + std::to_string (where.line ()));
}
}

int
main (int argc, char **argv)
{
  cases::profile paths;
  const auto path = paths.output / "linear.dng";
  const pixel_rect area{ 0, 0, 159, 131 };
  input_facts f{ .decoder = image_decoder::linear_raw,
                 .full = area,
                 .active = area,
                 .exif_orientation = 6,
                 .make = "test",
                 .model = "camera",
                 .black = { 64, 128, 192, 128 },
                 .white = 4096,
                 .as_shot_neutral = std::array{ .5f, 1.f, .75f },
                 .xyz_to_camera = std::array{ .5f, 0.f, 0.f, 0.f, 1.f, 0.f,
                                              0.f, 0.f, .25f } };
  auto codes = sample_buffer<std::uint16_t>::allocate (
      area, { color_model::rgb, channel_role::padding });
  for (int y = 0; y < area.height; ++y)
    for (int x = 0; x < area.width; ++x)
      for (int c = 0; c < 4; ++c)
        codes (x, y, c) = std::uint16_t (1000 * c + x + 2 * y);
  std::optional<pinned_source> original;
  std::optional<dng_source> source;
  metadata_fields metadata;
  if (argc > 1)
    {
      original = pinned_source::read (argv[1]);
      source.emplace (*original,
                      std::filesystem::path (argv[1]).filename ().string (),
                      true);
      metadata = read_camera (original->bytes ());
      f.make = metadata.at ("make");
      f.model = metadata.at ("model");
    }
  int fd = open (path.c_str (), O_CREAT | O_EXCL | O_RDWR, 0600);
  write_dng (fd, f, codes, {}, metadata, source);
  _check (close (fd) == 0);
  auto bytes = pinned_source::read (path).value ();
  auto decoded = decode_source (bytes);
  const auto compare = [&] (const decoded_image &image)
    {
      const auto &g = image.facts;
      _check (g.kind () == input_kind::linear_raw && !g.mosaic ()
              && g.active == area && g.full == area);
      _check (g.black == f.black && g.white == f.white
              && g.exif_orientation == 6);
      _check (g.xyz_to_camera == f.xyz_to_camera
              && g.as_shot_neutral == f.as_shot_neutral);
      for (int y = 0; y < area.height; ++y)
        for (int x = 0; x < area.width; ++x)
          for (int c = 0; c < 3; ++c)
            _check (image.rgb () (x, y, c) == codes (x, y, c));
    };
  compare (decoded);
  if (DT_TEST_CAMERA)
    compare (rawspeed_decoder.read ({ bytes, {}, {}, {} }));
  if (source)
    {
      for (const auto *key :
           { "exposure", "iso", "aperture", "focal_length", "lens" })
        _check (decoded.metadata.at (key) == metadata.at (key));
      _check (decoded.metadata.at ("neural_restore") == "raw-denoise");
      auto preview = embedded_preview (bytes, decoded.facts);
      _check (preview && preview->facts.full.width == 256
              && preview->facts.full.height == 171);
      auto header = Exiv2::ImageFactory::open (path.string ());
      header->readMetadata ();
      auto input = Exiv2::ImageFactory::open (argv[1]);
      input->readMetadata ();
      std::unique_ptr<TIFF, decltype (&TIFFClose)> file (
          TIFFOpen (path.c_str (), "r"), TIFFClose);
      std::uint16_t count;
      toff_t *offsets = nullptr;
      _check (file
              && TIFFGetField (file.get (), TIFFTAG_SUBIFD, &count, &offsets)
              && count == 2);
      _check (TIFFSetSubDirectory (file.get (), offsets[1]));
      std::uint16_t h = 0, v = 0;
      _check (TIFFGetField (file.get (), TIFFTAG_YCBCRSUBSAMPLING, &h, &v)
              && h == 2 && v == 1);
      const Exiv2::PreviewManager previews (*input);
      const auto jpeg = previews.getPreviewImage (
          previews.getPreviewProperties ().back ());
      std::vector<std::uint8_t> strip (jpeg.size ());
      _check (TIFFReadRawStrip (file.get (), 0, strip.data (), strip.size ())
              == jpeg.size ());
      _check (
          std::ranges::equal (strip, std::span (jpeg.pData (), jpeg.size ())));
      for (const auto *key :
           { "Exif.Photo.DateTimeOriginal", "Exif.Fujifilm.WhiteBalance",
             "Exif.Fujifilm.GeometricDistortionParams" })
        _check (!input->exifData ()[key].toString ().empty ()
                && input->exifData ()[key].toString ()
                       == header->exifData ()[key].toString ());
      _check (header->exifData ().findKey (
                  Exiv2::ExifKey ("Exif.Image.OriginalRawFileName"))
              != header->exifData ().end ());
    }
}
