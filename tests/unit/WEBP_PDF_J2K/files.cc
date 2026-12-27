/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "codecs/input.h"
#include "session/edited_export.h"
#include "tests/unit/INPUT/fixtures.h"
#include "tests/unit/support/edits.h"
#include "tests/unit/support/profile.h"

#ifdef DT_TEST_WEBP
#include <webp/decode.h>
#include <webp/mux.h>
#endif
#ifdef DT_TEST_PDF
#include <zlib.h>
#endif
#ifdef DT_TEST_J2K
#include <openjpeg.h>
#endif

#include <algorithm>
#include <cmath>
#include <string_view>

using namespace dt;
namespace fs = std::filesystem;

static void
_check (bool ok, int line)
{
  if (!ok)
    throw std::runtime_error ("codec check at line " + std::to_string (line));
}
#define CHECK(test) _check ((test), __LINE__)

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

[[maybe_unused]] static pinned_source
_write (const pinned_export &job)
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
  const auto receipt = deliver_file (job);
  if (receipt.status != file_status::delivered)
    throw std::runtime_error (receipt.message);
  CHECK (deliver_file (job).status == file_status::skipped);
  const auto file = pinned_source::read (job.output.path).value ();
  CHECK (receipt.content == file.id ());
  return file;
}

[[maybe_unused]] static std::string_view
_text (std::span<const std::uint8_t> bytes)
{
  return { reinterpret_cast<const char *> (bytes.data ()), bytes.size () };
}

#ifdef DT_TEST_WEBP
static void
_webp (const pinned_export &job, bool lossless)
{
  const auto file = _write (job);
  const WebPData bytes{ file.bytes ().data (), file.bytes ().size () };
  const std::unique_ptr<WebPMux, decltype (&WebPMuxDelete)> mux (
      WebPMuxCreate (&bytes, 0), WebPMuxDelete);
  CHECK (bool (mux));
  WebPData chunk;
  CHECK (WebPMuxGetChunk (mux.get (), "ICCP", &chunk) == WEBP_MUX_OK);
  CHECK (pinned_asset ({ chunk.bytes, chunk.size }).id ()
         == linear_icc (DT_COLORSPACE_LIN_REC709).id ());
  CHECK (WebPMuxGetChunk (mux.get (), "XMP ", &chunk) == WEBP_MUX_OK);
  CHECK (_text ({ chunk.bytes, chunk.size }).find ("a &amp; b")
         != std::string_view::npos);

  int w, h;
  const std::unique_ptr<std::uint8_t, decltype (&WebPFree)> pixels (
      WebPDecodeRGBA (bytes.bytes, bytes.size, &w, &h), WebPFree);
  CHECK (pixels && w == 5 && h == 3);
  CHECK (pixels.get ()[3] == (job.output.discard_alpha ? 255 : 191));
  if (lossless)
    CHECK (pixels.get ()[0] == 80 && pixels.get ()[1] == 0
           && pixels.get ()[2] == 255);
}
#endif

#ifdef DT_TEST_J2K
static void
_jp2 (const pinned_export &job)
{
  const auto file = _write (job);
  CHECK (_text (file.bytes ()).find ("a &amp; b") != std::string_view::npos);
  const std::unique_ptr<opj_stream_t, decltype (&opj_stream_destroy)> stream (
      opj_stream_create_default_file_stream (job.output.path.c_str (),
                                             OPJ_TRUE),
      opj_stream_destroy);
  const std::unique_ptr<opj_codec_t, decltype (&opj_destroy_codec)> decoder (
      opj_create_decompress (OPJ_CODEC_JP2), opj_destroy_codec);
  opj_dparameters_t params;
  opj_set_default_decoder_parameters (&params);
  opj_image_t *raw = nullptr;
  CHECK (stream && decoder && opj_setup_decoder (decoder.get (), &params)
         && opj_read_header (stream.get (), decoder.get (), &raw));
  const std::unique_ptr<opj_image_t, decltype (&opj_image_destroy)> image (
      raw, opj_image_destroy);
  CHECK (opj_decode (decoder.get (), stream.get (), raw)
         && opj_end_decompress (decoder.get (), stream.get ()));
  CHECK (raw->x1 == 5 && raw->y1 == 3 && raw->numcomps == 3);
  CHECK (pinned_asset ({ raw->icc_profile_buf, raw->icc_profile_len }).id ()
         == linear_icc (DT_COLORSPACE_LIN_REC709).id ());
  const unsigned bits = sample_bits (job.request->options.depth);
  const int maximum = (1 << bits) - 1;
  for (int c = 0; c < 3; ++c)
    {
      CHECK (raw->comps[c].prec == bits);
      for (int i = 0; i < 15; ++i)
        CHECK (raw->comps[c].data[i]
               == std::lround (std::clamp (cases::chart[i][c], 0.f, 1.f)
                               * maximum));
    }
}
#endif

