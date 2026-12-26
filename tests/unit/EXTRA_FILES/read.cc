/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "codecs/decoders/decoder.h"
#include "codecs/input.h"
#include "runtime/photo.h"
#include "session/prepare_import.h"
#include "tests/unit/support/profile.h"

#ifdef DT_TEST_WEBP
#include <webp/encode.h>
#include <webp/mux.h>
#endif
#ifdef DT_TEST_J2K
#include <openjpeg.h>
#endif

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <lcms2.h>

using namespace dt;
using bytes = std::vector<std::uint8_t>;
namespace fs = std::filesystem;

static void
_check (bool ok, int line)
{
  if (!ok)
    throw std::runtime_error ("input check at line " + std::to_string (line));
}
#define CHECK(...) _check (bool (__VA_ARGS__), __LINE__)

[[maybe_unused]] static constexpr std::uint8_t exif[]{
  'I', 'I', 42, 0, 8, 0, 0, 0, 1, 0, 0x12, 1, 3,
  0,   1,   0,  0, 0, 6, 0, 0, 0, 0, 0,    0, 0
};

static bool
_near (float a, float b)
{
  return std::abs (a - b) < .0001f;
}

static bool
_rejects (auto call)
{
  try
    {
      call ();
    }
  catch (const std::exception &)
    {
      return true;
    }
  return false;
}

#if defined(DT_TEST_J2K) || defined(DT_TEST_MAGICK)
static pinned_asset
_ink_profile ()
{
  const std::unique_ptr<void, decltype (&cmsCloseProfile)> p (
      cmsCreateProfilePlaceholder (nullptr), cmsCloseProfile);
  cmsSetProfileVersion (p.get (), 2.4);
  cmsSetDeviceClass (p.get (), cmsSigOutputClass);
  cmsSetColorSpace (p.get (), cmsSigCmykData);
  cmsSetPCS (p.get (), cmsSigLabData);
  CHECK (cmsWriteTag (p.get (), cmsSigMediaWhitePointTag, cmsD50_XYZ ()));
  // neutral test press where only the final ink channel changes lightness
  cmsUInt16Number table[16][3]{};
  for (unsigned i = 0; i < 16; ++i)
    {
      table[i][0] = i % 2 ? 0 : 65280;
      table[i][1] = table[i][2] = 32768;
    }
  const std::unique_ptr<cmsPipeline, decltype (&cmsPipelineFree)> lut (
      cmsPipelineAlloc (nullptr, 4, 3), cmsPipelineFree);
  CHECK (cmsPipelineInsertStage (
      lut.get (), cmsAT_END,
      cmsStageAllocCLut16bit (nullptr, 2, 4, 3, table[0])));
  CHECK (cmsWriteTag (p.get (), cmsSigAToB0Tag, lut.get ()));
  cmsUInt32Number size = 0;
  CHECK (cmsSaveProfileToMem (p.get (), nullptr, &size));
  bytes data (size);
  CHECK (cmsSaveProfileToMem (p.get (), data.data (), &size));
  return pinned_asset (data);
}
#endif

#ifdef DT_TEST_WEBP
static pinned_source
_webp ()
{
  const std::uint8_t rgba[]{ 128, 0, 255, 64, 255, 255, 0, 255, 0, 0, 0, 0 };
  std::uint8_t *data = nullptr;
  const auto size = WebPEncodeLosslessRGBA (rgba, 3, 1, 12, &data);
  CHECK (size);
  const std::unique_ptr<std::uint8_t, decltype (&WebPFree)> pixels (data,
                                                                    WebPFree);
  const auto profile = linear_icc (DT_COLORSPACE_LIN_REC709);
  const WebPData image{ data, size }, orientation{ exif, sizeof (exif) },
      icc{ profile.bytes ().data (), profile.bytes ().size () };
  const std::unique_ptr<WebPMux, decltype (&WebPMuxDelete)> mux (
      WebPMuxCreate (&image, 0), WebPMuxDelete);
  WebPData out{};
  CHECK (mux && WebPMuxSetChunk (mux.get (), "ICCP", &icc, 0) == WEBP_MUX_OK
         && WebPMuxSetChunk (mux.get (), "EXIF", &orientation, 0)
                == WEBP_MUX_OK
         && WebPMuxAssemble (mux.get (), &out) == WEBP_MUX_OK);
  const pinned_source source ({ out.bytes, out.size });
  WebPDataClear (&out);
  return source;
}
#endif

