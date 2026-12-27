/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "session/edited_export.h"
#include "codecs/encoders/encoder.h"
#include "codecs/input.h"
#include "runtime/delivery.h"
#include "runtime/dispatch.h"
#include "runtime/photo.h"

#include <algorithm>
#include <fcntl.h>
#include <glib.h>
#include <glib/gi18n.h>
#include <unistd.h>

#include <cerrno>
#include <system_error>

namespace dt
{
namespace
{
struct temporary
{
  std::string path;
  int fd;

  explicit temporary (const std::filesystem::path &directory)
      : path ((directory / ".darktable-XXXXXX").string ()),
        fd (mkstemp (path.data ()))
  {
    if (fd < 0)
      throw std::system_error (errno, std::generic_category ());
  }

  ~temporary ()
  {
    close (fd);
    if (!path.empty ())
      unlink (path.c_str ());
  }

  temporary (const temporary &) = delete;
};

bool
_text (const std::string &value)
{
  if (!g_utf8_validate (value.data (), value.size (), nullptr))
    return false;
  return std::ranges::none_of (
      value, [] (unsigned char c)
        { return c < 0x20 && c != '\n' && c != '\r' && c != '\t'; });
}

const encoder *
_check (const pinned_export &job)
{
  const auto &out = job.output;
  const auto &request = *job.request;
  const auto &options = request.options;
  const auto name = out.path.filename ();
  if (name.empty () || name == "." || name == ".."
      || out.path.native ().find ('\0') != std::string::npos)
    throw std::invalid_argument ("missing or invalid export filename");
  if (out.format != export_format::jpeg && out.format != export_format::avif
      && out.format != export_format::heif
      && out.sampling != jpeg_sampling::automatic)
    throw std::invalid_argument ("unsupported subsampling");
  if (out.monochrome && out.format != export_format::avif)
    throw std::invalid_argument ("monochrome requires AVIF");
  if (out.format != export_format::jxl
      && (out.decoding_speed || !out.keep_profile))
    throw std::invalid_argument ("JPEG XL settings require JPEG XL");
  if ((out.pdf && out.format != export_format::pdf)
      || (out.webp != webp_hint::automatic
          && out.format != export_format::webp)
      || (out.cinema != cinema_preset::none
          && out.format != export_format::j2k))
    throw std::invalid_argument ("settings do not match the selected format");
  if (out.selected_metadata && out.format != export_format::jpeg)
    throw std::invalid_argument (
        _ ("format does not support selected metadata"));
  if (out.selected_metadata && !out.metadata.empty ())
    throw std::invalid_argument (_ ("conflicting metadata selections"));
  if (out.format == export_format::copy)
    {
      if (!out.metadata.empty () || out.quality || out.compression
          || out.mask_name || out.discard_alpha)
        throw std::invalid_argument ("a copy preserves the original bytes");
      return nullptr;
    }

  const auto *codec = find_encoder (out.format);
  if (!codec || (codec->available && !codec->available ()))
    throw std::invalid_argument ("encoder unavailable");
  const bool ink = request.delivery.model == color_model::cmyk;
  const sample_format format{ request.delivery.model,
                              ink ? channel_role::ink : channel_role::alpha };
  if (request.delivery.model == color_model::xyz
      && out.format != export_format::tiff && out.format != export_format::png
      && out.format != export_format::jpeg)
    throw std::invalid_argument (_ ("XYZ requires TIFF, PNG or JPEG"));
  const bool ink_depth
      = options.depth == precision::u8 || options.depth == precision::u16;
  if (options.quality != render_quality::full || options.display
      || !options.unframed.empty () || options.format != format
      || (ink && (out.discard_alpha || !ink_depth)))
    throw std::invalid_argument ("unsupported file delivery");
  if (out.mask_name
      && (!options.plane || out.mask_name->empty ()
          || !_text (*out.mask_name)))
    throw std::invalid_argument (
        "a named mask requires a selected coverage plane");
  for (const auto &[key, value] : out.metadata)
    if ((key != "artist" && key != "title" && key != "description"
         && key != "copyright")
        || !_text (value))
      throw std::invalid_argument ("invalid export metadata");
  codec->validate ({ out, request.delivery, options.region, options.depth });

  const auto &target = request.delivery.settings;
  if (dt_colorspaces_hdr_transfer (target.type))
    {
      if (sample_bits (options.depth) < 10)
        throw std::invalid_argument (_ ("PQ and HLG need at least 10 bits"));
    }
  else if (target.peak > DT_HDR_REFERENCE_WHITE_NITS
           && !floating_point (options.depth))
    throw std::invalid_argument (
        _ ("target peak above 203 nits needs a floating point format"));
  return codec;
}

void
_encode (int fd, const encoder &codec, const pinned_export &job,
         const decoded_image *input, std::stop_token stop)
{
  const auto &request = *job.request;
  const auto &image = *request.closure.root;
  std::optional<decoded_image> decoded;
  if (!input)
    input = &decoded.emplace (
        decode_original (image, request.closure.resources));
  if (!matches (image, *input))
    throw std::invalid_argument (
        "decoded image does not match export request");
  check_canceled (stop);
  auto dispatch
      = job.execution ? job.execution : std::make_shared<render_dispatch> ();
  auto evaluated = dispatch->render (job.request, *input, stop);
  if (job.output.mask_name && !evaluated.plane)
    throw std::invalid_argument ("inactive export mask");
  // PNG truecolor requires RGB in iCCP. signal XYZ with cICP instead
  const auto xyz = job.output.format == export_format::png
                       ? xyz_encoding::cicp_e
                       : xyz_encoding::icc_d50;
  const auto result = deliver_pixels (request, evaluated, xyz);
  check_canceled (stop);
  codec.write (fd, result, job.output.mask_name ? &*evaluated.plane : nullptr,
               job.output, stop);
}
}

bool
format_available (export_format format)
{
  const auto *codec = find_encoder (format);
  return format == export_format::copy
         || (codec && (!codec->available || codec->available ()));
}

void
validate_export (const pinned_export &job)
{
  _check (job);
}

file_result
reconcile_file (const std::filesystem::path &path, file_result result)
{
  if (result.status != file_status::unknown || !result.content)
    return result;
  const auto bytes = pinned_source::read (path);
  if (bytes && bytes->id () == result.content)
    return { file_status::delivered, result.content };
  return result;
}

file_result
detail::publish_file (const std::filesystem::path &path, std::stop_token stop,
                      const std::function<void (int)> &write,
                      const revision_resources *replace)
{
  const auto parent = path.parent_path ();
  temporary temp (parent);
  write (temp.fd);
  if (fsync (temp.fd))
    throw std::system_error (errno, std::generic_category ());
  const auto bytes = pinned_source::read (temp.path);
  if (!bytes)
    throw std::runtime_error ("cannot verify encoded file");
  if (replace && std::filesystem::exists (path))
    {
      if (!std::filesystem::is_regular_file (path))
        throw std::invalid_argument ("expected a regular file");
      const auto existing = pinned_source::read (path);
      if (!existing || replace->originals.contains (existing->id ()))
        throw std::invalid_argument (
            "cannot replace an original or unreadable file");
    }

  file_result delivered{ file_status::delivered, bytes->id (),
                         "directory sync failed" };
  // rename publishes the file. once it succeeds, cancellation cannot undo
  // delivery.
  check_canceled (stop);
  if (renameat2 (AT_FDCWD, temp.path.c_str (), AT_FDCWD, path.c_str (),
                 replace ? 0 : RENAME_NOREPLACE))
    {
      const int error = errno;
      if (error == EEXIST)
        return { file_status::skipped };
      const auto state
          = (error == EIO || error == ESTALE || error == ETIMEDOUT)
                ? file_status::unknown
                : file_status::failed;
      return { state, bytes->id (), std::generic_category ().message (error) };
    }
  temp.path.clear ();
  const int directory
      = open (parent.c_str (), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
  const bool durable = directory >= 0 && fsync (directory) == 0;
  if (directory >= 0)
    close (directory);
  if (durable)
    delivered.message.clear ();
  return delivered;
}

static file_result
_deliver (const pinned_export &job, const decoded_image *input,
          std::stop_token stop)
{
  const auto &path = job.output.path;
  check_canceled (stop);
  try
    {
      const auto *codec = _check (job);
      const auto *replace = job.output.collision == collision_policy::replace
                                ? &job.request->closure.resources
                                : nullptr;
      return detail::publish_file (
          path, stop,
          [&] (int fd)
            {
              if (codec)
                _encode (fd, *codec, job, input, stop);
              else
                write_bytes (fd, job.request->original ().bytes (), stop);
            },
          replace);
    }
  catch (const job_canceled &)
    {
      throw;
    }
  catch (const std::exception &error)
    {
      return { file_status::failed, {}, error.what () };
    }
}

file_result
deliver_file (const pinned_export &job, std::stop_token stop)
{
  return _deliver (job, nullptr, stop);
}

file_result
deliver_decoded (const pinned_export &job, const decoded_image &input,
                 std::stop_token stop)
{
  return _deliver (job, &input, stop);
}
}
