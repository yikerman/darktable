/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "codecs/encoders/pdf.h"
#include "codecs/encoders/encoder.h"
#include "dt_hl_pdf_u16_cpu.h"
#include "dt_hl_pdf_u8_cpu.h"

#include <HalideBuffer.h>
#include <algorithm>
#include <bit>
#include <format>
#include <glib.h>
#include <zlib.h>

namespace dt
{
namespace
{
void
_validate (const encoding_job &job)
{
  const auto &o = job.output;
  const auto p = o.pdf.value_or (pdf_page{});
  const auto depth = job.depth;
  const int compression = o.compression.value_or (6);
  if ((depth != precision::u8 && depth != precision::u16) || o.mask_name
      || o.quality || compression < 0 || compression > 9
      || dt_colorspaces_hdr_transfer (job.delivery.settings.type)
      || !(p.width_points > 0 && p.width_points <= 14400 && p.height_points > 0
           && p.height_points <= 14400 && p.dpi >= 1 && p.dpi <= 5000
           && p.margin_points >= 0
           && std::min (p.width_points, p.height_points) - p.margin_points * 2
                  >= .01))
    throw std::invalid_argument ("unsupported PDF page or image settings");
}

struct document
{
  int fd;
  std::stop_token stop;
  std::size_t offset = 0;
  std::vector<std::size_t> offsets{};

  void
  bytes (std::span<const std::uint8_t> data)
  {
    write_bytes (fd, data, stop);
    offset += data.size ();
  }

  void
  text (std::string_view s)
  {
    bytes ({ reinterpret_cast<const std::uint8_t *> (s.data ()), s.size () });
  }

  int
  begin ()
  {
    offsets.push_back (offset);
    text (std::format ("{} 0 obj\n", offsets.size ()));
    return offsets.size ();
  }

  int
  stream (const std::string &attributes, std::span<const std::uint8_t> data,
          int level = 0)
  {
    std::vector<std::uint8_t> packed;
    if (level)
      {
        auto size = compressBound (data.size ());
        packed.resize (size);
        if (compress2 (packed.data (), &size, data.data (), data.size (),
                       level)
            != Z_OK)
          throw std::runtime_error ("PDF compression failed");
        data = { packed.data (), size };
      }
    const auto id = begin ();
    text (std::format ("<< {} /Length {} {}>>\nstream\n", attributes,
                       data.size (), level ? "/Filter /FlateDecode " : ""));
    bytes (data);
    text ("\nendstream\nendobj\n");
    return id;
  }

  int
  stream (const std::string &attributes, const std::string &data)
  {
    return stream (attributes,
                   { reinterpret_cast<const std::uint8_t *> (data.data ()),
                     data.size () });
  }

