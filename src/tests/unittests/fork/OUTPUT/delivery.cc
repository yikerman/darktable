/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "develop/render/delivery.h"
#include "imageio/edited_export.h"
#include "imageio/input.h"
#include "tests/unittests/fork/INPUT/fixtures.h"
#include "tests/unittests/fork/support/profile.h"
#include <lcms2.h>

#include <cmath>
#include <cstdio>

using namespace dt;

static bool _near(float x, float y, float tolerance = .00001f)
{
  return std::abs(x - y) <= tolerance;
}

static bound_target _target(dt_colorspaces_color_profile_type_t type, float peak = 203)
{
  return bind_target({type, "", DT_INTENT_RELATIVE_COLORIMETRIC, 1, peak});
}

static request_ptr _request(const bound_target &target, pixel_rect area, precision depth = precision::f32,
                            std::optional<display_targets> display = {})
{
  const pinned_source original(std::array<std::uint8_t, 1>{1});
  revision_resources available;
  available.originals.emplace(original.id(), original);
  edit image{};
  image.source = original.id();
  image.working = DT_COLORSPACE_LIN_REC2020;
  render_options options{area};
  options.depth = depth;
  options.display = display;
  if(!display && target.model == color_model::cmyk) options.format = {color_model::cmyk, channel_role::ink};
  return capture_request(std::make_shared<const edit>(image), available, options, target);
}

static image_buffer _ramp()
{
  auto image = image_buffer::allocate({1,2,11,3}, {color_model::rgb, channel_role::alpha});
  constexpr float gray[]{0, .01f, .18f, 1, 2, 1000.f / 203, 10000.f / 203, .1845f, 0};
  for(int i = 0; i < 9; ++i)
  {
    for(int c = 0; c < 3; ++c) image(i+2, 3, c) = gray[i];
    image(i+2, 3, 3) = .375f;
  }
  image(10, 3, 0) = 1;
  return image.crop({2,3,9,1});
}

static int _transfers(const image_buffer &ramp)
{
  // ST 2084 and BT.2100 OETF on neutral light at a 203 nit reference white
  constexpr float pq[]{.000000731f, .18909350f, .41089675f, .58068888f, .65417583f, .75182710f, 1};
  constexpr float hlg[]{0, .13082296f, .43622865f, .74987737f, .86073448f, 1, 1};
  for(auto type : {DT_COLORSPACE_PQ_REC2020, DT_COLORSPACE_PQ_P3, DT_COLORSPACE_HLG_REC2020, DT_COLORSPACE_HLG_P3})
  {
    const auto target = _target(type, 1000);
    const auto encoded = deliver_pixels(*_request(target, ramp.bounds()), {ramp, {}});
    const auto &pixels = std::get<image_buffer>(encoded.pixels);
    const bool narrow = type == DT_COLORSPACE_PQ_P3 || type == DT_COLORSPACE_HLG_P3;
    const bool absolute = type == DT_COLORSPACE_PQ_REC2020 || type == DT_COLORSPACE_PQ_P3;
    if(encoded.icc || encoded.cicp != cicp_tags{narrow ? 12 : 9, absolute ? 16 : 18}) return 1;
    for(int i = 0; i < 7; ++i)
    {
      for(int c = 0; c < 3; ++c)
        if(!_near(pixels(i+2, 3, c), absolute ? pq[i] : hlg[i], .000025f)) return 2;
      if(pixels(i+2, 3, 3) != .375f) return 3;
    }
  }
  const auto sdr = _target(DT_COLORSPACE_SRGB), hdr = _target(DT_COLORSPACE_PQ_REC2020, 1000);
  const auto low = apply_sigmoid_ratio(ramp, sdr);
  const auto high = apply_sigmoid_ratio(ramp, hdr);
  if(!_near(low(2,3), .000152f) || !_near(high(2,3), .000152f)
     || !_near(low(9,3), .1845f) || !_near(high(9,3), .1845f)
     || !(low(8,3) < 1 && high(8,3) > 4 && high(8,3) < 1000.f/203)
     || high(10,3,3) != .375f) return 4;

  // large film powers used to overflow both the numerator and denominator
  for(float black : {0.f, .15f})
    for(float skew : {-1.f, 1.f})
    {
      const auto edge = apply_sigmoid_ratio(ramp, sdr, {10.f, skew, .2f, black});
      if(!_near(edge(2,3), black) || !_near(edge(9,3), .1845f)
         || !(edge(8,3) >= .1845f && edge(8,3) <= .2f)) return 14;
    }

  const auto flags = gamut_flags(ramp, DT_COLORSPACE_LIN_REC2020, sdr);
  if(flags.format().role != channel_role::gamut || flags.channels() != 1
     || flags(2,3) != int(gamut_flag::dark) || flags(5,3) != int(gamut_flag::inside)
     || flags(6,3) != int(gamut_flag::bright)) return 5;
  auto chroma = _ramp();
  chroma(10,3) = .5f;
  if(gamut_flags(chroma, DT_COLORSPACE_LIN_REC2020, sdr)(10,3) != int(gamut_flag::saturated)) return 6;

  for(auto type : {DT_COLORSPACE_SRGB, DT_COLORSPACE_SRGB_TRC_REC2020, DT_COLORSPACE_REC709,
                   DT_COLORSPACE_ADOBERGB, DT_COLORSPACE_PROPHOTO_RGB, DT_COLORSPACE_DISPLAY_P3})
  {
    const auto delivered = deliver_pixels(*_request(_target(type), ramp.bounds()), {ramp, {}});
    if(!delivered.icc || delivered.icc->id() != builtin_icc(type).id()) return 7;
    const auto &p = std::get<image_buffer>(delivered.pixels);
    if(!_near(p(5,3), 1, .0005f) || p(4,3,3) != .375f) return 8;
    if(type == DT_COLORSPACE_PROPHOTO_RGB && !_near(p(6,3), 2, .0005f)) return 9;
  }
  return 0;
}

