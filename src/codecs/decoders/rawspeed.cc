/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "codecs/decoders/dng.h"
#include "codecs/decoders/raw.h"
#include "codecs/dng_profile.h"
#include "dt_hl_reorient_cpu.h"

#include <exiv2/exiv2.hpp>
#ifdef DT_RAWSPEED
#include <RawSpeed-API.h>
#endif

#include <algorithm>
#include <climits>
#include <cmath>
#include <cstring>
#include <stdexcept>

#ifdef DT_RAWSPEED
// camera decodes are already scheduled by the render queue
int
rawspeed_get_number_of_processor_cores ()
{
  return 1;
}
#endif

namespace dt
{
namespace
{
bool
_cr3 (encoded_bytes b)
{
  return b.size () >= 12 && !std::memcmp (b.data () + 4, "ftypcrx ", 8);
}

// the sensor samples of a DNG, next to any previews and masks
struct sensor_directory
{
  const Exiv2::ExifData &tags;
  std::string group;

  const Exiv2::Exifdatum *
  find (const char *name) const
  {
    const auto it
        = tags.findKey (Exiv2::ExifKey ("Exif." + group + "." + name));
    return it == tags.end () || !it->count () ? nullptr : &*it;
  }

  std::int64_t
  integer (const char *name) const
  {
    const auto *tag = find (name);
    return tag ? tag->toInt64 () : 0;
  }
};

std::optional<sensor_directory>
_directory (const Exiv2::ExifData &tags)
{
  constexpr int cfa = 32803, linear_raw = 34892;
  for (const auto &tag : tags)
    {
      if (tag.tag () != 0x0106 || !tag.count ())
        continue;
      const sensor_directory result{ tags, tag.groupName () };
      if (tag.toInt64 () == cfa
          || (tag.toInt64 () == linear_raw
              && (result.integer ("SamplesPerPixel") == 1
                  || result.integer ("SamplesPerPixel") == 3)
              && !(result.integer ("NewSubfileType") & 1)))
        return result;
    }
  return {};
}

bool
_matches (encoded_bytes b)
{
  using enum Exiv2::ImageType;
  if (b.size () < 8)
    return false;
  if (_cr3 (b))
    return true;
  switch (Exiv2::ImageFactory::getType (b.data (), b.size ()))
    {
    case cr2:
    case crw:
    case orf:
    case rw2:
    case raf:
    case mrw:
    case arw:
    case nef:
    case sr2:
    case srw:
    case pef:
      return true;
    case dng:
    case tiff:
      break;
    default:
      return false;
    }

  // ordinary TIFFs can have a camera make, and a vendor TIFF can start with
  // a perfectly decodable RGB preview. identify its actual sensor directory.
  auto image = Exiv2::ImageFactory::open (b.data (), b.size ());
  image->readMetadata ();
  const auto &tags = image->exifData ();
  const auto sensor = _directory (tags);
  if (!sensor)
    return false;
  if (tags.findKey (Exiv2::ExifKey ("Exif.Image.DNGVersion")) == tags.end ())
    return true;
  // the TIFF reader handles uncompressed 16-bit codes and 16 or 32-bit floats,
  // including their embedded JPEG, per-site black levels and nonzero active
  // origins. libtiff lacks the DNG 1.4 predictors that interleave float
  // samples of one filter color.
  const auto bits = sensor->integer ("BitsPerSample");
  return (bits != 16 && bits != 32) || sensor->integer ("Compression") == 7
         || sensor->integer ("Predictor") > 3;
}

#if defined(DT_RAWSPEED) || defined(DT_LIBRAW)
void
_metadata (const Exiv2::ExifData &tags, input_facts &f)
{
  const auto tag = [&] (const char *name)
    { return tags.findKey (Exiv2::ExifKey (name)); };
  if (auto v = tag ("Exif.Image.Make"); v != tags.end ())
    f.make = v->toString ();
  if (auto v = tag ("Exif.Image.Model"); v != tags.end ())
    f.model = v->toString ();
  auto direction = tag ("Exif.Image.Orientation");
  if (direction == tags.end ())
    direction = tag ("Exif.PanasonicRaw.Orientation");
  if (direction != tags.end ())
    {
      const auto orientation = direction->toInt64 ();
      // Canon EOS 40D records zero when auto rotation is disabled
      if (orientation < 0 || orientation > 8)
        throw std::invalid_argument ("invalid camera orientation");
      if (orientation)
        f.exif_orientation = int (orientation);
    }
  if (auto v = tag ("Exif.Photo.ExposureBiasValue"); v != tags.end ())
    f.camera_bias = v->toFloat ();
  if (auto v = tag ("Exif.Photo.ISOSpeedRatings"); v != tags.end ())
    f.iso = v->toFloat ();
  if (!(f.iso >= 0 && std::isfinite (f.iso)))
    throw std::invalid_argument ("invalid camera ISO");
  if (auto v = tag ("Exif.Image.BaselineExposure"); v != tags.end ())
    f.baseline_exposure = v->toFloat ();
  if (!std::isfinite (f.camera_bias) || !std::isfinite (f.baseline_exposure))
    throw std::invalid_argument ("invalid camera exposure");
}

#endif

decoded_image
_preview (const decode_context &ctx, const Exiv2::Image &file,
          const input_facts &camera)
{
  const Exiv2::PreviewManager previews (file);
  const auto sizes = previews.getPreviewProperties ();
  const auto jpeg
      = std::find_if (sizes.rbegin (), sizes.rend (), [] (const auto &p)
                        { return p.mimeType_ == "image/jpeg"; });
  if (jpeg == sizes.rend ())
    throw std::invalid_argument ("no embedded JPEG");
  if (ctx.admit)
    ctx.admit (2 * std::size_t (jpeg->size_));
  const auto preview = previews.getPreviewImage (*jpeg);
  if (preview.size () < 3 || std::memcmp (preview.pData (), "\xff\xd8\xff", 3))
    throw std::invalid_argument ("invalid embedded JPEG");
  const pinned_source data (
      encoded_bytes{ preview.pData (), preview.size () });
  auto result = decode_source (data, decode_quality::full, ctx.color.working,
                               ctx.admit);
  auto &f = result.facts;
  result.source = ctx.source.id ();
  f.quality = ctx.quality;
  f.decoder = image_decoder::camera_jpeg;
  f.make = camera.make;
  f.model = camera.model;
  f.camera_bias = camera.camera_bias;
  if (f.exif_orientation == 1 && camera.exif_orientation != 1)
    {
      f.exif_orientation = camera.exif_orientation;
      const grid_map map (f.full, f.exif_orientation);
      auto oriented
          = image_buffer::allocate (map.bounds (), result.rgb ().format ());
      if (dt_hl_reorient_cpu (result.rgb ().raw (), map.transpose, map.x0,
                              map.y0, map.dx, map.dy, oriented.raw ()))
        throw std::runtime_error ("preview orientation failed");
      result.pixels = std::move (oriented);
    }
  return result;
}

#if defined(DT_RAWSPEED) || defined(DT_LIBRAW)
// both libraries round fractional black levels, which can span the whole range
// of a floating DNG, and LibRaw assumes an integer default for the white level
void
_dng_levels (const Exiv2::ExifData &tags, input_facts &f)
{
  const auto sensor = _directory (tags);
  if (!sensor)
    throw std::invalid_argument ("missing DNG sensor directory");
  const auto *white = sensor->find ("WhiteLevel"),
             *black = sensor->find ("BlackLevel");
  const auto *repeat = sensor->find ("BlackLevelRepeatDim"),
             *area = sensor->find ("ActiveArea");
  if (white)
    f.white = white->toFloat ();
  else if (f.floating_raw)
    f.white = 1;
  // RawSpeed skips BlackLevel for multi-channel images (DngDecoder.cpp:826)
  if (f.kind () == input_kind::linear_raw)
    {
      if (white && white->count () != 1
          && (white->count () != 3 || white->toFloat (1) != f.white
              || white->toFloat (2) != f.white))
        throw std::invalid_argument ("unsupported linear white levels");
      if (black && black->count () != 1 && black->count () != 3)
        throw std::invalid_argument ("unsupported linear black levels");
      for (int c = 0; c < 3; ++c)
        f.black[c] = black ? black->toFloat (black->count () == 1 ? 0 : c) : 0;
      set_linear_black (f);
      return;
    }
  f.black.fill (black ? black->toFloat () : 0);
  if (!black || black->count () == 1)
    return;
  if (black->count () != 4 || !repeat || repeat->count () != 2
      || repeat->toInt64 (0) != 2 || repeat->toInt64 (1) != 2)
    throw std::invalid_argument ("unsupported black level pattern");
  // relative to ActiveArea, whose origin is stored as top and left
  const auto phase
      = area ? (area->toInt64 (1) & 1) + 2 * (area->toInt64 (0) & 1) : 0;
  for (int i = 0; i < 4; ++i)
    f.black[i] = black->toFloat (i ^ phase);
}
#endif

#ifdef DT_RAWSPEED
const rawspeed::CameraMetaData &
_cameras ()
{
  static const auto cameras = []
    {
      const auto dir
          = std::filesystem::read_symlink ("/proc/self/exe").parent_path ();
      const auto xml = "share/darktable/rawspeed/cameras.xml";
      const auto path = std::filesystem::exists (dir / xml)
                            ? dir / xml
                            : dir.parent_path () / xml;
      return rawspeed::CameraMetaData (path.c_str ());
    }();
  return cameras;
}

decoded_image
_sensor (const decode_context &ctx, rawspeed::RawDecoder &decoder,
         input_facts f, const Exiv2::Image &header)
{
  // RawSpeed exposes the actual pitch only after unpack. Admit the header's
  // sensor dimensions up front, then account for any extra optical margins.
  std::size_t reserved = 0;
  if (ctx.admit)
    {
      const auto &tags = header.exifData ();
      auto width = std::int64_t (header.pixelWidth ()),
           height = std::int64_t (header.pixelHeight ());
      if (auto info = tags.findKey (Exiv2::ExifKey ("Exif.Canon.SensorInfo"));
          info != tags.end () && info->count () > 2)
        {
          width = info->toInt64 (1);
          height = info->toInt64 (2);
        }
      for (const auto &tag : tags)
        {
          if (tag.tag () == 0x0100 && tag.count ())
            width = std::max (width, tag.toInt64 ());
          if (tag.tag () == 0x0101 && tag.count ())
            height = std::max (height, tag.toInt64 ());
        }
      if (width <= 0 || height <= 0 || width > INT_MAX / 2 / height)
        throw std::invalid_argument ("unknown or invalid sensor dimensions");
      reserved = std::size_t (width) * height * 2;
      ctx.admit (reserved);
    }

  decoder.interpolateBadPixels = false;
  decoder.applyStage1DngOpcodes = false;
  // lossy DNGs otherwise get OpcodeList2 during unpack (DngDecoder.cpp)
  if (const auto sensor = _directory (header.exifData ());
      sensor && sensor->integer ("Compression") == 0x884c
      && sensor->find ("OpcodeList2"))
    decoder.uncorrectedRawValues = true;
  decoder.decodeRaw ();
  decoder.decodeMetaData (&_cameras ());
  auto raw = decoder.mRaw;
  if (const auto errors = raw->getErrors (); !errors.empty ())
    throw std::invalid_argument (errors.front ());
  const bool floating = raw->getDataType () == rawspeed::RawImageType::F32;
  const bool linear
      = !raw->isCFA && (raw->getCpp () == 3 || raw->getCpp () == 4);
  if ((!linear && raw->getCpp () != 1)
      || (!floating && raw->getDataType () != rawspeed::RawImageType::UINT16))
    throw std::invalid_argument ("unsupported sensor samples");

  const auto full = raw->getUncroppedDim (), crop = raw->getCropOffset ();
  f.backend = raw_backend::rawspeed;
  f.full = { 0, 0, full.x, full.y };
  f.active = { crop.x, crop.y, raw->dim.x, raw->dim.y };
  if (ctx.admit && std::size_t (raw->pitch) * full.y > reserved)
    ctx.admit (std::size_t (raw->pitch) * full.y - reserved);

  const auto &m = raw->metadata;
  f.fuji_rotation_pos = int (m.fujiRotationPos);
  if (!m.canonical_make.empty ())
    f.make = m.canonical_make;
  if (!m.canonical_model.empty ())
    f.model = m.canonical_model;
  if (!raw->whitePoint)
    throw std::invalid_argument ("missing sensor white point");
  f.white = *raw->whitePoint;
  if (!raw->blackLevelSeparate)
    raw->calculateBlackAreas ();
  std::ranges::copy (*raw->blackLevelSeparate->getAsArray1DRef (),
                     f.black.begin ());

  const auto cell = raw->cfa.getSize ();
  const bool mono = !linear && (!raw->isCFA || (cell.x == 1 && cell.y == 1));
  const bool four = m.colorMatrix.size () == 12;
  if (!mono && !linear
      && (!m.wbCoeffs || (!four && m.colorMatrix.size () != 9)))
    throw std::invalid_argument ("missing camera calibration");
  f.floating_raw = floating;
  if (linear)
    {
      if (four || f.fuji_rotation_pos)
        throw std::invalid_argument ("unsupported linear sensor layout");
      f.decoder = image_decoder::linear_raw;
      set_linear_black (f);
    }
  else if (mono)
    f.decoder = image_decoder::monochrome;
  else if (cell.x == 2 && cell.y == 2)
    {
      // RawImageData::subFrame shifts Bayer sites to the cropped origin,
      // but leaves X-Trans absolute (rawspeed/common/RawImage.cpp:191-196)
      const auto filters = raw->cfa.getDcrawFilter ();
      for (int i = 0; i < 4; ++i)
        {
          const auto x = (i ^ crop.x) & 1, y = ((i >> 1) ^ crop.y) & 1;
          // calibration planes of four-color cameras follow the dcraw
          // numbering
          f.cfa.sites[i] = four ? (filters >> (2 * (x + 2 * y))) & 3
                                : std::uint8_t (raw->cfa.getColorAt (x, y));
        }
    }
  else if (cell.x == 6 && cell.y == 6)
    {
      f.decoder = image_decoder::xtrans;
      auto &sites = f.xtrans.emplace ();
      for (int i = 0; i < 36; ++i)
        sites[i] = std::uint8_t (raw->cfa.getColorAt (i % 6, i / 6));
    }
  else
    throw std::invalid_argument ("unsupported sensor pattern");

  if (!mono)
    {
      if (four && !m.wbCoeffs)
        throw std::invalid_argument ("invalid four-color sensor calibration");
      if (m.colorMatrix.size () >= 9)
        {
          auto &matrix = f.xyz_to_camera.emplace ();
          for (int i = 0; i < 9; ++i)
            matrix[i] = float (m.colorMatrix[i]);
        }
      if (m.wbCoeffs)
        {
          auto &neutral = f.as_shot_neutral.emplace ();
          for (int i = 0; i < 3; ++i)
            neutral[i] = (*m.wbCoeffs)[1] / (*m.wbCoeffs)[i];
        }
      if (four)
        {
          auto &fourth = f.fourth.emplace ();
          for (int i = 0; i < 3; ++i)
            fourth.xyz[i] = float (m.colorMatrix[9 + i]);
          fourth.neutral = (*m.wbCoeffs)[1] / (*m.wbCoeffs)[3];
        }
    }
  const auto bind = [&]<typename T> (T *start) -> decoded_image
    {
      const auto stride = raw->pitch / int (sizeof (T));
      if (linear)
        {
          if (ctx.admit)
            ctx.admit (std::size_t (full.x) * full.y * 4 * sizeof (float));
          auto pixels = unpack_samples<T> (
              f.full, { start, std::size_t (stride) * full.y }, raw->getCpp (),
              1.f, { .row_stride = stride, .padding = raw->getCpp () == 4 });
          return { ctx.source.id (), std::move (f), std::move (pixels) };
        }
      std::shared_ptr<T[]> samples (std::make_shared<rawspeed::RawImage> (raw),
                                    start);
      auto buffer = sample_buffer<T>::borrow (
          samples, std::size_t (stride) * full.y, stride, f.full,
          { color_model::none, channel_role::sensor });
      return { ctx.source.id (), std::move (f), std::move (buffer) };
    };
  if (floating)
    return bind (&raw->getF32DataAsUncroppedArray2DRef () (0, 0));
  return bind (&raw->getU16DataAsUncroppedArray2DRef () (0, 0));
}
#endif

decoded_image
_read ([[maybe_unused]] const decode_context &ctx)
{
#if defined(DT_RAWSPEED) || defined(DT_LIBRAW)
  auto file
      = Exiv2::ImageFactory::open (ctx.bytes ().data (), ctx.bytes ().size ());
  file->readMetadata ();
  input_facts f{};
  f.decoder = image_decoder::bayer;
  f.quality = ctx.quality;
  _metadata (file->exifData (), f);
  if (ctx.quality == decode_quality::camera_preview)
    return _preview (ctx, *file, f);

  auto decoded = [&] () -> decoded_image
    {
#ifdef DT_RAWSPEED
      if (!_cr3 (ctx.bytes ()) && ctx.bytes ().size () <= INT_MAX)
        {
          const auto &cameras = _cameras ();
          std::unique_ptr<rawspeed::RawDecoder> decoder;
          try
            {
              rawspeed::RawParser parser (rawspeed::Buffer (
                  ctx.bytes ().data (), ctx.bytes ().size ()));
              decoder = parser.getDecoder (&cameras);
              decoder->failOnUnknown = true;
              decoder->checkSupport (&cameras);
            }
          catch (const rawspeed::RawspeedException &)
            {
#ifndef DT_LIBRAW
              throw;
#else
              decoder.reset ();
#endif
            }
          if (decoder)
            return _sensor (ctx, *decoder, std::move (f), *file);
        }
#endif
#ifdef DT_LIBRAW
      return decode_libraw (ctx, std::move (f));
#else
      throw std::invalid_argument ("camera requires LibRaw");
#endif
    }();

  auto &facts = decoded.facts;
  const auto &tags = file->exifData ();
  const bool dng
      = tags.findKey (Exiv2::ExifKey ("Exif.Image.DNGVersion")) != tags.end ();
  if (facts.floating_raw || (dng && facts.kind () == input_kind::linear_raw))
    _dng_levels (tags, facts);
  validate_mosaic (facts);
  if (facts.fuji_rotation_pos
      && (facts.fuji_rotation_pos < 3
          || facts.fuji_rotation_pos > facts.active.width - 3))
    throw std::invalid_argument ("invalid SuperCCD dimensions");
  for (const auto &tag : file->exifData ())
    if ((tag.tag () == 51022
         || (tag.tag () == 51009 && facts.mosaic ()
             && facts.traits ().color_sensor ()))
        && tag.typeId () == Exiv2::undefined)
      {
        if (ctx.admit)
          ctx.admit (tag.size ());
        std::vector<Exiv2::byte> bytes (tag.size ());
        tag.copy (bytes.data (), Exiv2::bigEndian);
        read_gain_maps (facts, bytes, ctx.admit,
                        tag.tag () == 51009 ? gain_stage::sensor
                                            : gain_stage::rgb);
      }
  if (facts.decoder == image_decoder::monochrome)
    return decoded;
  // a library fills in zeros for what the file or its camera list lacks
  if (auto &n = facts.as_shot_neutral;
      n
      && !std::ranges::all_of (*n, [] (float v)
                                 { return v > 0 && std::isfinite (v); }))
    n.reset ();
  if (auto &m = facts.xyz_to_camera;
      m
      && (!std::ranges::all_of (*m, [] (float v) { return std::isfinite (v); })
          || std::ranges::all_of (*m, [] (float v) { return v == 0; })))
    m.reset ();
  if (facts.fourth && !(facts.as_shot_neutral && facts.xyz_to_camera))
    throw std::invalid_argument ("invalid four-color sensor calibration");
  if (!facts.fourth && dng)
    read_calibration (facts, *file);
  return decoded;
#else
  throw std::invalid_argument ("camera decoders disabled");
#endif
}
}

std::optional<decoded_image>
embedded_preview (const pinned_source &source, const input_facts &original,
                  const decode_admission &admit)
{
  try
    {
      if (original.raw ())
        return decode_source (source, decode_quality::camera_preview, {},
                              admit);
      const auto bytes = source.bytes ();
      auto file = Exiv2::ImageFactory::open (bytes.data (), bytes.size ());
      file->readMetadata ();
      return _preview ({ source, decode_quality::camera_preview, {}, admit },
                       *file, original);
    }
  catch (const Exiv2::Error &)
    {
      return {};
    }
  catch (const std::invalid_argument &)
    {
      return {};
    }
}

bool
canonical_camera (input_facts &facts)
{
#ifdef DT_RAWSPEED
  if (const auto *model = _cameras ().getCamera (facts.make, facts.model))
    {
      facts.make = model->canonical_make;
      facts.model = model->canonical_model;
      return true;
    }
#else
  (void)facts;
#endif
  return false;
}

extern const decoder rawspeed_decoder{ _matches, _read };
}