  void
  finish (int catalog, int info)
  {
    const auto start = offset;
    text (std::format ("xref\n0 {}\n0000000000 65535 f \n",
                       offsets.size () + 1));
    for (auto pos : offsets)
      text (std::format ("{:010} 00000 n \n", pos));
    text (std::format ("trailer\n<< /Size {} /Root {} 0 R /Info {} 0 R "
                       ">>\nstartxref\n{}\n%%EOF\n",
                       offsets.size () + 1, catalog, info, start));
  }
};

std::string
_placement (pdf_page page, pixel_rect pixels)
{
  const auto w = page.width_points, h = page.height_points;
  const bool turn
      = page.rotate_to_fit && ((w < h) != (pixels.width < pixels.height));
  const auto width = turn ? pixels.height : pixels.width;
  const auto height = turn ? pixels.width : pixels.height;
  const auto scale
      = std::min ({ 72 / page.dpi, (w - 2 * page.margin_points) / width,
                    (h - 2 * page.margin_points) / height });
  const auto x = (w - width * scale) / 2, y = (h - height * scale) / 2;
  if (page.mode != pdf_mode::image)
    {
      auto outline
          = std::format ("q [4 6] 0 d {:.6f} {:.6f} {:.6f} {:.6f} re S Q", x,
                         y, width * scale, height * scale);
      if (page.mode == pdf_mode::debug)
        outline += std::format ("\nq {:.6f} {:.6f} {:.6f} {:.6f} re S Q",
                                page.margin_points, page.margin_points,
                                w - 2 * page.margin_points,
                                h - 2 * page.margin_points);
      return outline;
    }
  const auto sx = pixels.width * scale, sy = pixels.height * scale;
  return turn
             ? std::format (
                   "q 0 {:.6f} -{:.6f} 0 {:.6f} {:.6f} cm /Photo Do Q", sx, sy,
                   x + sy, y)
             : std::format ("q {:.6f} 0 0 {:.6f} {:.6f} {:.6f} cm /Photo Do Q",
                            sx, sy, x, y);
}

std::string
_info (const metadata_fields &fields)
{
  std::string info = "/Producer (darktable)";
  for (const auto &[key, name] : { std::pair{ "title", "Title" },
                                   { "artist", "Author" },
                                   { "description", "Subject" } })
    {
      auto field = fields.find (key);
      if (field == fields.end ())
        continue;
      const std::unique_ptr<gunichar2, decltype (&g_free)> wide (
          g_utf8_to_utf16 (field->second.c_str (), -1, nullptr, nullptr,
                           nullptr),
          g_free);
      if (!wide)
        throw std::invalid_argument ("invalid PDF text");
      info += std::format (" /{} <FEFF", name);
      for (auto *s = wide.get (); *s; ++s)
        info += std::format ("{:04X}", *s);
      info += ">";
    }
  return info;
}

template <typename T>
int
_image (document &doc, const sample_buffer<T> &pixels, int first, int channels,
        const std::string &attributes, int level)
{
  const auto r = pixels.bounds ();
  auto packed = Halide::Runtime::Buffer<T>::make_interleaved (
      r.width, r.height, channels);
  const auto pack = sizeof (T) == 1 ? dt_hl_pdf_u8_cpu : dt_hl_pdf_u16_cpu;
  if (pack (pixels.raw (), first, std::endian::native == std::endian::little,
            packed.raw_buffer ()))
    throw std::runtime_error ("PDF sample packing failed");
  const auto fields
      = std::format ("/Type /XObject /Subtype /Image /Width {} /Height {} "
                     "/BitsPerComponent {} {}",
                     r.width, r.height, sizeof (T) * 8, attributes);
  return doc.stream (
      fields, { packed.raw_buffer ()->host, packed.size_in_bytes () }, level);
}

int
_photo (document &doc, const encoded_image &image, bool alpha,
        bool device_codes, int level)
{
  const auto write = [&] (const auto &pixels)
    {
      const bool ink = pixels.format ().role == channel_role::ink;
      const int channels = ink ? 4 : 3;
      std::string space = ink ? "/DeviceCMYK" : "/DeviceRGB";
      if (!device_codes)
        {
          const int icc = doc.stream (
              std::format ("/N {} /Alternate {}", channels, space),
              image.icc.value ().bytes (), level);
          space = std::format ("[/ICCBased {} 0 R]", icc);
        }
      const char *intents[]{ "Perceptual", "RelativeColorimetric",
                             "Saturation", "AbsoluteColorimetric" };
      auto fields = std::format ("/ColorSpace {} /Intent /{}", space,
                                 intents[image.intent]);
      if (!ink && alpha)
        fields += std::format (
            " /SMask {} 0 R",
            _image (doc, pixels, 3, 1, "/ColorSpace /DeviceGray", level));
      return _image (doc, pixels, 0, channels, fields, level);
    };
  if (image.depth == precision::u8)
    return write (std::get<sample_buffer<std::uint8_t>> (image.pixels));
  if (image.depth == precision::u16)
    return write (std::get<sample_buffer<std::uint16_t>> (image.pixels));
  throw std::invalid_argument ("unsupported PDF precision");
}

void
_page (document &doc, double width, double height,
       const metadata_fields &fields, const std::string &xmp,
       const auto &compose)
{
  doc.text ("%PDF-1.7\n%\xe2\xe3\xcf\xd3\n");
  const int metadata
      = xmp.empty () ? 0 : doc.stream ("/Type /Metadata /Subtype /XML", xmp);
  const int info = doc.begin ();
  doc.text ("<< " + _info (fields) + " >>\nendobj\n");

  std::string objects, commands;
  compose (objects, commands);
  const auto resources
      = objects.empty () ? std::string{} : "/XObject << " + objects + " >>";
  const int content = doc.stream ("", commands);
  const int id = doc.begin ();
  doc.text (std::format (
      "<< /Type /Page /Parent {} 0 R /MediaBox [0 0 {:.6f} {:.6f}] "
      "/Resources << {} >> /Contents {} 0 R >>\nendobj\n",
      id + 1, width, height, resources, content));
  const int pages = doc.begin ();
  doc.text (std::format (
      "<< /Type /Pages /Count 1 /Kids [{} 0 R] >>\nendobj\n", id));
  const int catalog = doc.begin ();
  doc.text (std::format (
      "<< /Type /Catalog /Pages {} 0 R {}>>\nendobj\n", pages,
      metadata ? std::format ("/Metadata {} 0 R ", metadata) : ""));
  doc.finish (catalog, info);
}

void
_write (int fd, const encoded_image &image, const image_buffer *,
        const encoding_job &job, std::stop_token stop)
{
  const auto &output = job.output;
  document doc{ fd, stop };
  const auto page = output.pdf.value_or (pdf_page{});
  _page (doc, page.width_points, page.height_points,
         output.selected_metadata ? output.selected_metadata->text
                                  : output.metadata,
         job.packets.xmp,
         [&] (auto &objects, auto &commands)
           {
             if (page.mode == pdf_mode::image)
               {
                 const int photo
                     = _photo (doc, image, !output.discard_alpha, false,
                               output.compression.value_or (6));
                 objects = std::format ("/Photo {} 0 R", photo);
               }
             commands = _placement (page,
                                    std::visit ([] (const auto &pixels)
                                                  { return pixels.bounds (); },
                                                image.pixels));
           });
}
}

void
write_pdf_sheet (int fd, double width, double height, std::size_t count,
                 const std::function<pdf_photo (std::size_t)> &load,
                 std::stop_token stop)
{
  if (!count
      || !(width > 0 && width <= 14400 && height > 0 && height <= 14400))
    throw std::invalid_argument ("invalid PDF sheet");
  document doc{ fd, stop };
  _page (doc, width, height, {}, {},
         [&] (auto &objects, auto &commands)
           {
             for (std::size_t i = 0; i < count; ++i)
               {
                 check_canceled (stop);
                 const auto [image, p, clip, device] = load (i);
                 const int photo = _photo (doc, image, false, device, 6);
                 objects += std::format ("/Photo{} {} 0 R ", i, photo);
                 commands += std::format (
                     "q {:.6f} {:.6f} {:.6f} {:.6f} re W n "
                     "{:.6f} 0 0 {:.6f} {:.6f} {:.6f} cm /Photo{} Do Q\n",
                     clip.x, height - clip.y - clip.height, clip.width,
                     clip.height, p.width, p.height, p.x,
                     height - p.y - p.height, i);
               }
           });
}

extern const encoder pdf_encoder{ _validate, _write, { .xmp = true } };
}
