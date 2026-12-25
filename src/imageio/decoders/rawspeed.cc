/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "imageio/decoders/raw.h"
#include "imageio/decoders/dng.h"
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
int rawspeed_get_number_of_processor_cores() { return 1; }
#endif

namespace dt
{
namespace
{
bool _cr3(encoded_bytes b)
{
  return b.size() >= 12 && !std::memcmp(b.data() + 4, "ftypcrx ", 8);
}

bool _matches(encoded_bytes b)
{
  using enum Exiv2::ImageType;
  if(b.size() < 8) return false;
  if(_cr3(b)) return true;
  switch(Exiv2::ImageFactory::getType(b.data(), b.size()))
  {
    case cr2: case crw: case orf: case rw2: case raf: case mrw:
    case arw: case nef: case sr2: case srw: case pef: return true;
    case dng: case tiff: break;
    default: return false;
  }

  // ordinary TIFFs can have a camera make, and a vendor TIFF can start with
  // a perfectly decodable RGB preview. identify its actual sensor directory.
  auto image = Exiv2::ImageFactory::open(b.data(), b.size());
  image->readMetadata();
  const auto &tags = image->exifData();
  const bool digital_negative = tags.findKey(Exiv2::ExifKey("Exif.Image.DNGVersion")) != tags.end();
  for(const auto &tag : tags)
  {
    if(tag.tag() != 0x0106 || !tag.count() || tag.toInt64() != 32803) continue;
    if(!digital_negative) return true;
    const auto field = [&](const char *name) {
      const auto it = tags.findKey(Exiv2::ExifKey("Exif." + tag.groupName() + "." + name));
      return it == tags.end() ? 0 : it->toInt64();
    };
    // the TIFF reader handles uncompressed 16-bit Bayer DNGs, including
    // their embedded JPEG, per-site black levels and nonzero active origins
    return field("BitsPerSample") != 16 || field("Compression") == 7;
  }
  return false;
}

#if defined(DT_RAWSPEED) || defined(DT_LIBRAW)
void _metadata(const Exiv2::ExifData &tags, input_facts &f)
{
  const auto tag = [&](const char *name) { return tags.findKey(Exiv2::ExifKey(name)); };
  if(auto v = tag("Exif.Image.Make"); v != tags.end()) f.make = v->toString();
  if(auto v = tag("Exif.Image.Model"); v != tags.end()) f.model = v->toString();
  auto direction = tag("Exif.Image.Orientation");
  if(direction == tags.end()) direction = tag("Exif.PanasonicRaw.Orientation");
  if(direction != tags.end())
  {
    const auto orientation = direction->toInt64();
    // Canon EOS 40D records zero when auto rotation is disabled
    if(orientation < 0 || orientation > 8) throw std::invalid_argument("invalid camera orientation");
    if(orientation) f.exif_orientation = int(orientation);
  }
  if(auto v = tag("Exif.Photo.ExposureBiasValue"); v != tags.end()) f.camera_bias = v->toFloat();
  if(auto v = tag("Exif.Photo.ISOSpeedRatings"); v != tags.end()) f.iso = v->toFloat();
  if(!(f.iso >= 0 && std::isfinite(f.iso))) throw std::invalid_argument("invalid camera ISO");
  if(auto v = tag("Exif.Image.BaselineExposure"); v != tags.end()) f.baseline_exposure = v->toFloat();
  if(!std::isfinite(f.camera_bias) || !std::isfinite(f.baseline_exposure))
    throw std::invalid_argument("invalid camera exposure");
}

decoded_image _preview(const decode_context &ctx, const Exiv2::Image &file, const input_facts &camera)
{
  const Exiv2::PreviewManager previews(file);
  const auto sizes = previews.getPreviewProperties();
  const auto jpeg = std::find_if(sizes.rbegin(), sizes.rend(), [](const auto &p) {
    return p.mimeType_ == "image/jpeg";
  });
  if(jpeg == sizes.rend()) throw std::invalid_argument("no embedded JPEG");
  if(ctx.admit) ctx.admit(2 * std::size_t(jpeg->size_));
  const auto preview = previews.getPreviewImage(*jpeg);
  if(preview.size() < 3 || std::memcmp(preview.pData(), "\xff\xd8\xff", 3))
    throw std::invalid_argument("invalid embedded JPEG");
  const pinned_source data(encoded_bytes{preview.pData(), preview.size()});
  auto result = decode_source(data, decode_quality::full, ctx.working, ctx.admit);
  auto &f = result.facts;
  result.source = ctx.source.id();
  f.quality = ctx.quality;
  f.decoder = image_decoder::camera_jpeg;
  f.make = camera.make;
  f.model = camera.model;
  f.camera_bias = camera.camera_bias;
  if(f.exif_orientation == 1 && camera.exif_orientation != 1)
  {
    f.exif_orientation = camera.exif_orientation;
    const grid_map map(f.full, f.exif_orientation);
    auto oriented = image_buffer::allocate(map.bounds(), result.rgb().format());
    if(dt_hl_reorient_cpu(result.rgb().raw(), map.transpose, map.x0, map.y0, map.dx, map.dy, oriented.raw()))
      throw std::runtime_error("preview orientation failed");
    result.pixels = std::move(oriented);
  }
  return result;
}
#endif

#ifdef DT_RAWSPEED
const rawspeed::CameraMetaData &_cameras()
{
  static const auto cameras = [] {
    const auto dir = std::filesystem::read_symlink("/proc/self/exe").parent_path();
    const auto xml = "share/darktable/rawspeed/cameras.xml";
    const auto path = std::filesystem::exists(dir / xml) ? dir / xml : dir.parent_path() / xml;
    return rawspeed::CameraMetaData(path.c_str());
  }();
  return cameras;
}

decoded_image _sensor(const decode_context &ctx, rawspeed::RawDecoder &decoder, input_facts f,
                      const Exiv2::Image &header)
{
  // RawSpeed exposes the actual pitch only after unpack. Admit the header's
  // sensor dimensions up front, then account for any extra optical margins.
  std::size_t reserved = 0;
  if(ctx.admit)
  {
    const auto &tags = header.exifData();
    auto width = std::int64_t(header.pixelWidth()), height = std::int64_t(header.pixelHeight());
    if(auto info = tags.findKey(Exiv2::ExifKey("Exif.Canon.SensorInfo")); info != tags.end() && info->count() > 2)
    {
      width = info->toInt64(1);
      height = info->toInt64(2);
    }
    for(const auto &tag : tags)
    {
      if(tag.tag() == 0x0100 && tag.count()) width = std::max(width, tag.toInt64());
      if(tag.tag() == 0x0101 && tag.count()) height = std::max(height, tag.toInt64());
    }
    if(width <= 0 || height <= 0 || width > INT_MAX / 2 / height)
      throw std::invalid_argument("unknown or invalid sensor dimensions");
    reserved = std::size_t(width) * height * 2;
    ctx.admit(reserved);
  }

  decoder.interpolateBadPixels = false;
  decoder.applyStage1DngOpcodes = false;
  decoder.fujiRotate = false;
  decoder.decodeRaw();
  decoder.decodeMetaData(&_cameras());
  auto raw = decoder.mRaw;
  if(const auto errors = raw->getErrors(); !errors.empty())
    throw std::invalid_argument(errors.front());
  if(!raw->isCFA || raw->getCpp() != 1 || raw->getDataType() != rawspeed::RawImageType::UINT16)
    throw std::invalid_argument("expected an integer sensor mosaic");

  const auto full = raw->getUncroppedDim(), crop = raw->getCropOffset();
  f.backend = raw_backend::rawspeed;
  f.full = {0, 0, full.x, full.y};
  f.active = {crop.x, crop.y, raw->dim.x, raw->dim.y};
  if(ctx.admit && std::size_t(raw->pitch) * full.y > reserved)
    ctx.admit(std::size_t(raw->pitch) * full.y - reserved);

  const auto &m = raw->metadata;
  if(!m.canonical_make.empty()) f.make = m.canonical_make;
  if(!m.canonical_model.empty()) f.model = m.canonical_model;
  if(!raw->whitePoint || !m.wbCoeffs || m.colorMatrix.size() != 9)
    throw std::invalid_argument("missing three-color camera calibration");
  f.white = *raw->whitePoint;
  if(raw->blackLevelSeparate)
    std::ranges::copy(raw->blackLevelSeparateStorage, f.black.begin());
  else f.black.fill(raw->blackLevel);

  const auto cell = raw->cfa.getSize();
  if(cell.x == 2 && cell.y == 2)
  {
    // RawImageData::subFrame shifts Bayer sites to the cropped origin,
    // but leaves X-Trans absolute (rawspeed/common/RawImage.cpp:191-196)
    for(int i = 0; i < 4; ++i)
      f.cfa.sites[i] = std::uint8_t(raw->cfa.getColorAt((i ^ crop.x) & 1, ((i >> 1) ^ crop.y) & 1));
  }
  else if(cell.x == 6 && cell.y == 6)
  {
    f.decoder = image_decoder::xtrans;
    auto &sites = f.xtrans.emplace();
    for(int i = 0; i < 36; ++i) sites[i] = std::uint8_t(raw->cfa.getColorAt(i % 6, i / 6));
  }
  else throw std::invalid_argument("unsupported sensor pattern");

  f.calibration_illuminant = 21;
  auto &matrix = f.xyz_to_camera.emplace();
  for(int i = 0; i < 9; ++i) matrix[i] = float(m.colorMatrix[i]);
  auto &neutral = f.as_shot_neutral.emplace();
  for(int i = 0; i < 3; ++i) neutral[i] = (*m.wbCoeffs)[1] / (*m.wbCoeffs)[i];

  auto data = raw->getU16DataAsUncroppedArray2DRef();
  const auto stride = raw->pitch / int(sizeof(std::uint16_t));
  std::shared_ptr<std::uint16_t[]> samples(std::make_shared<rawspeed::RawImage>(raw), &data(0, 0));
  auto buffer = sample_buffer<std::uint16_t>::borrow(samples, std::size_t(stride) * full.y, stride, f.full,
                                                     {color_model::none, channel_role::sensor});
  return {ctx.source.id(), std::move(f), std::move(buffer)};
}
#endif

decoded_image _read([[maybe_unused]] const decode_context &ctx)
{
#if defined(DT_RAWSPEED) || defined(DT_LIBRAW)
  auto file = Exiv2::ImageFactory::open(ctx.bytes().data(), ctx.bytes().size());
  file->readMetadata();
  input_facts f{};
  f.decoder = image_decoder::bayer;
  f.quality = ctx.quality;
  _metadata(file->exifData(), f);
  if(ctx.quality == decode_quality::camera_preview) return _preview(ctx, *file, f);

  auto decoded = [&]() -> decoded_image {
#ifdef DT_RAWSPEED
    if(!_cr3(ctx.bytes()) && ctx.bytes().size() <= INT_MAX)
    {
      const auto &cameras = _cameras();
      std::unique_ptr<rawspeed::RawDecoder> decoder;
      try
      {
        rawspeed::RawParser parser(rawspeed::Buffer(ctx.bytes().data(), ctx.bytes().size()));
        decoder = parser.getDecoder(&cameras);
        decoder->failOnUnknown = true;
        decoder->checkSupport(&cameras);
      }
      catch(const rawspeed::RawspeedException &)
      {
#ifndef DT_LIBRAW
        throw;
#else
        decoder.reset();
#endif
      }
      if(decoder) return _sensor(ctx, *decoder, std::move(f), *file);
    }
#endif
#ifdef DT_LIBRAW
    return decode_libraw(ctx, std::move(f));
#else
    throw std::invalid_argument("camera requires LibRaw");
#endif
  }();

  auto &facts = decoded.facts;
  validate_mosaic(facts);
  for(const auto &tag : file->exifData())
    if(tag.tag() == 51022 && tag.typeId() == Exiv2::undefined)
    {
      if(ctx.admit) ctx.admit(tag.size());
      std::vector<Exiv2::byte> bytes(tag.size());
      tag.copy(bytes.data(), Exiv2::bigEndian);
      read_post_gain(facts, bytes, ctx.admit);
    }
  if(!std::ranges::all_of(*facts.as_shot_neutral, [](float n) { return n > 0 && std::isfinite(n); })
     || !std::ranges::all_of(*facts.xyz_to_camera, [](float n) { return std::isfinite(n); })
     || std::ranges::all_of(*facts.xyz_to_camera, [](float n) { return n == 0; }))
    throw std::invalid_argument("invalid camera calibration");
  return decoded;
#else
  throw std::invalid_argument("camera decoders disabled");
#endif
}
}

extern const decoder rawspeed_decoder{_matches, _read};
}