#ifdef DT_TEST_J2K
static pinned_source
_jpeg2000 (const fs::path &path, OPJ_COLOR_SPACE space, unsigned n,
           encoded_bytes icc = {}, bool raw = false)
{
  opj_image_cmptparm_t params[4]{};
  for (unsigned i = 0; i < n; ++i)
    {
      auto &c = params[i];
      c.dx = c.dy = space == OPJ_CLRSPC_SYCC && i != 0 ? 2 : 1;
      c.w = c.dx == 1 ? 3 : 2;
      c.h = c.dy == 1 ? 2 : 1;
      c.prec = 12;
      c.sgnd = space != OPJ_CLRSPC_SYCC;
    }
  {
    const std::unique_ptr<opj_image_t, decltype (&opj_image_destroy)> image (
        opj_image_create (n, params, space), opj_image_destroy);
    CHECK (image);
    image->x1 = 3;
    image->y1 = 2;
    for (unsigned i = 0; i < n; ++i)
      {
        auto &c = image->comps[i];
        std::fill_n (c.data, c.w * c.h, c.sgnd ? 0 : 2048);
      }
    if (space == OPJ_CLRSPC_SYCC)
      image->comps[1].data[1] = 0;
    if (space == OPJ_CLRSPC_CMYK)
      {
        image->comps[3].data[0] = -2048;
        image->comps[3].data[1] = 2047;
      }
    if (space == OPJ_CLRSPC_SRGB)
      {
        image->comps[1].data[0] = -2048;
        image->comps[2].data[0] = 2047;
        if (n == 4)
          image->comps[3].alpha = 1;
      }
    if (!icc.empty ())
      {
        image->icc_profile_len = icc.size ();
        image->icc_profile_buf
            = static_cast<OPJ_BYTE *> (std::malloc (icc.size ()));
        CHECK (image->icc_profile_buf);
        std::memcpy (image->icc_profile_buf, icc.data (), icc.size ());
      }
    opj_cparameters_t p;
    opj_set_default_encoder_parameters (&p);
    p.tcp_numlayers = 1;
    p.cp_disto_alloc = 1;
    p.numresolution = 1;
    const std::unique_ptr<opj_codec_t, decltype (&opj_destroy_codec)> codec (
        opj_create_compress (raw ? OPJ_CODEC_J2K : OPJ_CODEC_JP2),
        opj_destroy_codec);
    const std::unique_ptr<opj_stream_t, decltype (&opj_stream_destroy)>
        stream (
            opj_stream_create_default_file_stream (path.c_str (), OPJ_FALSE),
            opj_stream_destroy);
    CHECK (codec && stream
           && opj_setup_encoder (codec.get (), &p, image.get ())
           && opj_start_compress (codec.get (), image.get (), stream.get ())
           && opj_encode (codec.get (), stream.get ())
           && opj_end_compress (codec.get (), stream.get ()));
  }
  if (!icc.empty ())
    {
      std::ofstream file (path, std::ios::binary | std::ios::app);
      file.write ("\0\0\0\x32uuidJpgTiffExif->JP2", 24);
      file.write (reinterpret_cast<const char *> (exif), sizeof (exif));
    }
  return pinned_source::read (path).value ();
}
#endif