#ifdef DT_TEST_PDF
// inspect raw streams as well as the PDF dictionaries. compression can conceal
// a byte-order mistake that a display renderer masks by rounding to eight
// bits.
static std::string
_stream (std::string_view file, const char *field, std::size_t size)
{
  const auto begin = file.find (field);
  CHECK (begin != file.npos);
  file.remove_prefix (begin);
  const auto data = file.find ("stream\n");
  const auto length = file.find ("/Length ");
  CHECK (length < data && data != file.npos);
  const auto bytes = std::stoul (std::string (file.substr (length + 8, 12)));
  const auto payload = file.substr (data + 7, bytes);
  if (file.find ("/FlateDecode") > data)
    {
      CHECK (payload.size () == size);
      return std::string (payload);
    }
  std::string decoded (size, '\0');
  uLongf count = size;
  CHECK (uncompress (reinterpret_cast<Bytef *> (decoded.data ()), &count,
                     reinterpret_cast<const Bytef *> (payload.data ()), bytes)
             == Z_OK
         && count == size);
  return decoded;
}

static void
_pdf (const pinned_export &job)
{
  const auto file = _write (job);
  const auto doc = _text (file.bytes ());
  CHECK (doc.starts_with ("%PDF-1.7") && doc.ends_with ("%%EOF\n"));
  CHECK (doc.find ("/MediaBox [0 0 360.000000 540.000000]") != doc.npos);
  CHECK (doc.find ("/Width 5 /Height 3") != doc.npos
         && doc.find ("a &amp; b") != doc.npos);
  CHECK (doc.find ("q 0 5.000000 -3.000000 0 181.500000 267.500000 cm")
         != doc.npos);
  if (job.output.selected_metadata)
    CHECK (doc.contains ("/Type /Metadata /Subtype /XML")
           && doc.contains ("海鸥") && doc.contains ("12,30.000000S")
           && doc.contains ("exif:PixelXDimension=\"5\"")
           && doc.contains ("exif:PixelYDimension=\"3\""));
  const auto icc = linear_icc (DT_COLORSPACE_LIN_REC709);
  CHECK (_stream (doc, "/N 3 /Alternate", icc.bytes ().size ())
         == _text (icc.bytes ()));
  const bool high = job.request->options.depth == precision::u16;
  const int size = high ? 2 : 1;
  CHECK (doc.find (high ? "/BitsPerComponent 16" : "/BitsPerComponent 8")
         != doc.npos);
  const auto samples = _stream (doc, "/ColorSpace [/ICCBased", 15 * 3 * size);
  CHECK (samples[0] == (high ? 0x50 : 80) && samples[size] == 0
         && std::uint8_t (samples[2 * size]) == 255);
  if (high)
    CHECK (samples[1] == 0 && std::uint8_t (samples[5]) == 255);
  CHECK ((doc.find ("/SMask") != doc.npos) == !job.output.discard_alpha);
  if (!job.output.discard_alpha)
    {
      const auto alpha = _stream (doc, "/ColorSpace /DeviceGray", 15 * size);
      CHECK (std::uint8_t (alpha[0]) == 191);
      if (high)
        CHECK (std::uint8_t (alpha[1]) == 255);
    }
  const auto index = doc.rfind ("startxref\n");
  CHECK (index != doc.npos
         && doc.substr (std::stoul (std::string (doc.substr (index + 10))))
                .starts_with ("xref\n"));
}
#endif