static int _profiles(const image_buffer &ramp)
{
  const dt_color_target_t file{DT_COLORSPACE_FILE, "screen.icc", DT_INTENT_RELATIVE_COLORIMETRIC, 1, 203};
  const auto first = bind_target(file, builtin_icc(DT_COLORSPACE_SRGB));
  const auto second = bind_target(file, linear_icc(DT_COLORSPACE_LIN_REC709));
  const auto pending = _request(first, ramp.bounds());
  const auto linear = deliver_pixels(*_request(second, ramp.bounds()), {ramp, {}});
  const auto encoded = deliver_pixels(*pending, {ramp, {}});
  if(linear.icc->id() == encoded.icc->id() || encoded.cicp || encoded.icc->id() != first.profile->id()) return 10;
  const auto &light = std::get<image_buffer>(linear.pixels);
  const auto &signal = std::get<image_buffer>(encoded.pixels);
  if(!_near(signal(4,3), .46135613f, .0005f) || !_near(light(4,3), .18f, .0005f)
     || signal(6,3) != 1 || !_near(light(6,3), 2, .0005f)) return 11;

  const auto view = _request(_target(DT_COLORSPACE_LIN_REC2020), ramp.bounds(), precision::f32,
                             display_targets{first, {}});
  const auto frame = make_frame(*view, {ramp, {}});
  if(frame.encoding != DT_COLORSPACE_LIN_REC2020 || frame.pixels(4,3,3) != .375f
     || !_near(encode_frame(frame)(4,3), signal(4,3))) return 12;

  const auto hdr = _request(second, ramp.bounds(), precision::f32,
                            display_targets{_target(DT_COLORSPACE_LIN_REC2020, 1000), {}});
  if(!_near(make_frame(*hdr, {ramp, {}}).pixels(6,3), 2, .0005f)) return 15;

  try { deliver_pixels(*view, {ramp, {}}); return 13; }
  catch(const std::invalid_argument &) {}
  return 0;
}

