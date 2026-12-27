/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "codecs/encoders/dng.h"
#include "codecs/decoders/dng.h"
#include "codecs/encoders/encoder.h"
#include "dt_hl_ai_thumbnail_cpu.h"
#include "dt_hl_ppm_rgb_cpu.h"

#include <HalideBuffer.h>
#include <algorithm>
#include <cmath>
#include <exiv2/exiv2.hpp>
#include <ranges>
#include <system_error>
#include <tiffio.h>
#include <unistd.h>

namespace dt
{
namespace
{
// original offsets, raw calibration, pixels and opaque maker notes belong
// to the source file. let Exiv2 relocate only understood maker values
bool
_transfer (const Exiv2::Exifdatum &tag)
{
  const auto group = tag.groupName ();
  if (group == "Photo")
    {
      const auto key = tag.tagName ();
      return key != "MakerNote" && key != "PixelXDimension"
             && key != "PixelYDimension" && key != "InteroperabilityTag"
             && key != "CFAPattern";
    }
  if (group == "GPSInfo" || group == "Iop")
    return true;
  static constexpr std::array<std::string_view, 17> camera{
    "Exif.Canon.FocalLength",
    "Exif.Canon.LensModel",
    "Exif.Canon.ModelID",
    "Exif.CanonCs.Lens",
    "Exif.CanonCs.LensType",
    "Exif.CanonLiOp.HighlightTonePriority",
    "Exif.CanonLiOp.AutoLightingOptimizer",
    "Exif.Fujifilm.DevelopmentDynamicRange",
    "Exif.Fujifilm.AutoDynamicRange",
    "Exif.Fujifilm.GeometricDistortionParams",
    "Exif.Fujifilm.ChromaticAberrationParams",
    "Exif.Fujifilm.VignettingParams",
    "Exif.Fujifilm.CropMode",
    "Exif.Fujifilm.WhiteBalance",
    "Exif.Nikon3.ActiveDLighting",
    "Exif.Nikon3.ColorSpace",
    "Exif.Panasonic.LensType"
  };
  return std::ranges::contains (camera, tag.key ());
}

void
_exif (int fd, const Exiv2::ExifData &tags, const input_facts &f,
       const metadata_fields &metadata, auto tag, std::stop_token stop)
{
  Exiv2::ExifData data;
  for (const auto &entry : tags)
    {
      const auto key = entry.key ();
      if (key == "Exif.Image.UniqueCameraModel")
        tag (TIFFTAG_UNIQUECAMERAMODEL, entry.toString ().c_str ());
      if (key == "Exif.Image.DateTime")
        tag (TIFFTAG_DATETIME, entry.toString ().c_str ());
      if (!_transfer (entry) && key != "Exif.Image.Make"
          && key != "Exif.Image.Model")
        continue;
      if (entry.typeId () == Exiv2::asciiString)
        data[key] = std::string (entry.toString ().c_str ());
      else
        data.add (entry);
    }
  auto value = [&] (const char *key)
    {
      auto it = metadata.find (key);
      return it == metadata.end () ? 0.
                                   : fact_number (it->second).value_or (0.);
    };
  const auto missing = [&] (const char *key)
    { return data.findKey (Exiv2::ExifKey (key)) == data.end (); };
  for (const auto &[key, number] :
       { std::pair{ "Exif.Photo.ExposureTime", value ("exposure") },
         { "Exif.Photo.FNumber", value ("aperture") },
         { "Exif.Photo.FocalLength", value ("focal_length") } })
    if (number > 0 && missing (key))
      data[key]
          = Exiv2::URational (Exiv2::floatToRationalCast (float (number)));
  if (f.camera_bias && missing ("Exif.Photo.ExposureBiasValue"))
    data["Exif.Photo.ExposureBiasValue"]
        = Exiv2::floatToRationalCast (f.camera_bias);
  const auto iso = std::max (double (f.iso), value ("iso"));
  if (iso > 0 && missing ("Exif.Photo.ISOSpeedRatings"))
    data["Exif.Photo.ISOSpeedRatings"]
        = std::uint16_t (std::lround (std::min (65535., iso)));
  if (const auto lens = metadata.find ("lens");
      lens != metadata.end () && missing ("Exif.Photo.LensModel"))
    data["Exif.Photo.LensModel"] = lens->second;
  if (data.empty ())
    return;
  Exiv2::Blob blob;
  Exiv2::ExifParser::encode (blob, Exiv2::littleEndian, data);
  if (blob.empty ())
    return;
  // the TIFF and EXIF directories share the first eight bytes. writing
  // EXIF before the first strip keeps all of its offsets absolute
  Exiv2::ExifData encoded;
  Exiv2::ExifParser::decode (encoded, blob.data (), blob.size ());
  write_bytes (fd, std::span (blob).subspan (8), stop);
  for (const auto &[key, id] :
       { std::pair{ "Exif.Image.ExifTag", TIFFTAG_EXIFIFD },
         { "Exif.Image.GPSTag", TIFFTAG_GPSIFD } })
    if (auto entry = encoded.findKey (Exiv2::ExifKey (key));
        entry != encoded.end ())
      tag (id, toff_t (entry->toInt64 ()));
}

std::optional<Exiv2::PreviewImage>
_preview (const Exiv2::Image &source)
{
  const Exiv2::PreviewManager previews (source);
  for (const auto &p : previews.getPreviewProperties () | std::views::reverse)
    if (p.mimeType_ == "image/jpeg" && p.width_ && p.height_)
      return previews.getPreviewImage (p);
  return {};
}

void
_jpeg (TIFF *file, auto tag, int w, int h, std::array<int, 2> sampling)
{
  // libtiff may expose the tag constant without the field (imageio_dng.c:81)
  static constexpr auto name = "PreviewColorSpace";
  const TIFFFieldInfo field{
    TIFFTAG_PREVIEWCOLORSPACE, 1, 1, TIFF_LONG, FIELD_CUSTOM, 1, 0,
    const_cast<char *> (name)
  };
  if (!TIFFFindField (file, TIFFTAG_PREVIEWCOLORSPACE, TIFF_ANY))
    TIFFMergeFieldInfo (file, &field, 1);
  tag (TIFFTAG_SUBFILETYPE, FILETYPE_REDUCEDIMAGE);
  tag (TIFFTAG_IMAGEWIDTH, w);
  tag (TIFFTAG_IMAGELENGTH, h);
  tag (TIFFTAG_SAMPLESPERPIXEL, 3);
  tag (TIFFTAG_BITSPERSAMPLE, 8);
  tag (TIFFTAG_PLANARCONFIG, PLANARCONFIG_CONTIG);
  tag (TIFFTAG_COMPRESSION, COMPRESSION_JPEG);
  tag (TIFFTAG_PHOTOMETRIC, PHOTOMETRIC_YCBCR);
  tag (TIFFTAG_YCBCRSUBSAMPLING, sampling[0], sampling[1]);
  tag (TIFFTAG_ROWSPERSTRIP, h);
  tag (TIFFTAG_PREVIEWCOLORSPACE, 2);
}

void
_thumbnail (TIFF *file, auto tag, dng_preview &b)
{
  auto image = Halide::Runtime::Buffer<std::uint8_t>::make_interleaved (
      b.rgb.data (), b.width, b.height, 3);
  const int longest = std::max ({ 256, b.width, b.height });
  const auto side = [longest] (int n)
    { return std::max (1, int ((256LL * n + longest / 2) / longest)); };
  const int w = side (b.width), h = side (b.height);
  auto small
      = Halide::Runtime::Buffer<std::uint8_t>::make_interleaved (w, h, 3);
  if (dt_hl_ai_thumbnail_cpu (image.raw_buffer (), small.raw_buffer ()))
    throw std::runtime_error ("cannot resize DNG thumbnail");
  _jpeg (file, tag, w, h, { 2, 2 });
  tag (TIFFTAG_JPEGCOLORMODE, JPEGCOLORMODE_RGB);
  tag (TIFFTAG_JPEGQUALITY, 85);
  tag (TIFFTAG_JPEGTABLESMODE, 0);
  std::array<toff_t, 2> offsets{};
  tag (TIFFTAG_SUBIFD, 2, offsets.data ());
  if (TIFFWriteEncodedStrip (file, 0, small.data (), small.size_in_bytes ())
          < 0
      || !TIFFWriteDirectory (file))
    throw std::runtime_error ("cannot write DNG thumbnail");
}
}

void
write_dng (int fd, const input_facts &f,
           const decltype (decoded_image::pixels) &samples,
           std::stop_token stop, const metadata_fields &metadata,
           std::optional<dng_source> source)
{
  const bool integer
      = std::holds_alternative<sample_buffer<std::uint16_t>> (samples);
  const bool linear = f.kind () == input_kind::linear_raw;
  const auto frame = integer ? f.full : f.active;
  std::visit (
      [&] (const auto &pixels)
        {
          if ((linear ? !integer || pixels.format ().model != color_model::rgb
                      : pixels.format ()
                            != sample_format{ color_model::none,
                                              channel_role::sensor })
              || pixels.bounds () != frame || !f.traits ().color_sensor ())
            throw std::invalid_argument ("expected sensor samples");
        },
      samples);
  check_canceled (stop);
  const int copy = dup (fd);
  if (copy < 0)
    throw std::system_error (errno, std::generic_category ());
  std::unique_ptr<TIFF, decltype (&TIFFClose)> file (
      TIFFFdOpen (copy, "derived original", "wl"), TIFFClose);
  if (!file)
    {
      close (copy);
      throw std::runtime_error ("cannot create DNG");
    }
  auto tag = [&] (ttag_t key, auto... values)
    {
      if (!TIFFSetField (file.get (), key, values...))
        throw std::runtime_error ("cannot set DNG field");
    };
  const auto b = f.active;
  const std::array<std::uint8_t, 4> version{ 1, 4, 0, 0 };
  tag (TIFFTAG_DNGVERSION, version.data ());
  tag (TIFFTAG_DNGBACKWARDVERSION, version.data ());
  tag (TIFFTAG_MAKE, source && metadata.contains ("make")
                         ? metadata.at ("make").c_str ()
                         : f.make.c_str ());
  tag (TIFFTAG_MODEL, source && metadata.contains ("model")
                          ? metadata.at ("model").c_str ()
                          : f.model.c_str ());
  const std::string model = f.model.empty () && f.make.empty () ? "darktable"
                            : f.make.empty () || f.model.starts_with (f.make)
                                ? f.model
                                : f.make + " " + f.model;
  tag (TIFFTAG_UNIQUECAMERAMODEL, model.c_str ());
  tag (TIFFTAG_SOFTWARE, "darktable");
  if (f.xyz_to_camera)
    {
      std::array<float, 12> matrix{};
      std::ranges::copy (*f.xyz_to_camera, matrix.begin ());
      if (f.fourth)
        std::ranges::copy (f.fourth->xyz, matrix.begin () + 9);
      tag (TIFFTAG_COLORMATRIX1, f.fourth ? 12 : 9, matrix.data ());
      tag (TIFFTAG_CALIBRATIONILLUMINANT1, 21);
    }
  if (f.as_shot_neutral)
    {
      std::array<float, 4> neutral{};
      std::ranges::copy (*f.as_shot_neutral, neutral.begin ());
      if (f.fourth)
        neutral.back () = f.fourth->neutral;
      tag (TIFFTAG_ASSHOTNEUTRAL, f.fourth ? 4 : 3, neutral.data ());
    }
  if (f.baseline_exposure)
    tag (TIFFTAG_BASELINEEXPOSURE, double (f.baseline_exposure));
  if (source && source->mark)
    {
      constexpr std::string_view marker
          = R"(<x:xmpmeta xmlns:x="adobe:ns:meta/"><rdf:RDF xmlns:rdf="http://www.w3.org/1999/02/22-rdf-syntax-ns#"><rdf:Description rdf:about="" xmlns:darktable="http://darktable.sf.net/" darktable:neural_restore="raw-denoise"/></rdf:RDF></x:xmpmeta>)";
      tag (TIFFTAG_XMLPACKET, std::uint32_t (marker.size ()), marker.data ());
    }
  std::optional<Exiv2::PreviewImage> preview;
  std::array<int, 2> sampling{};
  if (source)
    {
      const auto bytes = source->original.bytes ();
      auto camera = Exiv2::ImageFactory::open (bytes.data (), bytes.size ());
      camera->readMetadata ();
      _exif (fd, camera->exifData (), f, metadata, tag, stop);
      tag (TIFFTAG_ORIGINALRAWFILENAME, std::uint32_t (source->name.size ()),
           source->name.data ());
      for (const auto &[key, id] :
           { std::pair{ "artist", TIFFTAG_ARTIST },
             { "description", TIFFTAG_IMAGEDESCRIPTION },
             { "copyright", TIFFTAG_COPYRIGHT } })
        if (const auto it = metadata.find (key); it != metadata.end ())
          tag (id, it->second.c_str ());
      try
        {
          preview = _preview (*camera);
          if (preview)
            {
              auto decoded = decode_dng_preview (
                  { preview->pData (), preview->size () });
              if (unsigned (decoded.width) != preview->width ()
                  || unsigned (decoded.height) != preview->height ())
                throw std::invalid_argument ("inconsistent preview size");
              sampling = decoded.subsampling;
              tag (TIFFTAG_ORIENTATION, f.exif_orientation);
              _thumbnail (file.get (), tag, decoded);
            }
        }
      catch (const Exiv2::Error &)
        {
          preview.reset ();
        }
      catch (const std::invalid_argument &)
        {
          preview.reset ();
        }
    }
  else
    _exif (fd, {}, f, metadata, tag, stop);
  tag (TIFFTAG_ORIENTATION, f.exif_orientation);
  tag (TIFFTAG_SUBFILETYPE, 0);
  tag (TIFFTAG_IMAGEWIDTH, frame.width);
  tag (TIFFTAG_IMAGELENGTH, frame.height);
  tag (TIFFTAG_SAMPLESPERPIXEL, linear ? 3 : 1);
  tag (TIFFTAG_BITSPERSAMPLE, integer ? 16 : 32);
  tag (TIFFTAG_SAMPLEFORMAT,
       integer ? SAMPLEFORMAT_UINT : SAMPLEFORMAT_IEEEFP);
  tag (TIFFTAG_PLANARCONFIG, PLANARCONFIG_CONTIG);
  tag (TIFFTAG_ROWSPERSTRIP, TIFFDefaultStripSize (file.get (), 0));
  tag (TIFFTAG_PHOTOMETRIC, linear ? 34892 : PHOTOMETRIC_CFA);
  const std::uint32_t white
      = integer ? std::uint32_t (std::lround (f.white)) : 1;
  tag (TIFFTAG_WHITELEVEL, 1, &white);
  if (linear)
    tag (TIFFTAG_BLACKLEVEL, 3, f.black.data ());
  else
    {
      const std::uint16_t n = f.xtrans ? 6 : 2;
      const std::array<std::uint16_t, 2> repeat{ n, n };
      tag (TIFFTAG_CFAREPEATPATTERNDIM, repeat.data ());
      // DNG names the CFA relative to the cropped origin (DNG 1.7.1,
      // ActiveArea)
      std::array<std::uint8_t, 36> pattern{};
      for (int y = 0; y < n; ++y)
        for (int x = 0; x < n; ++x)
          pattern[y * n + x]
              = f.xtrans ? (*f.xtrans)[(b.y + y) % 6 * 6 + (b.x + x) % 6]
                         : f.cfa.at (b.x + x, b.y + y);
      tag (TIFFTAG_CFAPATTERN, n * n, pattern.data ());
      if (integer)
        {
          std::array<float, 4> black;
          const int phase = (b.x & 1) + 2 * (b.y & 1);
          for (int i = 0; i < 4; ++i)
            black[i] = f.black[i ^ phase];
          tag (TIFFTAG_BLACKLEVELREPEATDIM, repeat.data ());
          tag (TIFFTAG_BLACKLEVEL, 4, black.data ());
        }
      if (f.fourth)
        {
          const std::array<std::uint8_t, 4> planes{ 0, 1, 2, 3 };
          tag (TIFFTAG_CFAPLANECOLOR, 4, planes.data ());
        }
    }
  if (integer)
    {
      const std::array<std::uint32_t, 4> edges{
        std::uint32_t (b.y), std::uint32_t (b.x),
        std::uint32_t (b.y + b.height), std::uint32_t (b.x + b.width)
      };
      tag (TIFFTAG_ACTIVEAREA, edges.data ());
      const std::array<float, 2> origin{}, scale{ 1, 1 },
          size{ float (b.width), float (b.height) };
      tag (TIFFTAG_DEFAULTSCALE, scale.data ());
      tag (TIFFTAG_DEFAULTCROPORIGIN, origin.data ());
      tag (TIFFTAG_DEFAULTCROPSIZE, size.data ());
    }
  if (linear)
    {
      const auto &codes = std::get<sample_buffer<std::uint16_t>> (samples);
      auto rgb = Halide::Runtime::Buffer<std::uint16_t>::make_interleaved (
          frame.width, frame.height, 3);
      if (dt_hl_ppm_rgb_cpu (codes.raw (), 0, rgb.raw_buffer ()))
        throw std::runtime_error ("cannot pack linear DNG");
      for (int y = 0; y < frame.height; ++y)
        {
          check_canceled (stop);
          if (TIFFWriteScanline (file.get (), &rgb (0, y, 0), y) < 0)
            throw std::runtime_error ("cannot write linear DNG");
        }
    }
  else
    std::visit (
        [&] (const auto &pixels)
          {
            for (int y = 0; y < frame.height; ++y)
              {
                check_canceled (stop);
                auto *p = pixels.raw ()->host
                          + std::size_t (y) * pixels.row_stride ()
                                * (integer ? sizeof (std::uint16_t)
                                           : sizeof (float));
                if (TIFFWriteScanline (file.get (), p, y) < 0)
                  throw std::runtime_error ("cannot write DNG samples");
              }
          },
        samples);
  if (!TIFFWriteDirectory (file.get ()))
    throw std::runtime_error ("cannot write DNG directory");
  if (preview)
    {
      _jpeg (file.get (), tag, preview->width (), preview->height (),
             sampling);
      if (TIFFWriteRawStrip (file.get (), 0,
                             const_cast<Exiv2::byte *> (preview->pData ()),
                             preview->size ())
              < 0
          || !TIFFWriteDirectory (file.get ()))
        throw std::runtime_error ("cannot write DNG preview");
    }
  if (!TIFFFlush (file.get ()))
    throw std::runtime_error ("cannot finish DNG");
}
}