int
main ()
{
  cases::profile paths;
  catalog_store store (paths.database);
  edit_events events;
  int count = 0;
  const auto check = [&] (const pinned_source &source, image_decoder expected)
    {
      const auto frame = decode_source (source);
      CHECK (frame.facts.decoder == expected && frame.source == source.id ());
      const auto b = source.bytes ();
      const pinned_source truncated (b.first (b.size () / 2));
      CHECK (&select_decoder (truncated.bytes ()) == &select_decoder (b));
      CHECK (_rejects ([&] { decode_source (truncated); }));
      CHECK (_rejects (
          [&] { decode_source (source, decode_quality::camera_preview); }));
      try
        {
          decode_source (source, decode_quality::full,
                         DT_COLORSPACE_LIN_REC709,
                         [] (std::size_t n)
                           {
                             CHECK (n > 0);
                             throw std::bad_alloc ();
                           });
          CHECK (false);
        }
      catch (const std::bad_alloc &)
        {
        }

      const auto path = paths.output / (std::to_string (++count) + ".unknown");
      std::ofstream (path, std::ios::binary)
          .write (reinterpret_cast<const char *> (b.data ()), b.size ());
      const auto id
          = import_photos (store, events, std::array{ prepare_import (path) })
                .front ();
      const auto revision
          = load_revision (store, *find_version (store, id)->head);
      const auto request = capture_request (revision.root, revision.resources,
                                            { frame.rgb ().bounds () });
      const auto rendered = evaluate_photo (request, frame);
      CHECK (revision.root->source == frame.source
             && rendered.pixels.bounds () == frame.rgb ().bounds ());
      CHECK (std::isfinite (rendered.pixels (0, 0, 0)));
      return decode_source (source, decode_quality::full,
                            DT_COLORSPACE_LIN_REC709);
    };

  const bytes ppm{ 'P', '6',  '\n', '2', ' ', '1', '\n', '2', '5',
                   '5', '\n', 128,  0,   255, 0,   255,  0 };
  const auto native = check (pinned_source (ppm), image_decoder::pnm);
  CHECK (_near (native.rgb () (0, 0, 0), .21586f));
  const bytes unknown{ '<', 's', 'v', 'g', '/', '>' };
  CHECK (_rejects ([&] { select_decoder (unknown); }));

#ifdef DT_TEST_WEBP
  const auto source = _webp ();
  const auto webp = check (source, image_decoder::webp);
  CHECK (_near (webp.rgb () (0, 0, 3), 64.f / 255));
  CHECK (webp.facts.embedded_profile->id ()
         == linear_icc (DT_COLORSPACE_LIN_REC709).id ());
  CHECK (webp.facts.exif_orientation == 6
         && webp.rgb ().bounds () == pixel_rect{ 0, 0, 1, 3 });
  CHECK (_near (webp.rgb () (0, 0, 0), 128.f / 255)
         && webp.rgb () (0, 2, 3) == 0);
  bytes broken (source.bytes ().begin (), source.bytes ().end ());
  const auto icc = webp.facts.embedded_profile->bytes ();
  const auto start
      = std::search (broken.begin (), broken.end (), icc.begin (), icc.end ());
  CHECK (start != broken.end ());
  start[36] = 0;
  CHECK (_rejects ([&] { decode_source (pinned_source (broken)); }));
#else
  const bytes webp{ 'R', 'I', 'F', 'F', 4, 0, 0, 0, 'W', 'E', 'B', 'P' };
  CHECK (_rejects ([&] { select_decoder (webp); }));
#endif

#ifdef DT_TEST_J2K
  const auto path = paths.home / "sample.jp2";
  const auto profile = linear_icc (DT_COLORSPACE_LIN_REC709);
  const auto jp2
      = check (_jpeg2000 (path, OPJ_CLRSPC_SRGB, 3, profile.bytes ()),
               image_decoder::j2k);
  CHECK (jp2.facts.embedded_profile->id () == profile.id ()
         && jp2.facts.exif_orientation == 6);
  CHECK (jp2.rgb ().bounds () == pixel_rect{ 0, 0, 2, 3 }
         && _near (jp2.rgb () (1, 0, 0), 2048.f / 4095));
  CHECK (jp2.rgb () (1, 0, 1) == 0 && jp2.rgb () (1, 0, 2) == 1);
  const auto gray = check (_jpeg2000 (path, OPJ_CLRSPC_GRAY, 1, {}, true),
                           image_decoder::j2k);
  CHECK (_near (gray.rgb () (1, 1, 2), .214154f)
         && gray.rgb () (0, 0, 3) == 1);
  const auto alpha
      = check (_jpeg2000 (path, OPJ_CLRSPC_SRGB, 4), image_decoder::j2k);
  CHECK (_near (alpha.rgb () (0, 0, 3), 2048.f / 4095));
  const auto ycc
      = check (_jpeg2000 (path, OPJ_CLRSPC_SYCC, 3), image_decoder::j2k);
  CHECK (_near (ycc.rgb () (1, 1, 2), .214154f)
         && _near (ycc.rgb () (2, 1, 2), 0));
  const auto cmyk = _jpeg2000 (path, OPJ_CLRSPC_CMYK, 4);
  CHECK (_rejects ([&] { decode_source (cmyk); }));
  const auto inks
      = check (_jpeg2000 (path, OPJ_CLRSPC_CMYK, 4, _ink_profile ().bytes ()),
               image_decoder::j2k);
  CHECK (inks.rgb () (1, 0, 0) > .99f && inks.rgb () (1, 1, 0) < .01f
         && inks.rgb () (1, 1, 3) == 1);
#else
  const bytes jp2{ 0, 0, 0, 12, 'j', 'P', ' ', ' ', 13, 10, 135, 10 },
      j2k{ 255, 79, 255, 81 };
  CHECK (_rejects ([&] { select_decoder (jp2); })
         && _rejects ([&] { select_decoder (j2k); }));
#endif

  bytes bmp (62);
  bmp[0] = 'B';
  bmp[1] = 'M';
  bmp[2] = 62;
  bmp[10] = 54;
  bmp[14] = 40;
  bmp[18] = 2;
  bmp[22] = 1;
  bmp[26] = 1;
  bmp[28] = 24;
  bmp[54] = 255;
  bmp[56] = 128;
  bmp[58] = 255;
#ifdef DT_TEST_MAGICK
  const auto miff
      = [&] (std::string layout, const pinned_asset &icc, bytes samples)
    {
      const auto header
          = "id=ImageMagick  version=1.0\nclass=DirectClass " + layout
            + "\ncolumns=2 rows=1 depth=8\n"
              "orientation=RightTop\nprofile-icc="
            + std::to_string (icc.bytes ().size ()) + "\n\f\n:\x1a";
      bytes data (header.begin (), header.end ());
      data.insert (data.end (), icc.bytes ().begin (), icc.bytes ().end ());
      data.insert (data.end (), samples.begin (), samples.end ());
      return check (pinned_source (data), image_decoder::magick);
    };
  const auto rgb = miff ("matte=True", linear_icc (DT_COLORSPACE_LIN_REC709),
                         { 128, 0, 255, 64, 0, 0, 0, 255 });
  CHECK (rgb.facts.exif_orientation == 6
         && _near (rgb.rgb () (0, 0, 0), 128.f / 255));
  CHECK (_near (rgb.rgb () (0, 0, 3), 64.f / 255)
         && rgb.rgb () (0, 1, 3) == 1);
  const auto press = miff ("colorspace=CMYK matte=False", _ink_profile (),
                           { 128, 128, 128, 0, 128, 128, 128, 255 });
  CHECK (press.rgb () (0, 0, 0) > .99f && press.rgb () (0, 1, 0) < .01f);
  bytes fits (2880, ' ');
  std::size_t offset = 0;
  for (const std::string_view card :
       { "SIMPLE  =                    T", "BITPIX  =                    8",
         "NAXIS   =                    2", "NAXIS1  =                    2",
         "NAXIS2  =                    1", "END" })
    {
      std::copy (card.begin (), card.end (), fits.begin () + offset);
      offset += 80;
    }
  fits.resize (5760);
  fits[2881] = 255;
  const auto astro = check (pinned_source (fits), image_decoder::magick);
  CHECK (_near (astro.rgb () (0, 0, 0), 0)
         && _near (astro.rgb () (1, 0, 0), 1));
  const auto bitmap = check (pinned_source (bmp), image_decoder::magick);
  CHECK (_near (bitmap.rgb () (0, 0, 0), native.rgb () (0, 0, 0))
         && bitmap.rgb () (0, 0, 3) == 1);
  const bytes gif{ 'G', 'I', 'F', '8', '9', 'a', 2,  0,   1,  0,   128,
                   0,   0,   255, 0,   0,   0,   0,  255, 33, 249, 4,
                   1,   0,   0,   1,   0,   44,  0,  0,   0,  0,   2,
                   0,   1,   0,   0,   2,   2,   68, 10,  0,  59 };
  const auto transparent = check (pinned_source (gif), image_decoder::magick);
  CHECK (_near (transparent.rgb () (0, 0, 0), 1)
         && transparent.rgb () (1, 0, 3) == 0);
#else
  CHECK (_rejects ([&] { select_decoder (bmp); }));
#endif
}