// tiny bidirectional ICC LUT with a tinted paper white, independent K,
// and a fixed compressed gamut. missing A2B must make proofing fail.
static pinned_asset _press(bool reverse)
{
  std::unique_ptr<void, decltype(&cmsCloseProfile)> profile(cmsCreateProfilePlaceholder(nullptr), cmsCloseProfile);
  auto p = profile.get();
  cmsSetProfileVersion(p, 2.4);
  cmsSetDeviceClass(p, cmsSigOutputClass);
  cmsSetColorSpace(p, cmsSigCmykData);
  cmsSetPCS(p, cmsSigLabData);
  const cmsCIEXYZ white{.84, .89, .64};
  if(!cmsWriteTag(p, cmsSigMediaWhitePointTag, &white)) throw std::runtime_error("white point");
  const cmsUInt16Number b2a[]{
    42000, 18000, 48000, 62000, 42000, 18000, 15000, 62000,
    18000, 42000, 48000, 62000, 18000, 42000, 15000, 62000,
    24000,     0, 27000,  1200, 24000,     0,     0,  1200,
        0, 24000, 27000,  1200,     0, 24000,     0,  1200
  };
  const cmsUInt16Number a2b[]{
    63000, 32768, 32768, 5500, 32768, 32768, 55000, 32768, 19000, 5100, 32768, 31000,
    55000, 46000, 32768, 5100, 34000, 32768, 49000, 46000, 19000, 4800, 34000, 31000,
    55000, 19000, 32768, 5100, 31000, 32768, 49000, 19000, 19000, 4800, 31000, 31000,
    49000, 32768, 32768, 4800, 32768, 32768, 43000, 32768, 19000, 4500, 32768, 31000
  };
  const auto table = [&](int n, int m, const cmsUInt16Number *data, cmsTagSignature tag) {
    std::unique_ptr<cmsPipeline, decltype(&cmsPipelineFree)> lut(cmsPipelineAlloc(nullptr, n, m), cmsPipelineFree);
    if(!cmsPipelineInsertStage(lut.get(), cmsAT_END, cmsStageAllocCLut16bit(nullptr, 2, n, m, data))
       || !cmsWriteTag(p, tag, lut.get())) throw std::runtime_error("ICC fixture");
  };
  table(3, 4, b2a, cmsSigBToA0Tag);
  cmsLinkTag(p, cmsSigBToA1Tag, cmsSigBToA0Tag);
  if(reverse)
  {
    table(4, 3, a2b, cmsSigAToB0Tag);
    cmsLinkTag(p, cmsSigAToB1Tag, cmsSigAToB0Tag);
  }
  cmsUInt32Number n = 0;
  if(!cmsSaveProfileToMem(p, nullptr, &n)) throw std::runtime_error("ICC fixture size");
  std::vector<std::uint8_t> bytes(n);
  if(!cmsSaveProfileToMem(p, bytes.data(), &n)) throw std::runtime_error("ICC fixture data");
  return pinned_asset(bytes);
}

template<typename T>
static int _separation(const image_buffer &ramp, const bound_target &target)
{
  constexpr bool bytes = sizeof(T) == 1;
  const auto request = _request(target, ramp.bounds(), bytes ? precision::u8 : precision::u16);
  const auto out = deliver_pixels(*request, {ramp, {}});
  const auto &inks = std::get<sample_buffer<T>>(out.pixels);
  if(!out.icc || out.cicp || out.icc->id() != target.profile->id()
     || inks.format() != sample_format{color_model::cmyk, channel_role::ink}) return 20;
  const auto source = linear_icc(DT_COLORSPACE_LIN_REC2020);
  auto original = cmsOpenProfileFromMem(source.bytes().data(), source.bytes().size());
  auto press = cmsOpenProfileFromMem(out.icc->bytes().data(), out.icc->bytes().size());
  auto direct = cmsCreateTransform(original, TYPE_RGBA_FLT, press, bytes ? TYPE_CMYK_8 : TYPE_CMYK_16,
                                   target.settings.intent, cmsFLAGS_NOCACHE
                                   | (target.settings.bpc ? cmsFLAGS_BLACKPOINTCOMPENSATION : 0));
  if(!direct || !cmsIsCLUT(press, target.settings.intent, LCMS_USED_AS_OUTPUT)) return 21;
  T expected[9 * 4]{};
  cmsDoTransform(direct, &ramp(2, 3), expected, 9);
  cmsDeleteTransform(direct);
  cmsCloseProfile(press);
  cmsCloseProfile(original);
  for(int x = 0; x < 9; ++x)
    for(int c = 0; c < 4; ++c)
      if(inks(2+x, 3, c) != expected[4*x+c])
      {
        std::fprintf(stderr, "CMYK %u bit x%d c%d: got %d expected %d\n",
                     unsigned(sizeof(T) * 8), x, c, inks(2+x, 3, c), expected[4*x+c]);
        return 22;
      }
  return 0;
}