int
main ([[maybe_unused]] int argc, [[maybe_unused]] char **argv)
{
  const cases::profile paths;
  const auto input = paths.home / "source.tif";
  cases::write_chart (input);
  edit photo{};
  photo.working = DT_COLORSPACE_LIN_REC709;
  const auto source = pinned_source::read (input).value ();
  photo.source = source.id ();
  photo.output.type = DT_COLORSPACE_LIN_REC709;
  revision_resources resources;
  resources.originals.emplace (source.id (), source);
  const auto job
      = [&] (export_format format, precision depth, const char *filename)
    {
      render_options options{ { 0, 0, 5, 3 } };
      options.depth = depth;
      export_output output{ paths.output / filename, format };
      output.metadata["title"] = "a & b (daylight)";
      return pin_export (cases::valid (photo), resources, options, output);
    };

  auto web = job (export_format::webp, precision::u8, "image.webp");
  web.output.webp = webp_hint::photo;
  web.output.compression = 1;
#ifdef DT_TEST_WEBP
  CHECK (format_available (export_format::webp));
  _webp (web, true);
  web.output.path = paths.output / "lossy.webp";
  web.output.compression = 0;
  web.output.discard_alpha = true;
  _webp (web, false);
  CHECK (
      _rejected (job (export_format::webp, precision::u16, "invalid.webp")));
#else
  CHECK (!format_available (export_format::webp) && _rejected (web));
#endif

  auto pdf = job (export_format::pdf, precision::u16, "image.pdf");
  pdf.output.pdf = pdf_page{ 360, 540, 18, 72, true };
#ifdef DT_TEST_PDF
  CHECK (format_available (export_format::pdf));
  pdf.output.selected_metadata
      = export_metadata{ .text = pdf.output.metadata,
                         .flat_tags = { "海鸥" },
                         .location = geo::point{ -12.5, 179.25 } };
  pdf.output.metadata.clear ();
  _pdf (pdf);
  auto small = job (export_format::pdf, precision::u8, "flat.pdf");
  small.output.pdf = pdf.output.pdf;
  small.output.compression = 0;
  small.output.discard_alpha = true;
  _pdf (small);
  for (auto mode : { pdf_mode::draft, pdf_mode::debug })
    {
      pdf.output.path
          = paths.output
            / (mode == pdf_mode::draft ? "draft.pdf" : "debug.pdf");
      pdf.output.pdf->mode = mode;
      const auto outline = _write (pdf);
      const auto text = _text (outline.bytes ());
      CHECK (text.find ("/Subtype /Image") == text.npos
             && text.find ("re S Q") != text.npos);
      CHECK ((text.find ("18.000000 18.000000 324.000000 504.000000")
              != text.npos)
             == (mode == pdf_mode::debug));
    }
  if (argc == 2)
    {
      const auto icc = pinned_asset::read (argv[1]).value ();
      const auto target = bind_target (
          { DT_COLORSPACE_FILE, "print.icc", DT_INTENT_PERCEPTUAL, 0, 203 },
          icc);
      render_options options{ { 0, 0, 5, 3 } };
      options.format = { color_model::cmyk, channel_role::ink };
      options.depth = precision::u16;
      auto ink = pin_export (
          cases::valid (photo), resources, options,
          { paths.output / "print.pdf", export_format::pdf }, target);
      const auto document = _write (ink);
      const auto text = _text (document.bytes ());
      CHECK (text.find ("/SMask") == text.npos
             && text.find ("/DeviceCMYK") != text.npos);
      CHECK (_stream (text, "/N 4 /Alternate", icc.bytes ().size ())
             == _text (icc.bytes ()));
      CHECK (_stream (text, "/ColorSpace [/ICCBased", 15 * 4 * 2).size ()
             == 120);
    }
  pdf.output.path = paths.output / "bad.pdf";
  pdf.output.pdf->margin_points = 180;
  CHECK (_rejected (pdf));
  CHECK (_rejected (job (export_format::pdf, precision::u10, "10bit.pdf")));
#else
  CHECK (!format_available (export_format::pdf) && _rejected (pdf));
#endif

  auto jp2 = job (export_format::j2k, precision::u12, "image.jp2");
  jp2.output.quality = 100;
  jp2.output.discard_alpha = true;
#ifdef DT_TEST_J2K
  CHECK (format_available (export_format::j2k));
  _jp2 (jp2);
  for (auto depth : { precision::u8, precision::u10, precision::u16 })
    {
      auto extra = job (export_format::j2k, depth, "additional.jp2");
      extra.output.quality = 100;
      extra.output.discard_alpha = true;
      _jp2 (extra);
      fs::remove (extra.output.path);
    }
  jp2.output.path = paths.output / "cinema.jp2";
  jp2.output.cinema = cinema_preset::cinema2k_24;
  CHECK (_rejected (jp2));
  CHECK (_rejected (job (export_format::j2k, precision::u16, "alpha.jp2")));
#else
  CHECK (!format_available (export_format::j2k) && _rejected (jp2));
#endif

  auto wrong = job (export_format::tiff, precision::u8, "codec.tif");
  wrong.output.pdf = pdf_page{};
  CHECK (_rejected (wrong));
  wrong.output.pdf.reset ();
  wrong.output.cinema = cinema_preset::cinema2k_24;
  CHECK (_rejected (wrong));
  wrong.output.cinema = cinema_preset::none;
  wrong.output.webp = webp_hint::graphic;
  CHECK (_rejected (wrong));
  photo.output.type = DT_COLORSPACE_PQ_REC2020;
  CHECK (_rejected (job (export_format::pdf, precision::u16, "hdr.pdf")));
  CHECK (_rejected (job (export_format::webp, precision::u8, "hdr.webp")));
  auto hdr = job (export_format::j2k, precision::u12, "hdr.jp2");
  hdr.output.discard_alpha = true;
  CHECK (_rejected (hdr));
}
