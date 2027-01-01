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

#include <fcntl.h>
#include <glib/gi18n.h>
#include <unistd.h>

#include <cerrno>
#include <set>
#include <system_error>
#include <vector>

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

std::optional<encoding_job>
_check (const pinned_export &job)
{
  const auto &out = job.output;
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
  if ((out.format == export_format::copy) != (job.request == nullptr)
      || (out.pdf && out.format != export_format::pdf)
      || (out.webp != webp_hint::automatic
          && out.format != export_format::webp)
      || (out.cinema != cinema_preset::none
          && out.format != export_format::j2k))
    throw std::invalid_argument ("settings do not match the selected format");
  if (out.format == export_format::copy)
    {
      if (out.selected_metadata || !out.metadata.empty () || out.quality
          || out.compression || out.tiff_predictor || out.mask_name
          || out.discard_alpha)
        throw std::invalid_argument ("a copy preserves the original bytes");
      return {};
    }

  const auto &request = *job.request;
  const auto &options = request.options;
  if (options.all_masks && (!supports_masks (out.format) || out.mask_name))
    throw std::invalid_argument (_ ("invalid mask layer selection"));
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
  if (out.mask_name && !options.plane)
    throw std::invalid_argument (
        "a named mask requires a selected coverage plane");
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
  return codec->prepare (out, request.delivery, options.region, options.depth);
}

std::vector<mask_layer>
_layers (const edit &image, const evaluated_image &evaluated)
{
  std::vector<mask_layer> result;
  std::set<std::string> used;
  for (const auto &item : image.stack)
    if (const auto layer = evaluated.masks.find (item.id);
        layer != evaluated.masks.end ())
      {
        std::string name;
        if (item.coverage)
          name = image.masks.at (*item.coverage).name;
        if (name.empty ())
          name = item.name.empty () ? _ (operation (item.params.name).label)
                                    : item.name;
        const auto base = name;
        for (unsigned n = 2; !used.insert (name).second; ++n)
          name = base + " " + std::to_string (n);
        result.push_back ({ std::move (name), layer->second });
      }
  return result;
}

void
_encode (int fd, encoding_job encoding, const pinned_export &job,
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
  std::vector<mask_layer> masks;
  if (job.output.mask_name)
    masks.push_back ({ *job.output.mask_name, *evaluated.plane });
  if (request.options.all_masks)
    masks = _layers (image, evaluated);
  memory_budget::claim scratch;
  encoding.admit_layers
      = [&] (std::size_t bytes) { scratch = dispatch->reserve (bytes, stop); };
  encoding.write (fd, result, masks, stop);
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
                      const std::set<source_id> *replace)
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
      if (!existing || replace->contains (existing->id ()))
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
      auto encoding = _check (job);
      const auto *replace = job.output.collision == collision_policy::replace
                                ? &job.originals
                                : nullptr;
      return detail::publish_file (
          path, stop,
          [&] (int fd)
            {
              if (encoding)
                _encode (fd, std::move (*encoding), job, input, stop);
              else
                write_bytes (fd, job.original.bytes (), stop);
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