static int _proof(const image_buffer &ramp, const pinned_asset &asset)
{
  const dt_color_target_t printer{DT_COLORSPACE_FILE, "ink.icc", DT_INTENT_PERCEPTUAL, 0, 203};
  const auto print = bind_target(printer, asset);
  if(print.model != color_model::cmyk) return 23;
  if(int e = _separation<std::uint16_t>(ramp, print)) return e;
  if(int e = _separation<std::uint8_t>(ramp, print)) return e;
  auto relative = printer;
  relative.intent = DT_INTENT_RELATIVE_COLORIMETRIC;
  relative.bpc = 1;
  if(cmsHPROFILE p = cmsOpenProfileFromMem(asset.bytes().data(), asset.bytes().size()))
  {
    const bool supported = cmsIsIntentSupported(p, relative.intent, LCMS_USED_AS_OUTPUT);
    cmsCloseProfile(p);
    if(supported)
      if(int e = _separation<std::uint16_t>(ramp, bind_target(relative, asset))) return e;
  }
  try { deliver_pixels(*_request(print, ramp.bounds()), {ramp, {}}); return 24; }
  catch(const std::invalid_argument &) {}

  const auto monitor = _target(DT_COLORSPACE_LIN_REC2020);
  const auto proof = [&](bool paper) {
    const auto request = _request(monitor, ramp.bounds(), precision::f32, display_targets{monitor, print, paper});
    return make_frame(*request, {ramp, {}});
  };
  const auto white = proof(false);
  const auto paper = proof(true);
  if(white.pixels(4,3,3) != .375f || paper.pixels(4,3,3) != .375f
     || white.encoding != DT_COLORSPACE_LIN_REC2020 || white.delivery != monitor) return 25;
  if(_near(white.pixels(5,3), paper.pixels(5,3)) && _near(white.pixels(2,3), paper.pixels(2,3))) return 26;
  const auto flags = gamut_flags(ramp, DT_COLORSPACE_LIN_REC2020, print);
  if(flags(2,3) != int(gamut_flag::dark) || flags(6,3) != int(gamut_flag::bright)
     || flags(10,3) != int(gamut_flag::saturated)) return 27;

  cases::profile paths;
  const auto source_path = paths.home / "chart.tif";
  cases::write_chart(source_path, 1, true, linear_icc(DT_COLORSPACE_LIN_REC2020).bytes());
  const auto original = pinned_source::read(source_path).value();
  edit image{};
  image.source = original.id();
  image.working = DT_COLORSPACE_LIN_REC2020;
  auto root = std::make_shared<const edit>(image);
  revision_resources resources;
  resources.originals.emplace(image.source, original);
  render_options options{{0,0,5,3}};
  options.depth = precision::u16;
  options.format = {color_model::cmyk, channel_role::ink};
  const auto output = paths.output / "ink.tif";
  auto export_job = pin_export(root, resources, options, {output}, print);
  if(deliver_file(export_job).status != file_status::delivered) return 28;
  std::unique_ptr<TIFF, decltype(&TIFFClose)> file(TIFFOpen(output.c_str(), "r"), TIFFClose);
  std::uint16_t photometric, inkset, channels, bits;
  std::uint32_t length;
  void *profile;
  if(!file || !TIFFGetField(file.get(), TIFFTAG_PHOTOMETRIC, &photometric) || photometric != PHOTOMETRIC_SEPARATED
     || !TIFFGetField(file.get(), TIFFTAG_INKSET, &inkset) || inkset != INKSET_CMYK
     || !TIFFGetField(file.get(), TIFFTAG_SAMPLESPERPIXEL, &channels) || channels != 4
     || !TIFFGetField(file.get(), TIFFTAG_BITSPERSAMPLE, &bits) || bits != 16
     || !TIFFGetField(file.get(), TIFFTAG_ICCPROFILE, &length, &profile)
     || pinned_asset(std::span(static_cast<const std::uint8_t *>(profile), length)).id() != asset.id()) return 29;
  std::uint16_t row[5 * 4];
  if(TIFFReadScanline(file.get(), row, 0) < 0) return 30;
  const auto decoded = decode_source(original, decode_quality::full, image.working);
  const auto expected = deliver_pixels(*export_job.request, {decoded.rgb(), {}});
  const auto &codes = std::get<sample_buffer<std::uint16_t>>(expected.pixels);
  for(int i = 0; i < 20; ++i) if(row[i] != codes(i/4, 0, i%4)) return 31;

  const auto bad = paths.output / "unsupported.tif";
  options.format = {color_model::rgb, channel_role::alpha};
  auto unsupported = pin_export(root, resources, options, {bad}, print);
  if(deliver_file(unsupported).status != file_status::failed || std::filesystem::exists(bad)) return 32;
  return 0;
}

int main(int argc, char **argv)
{
  const auto ramp = _ramp();
  if(int e = _transfers(ramp)) return e;
  if(int e = _profiles(ramp)) return e;
  if(int e = _proof(ramp, argc > 1 ? pinned_asset::read(argv[1]).value() : _press(true))) return e;
  const auto one_way = bind_target({DT_COLORSPACE_FILE, "lut", DT_INTENT_PERCEPTUAL, 0, 203}, _press(false));
  const auto monitor = _target(DT_COLORSPACE_LIN_REC2020);
  auto missing = _request(monitor, ramp.bounds(), precision::f32, display_targets{monitor, one_way});
  try { make_frame(*missing, {ramp, {}}); return 33; }
  catch(const std::invalid_argument &) {}
}
