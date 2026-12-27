/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "session/jobs/derived_images.hpp"
#include "codecs/encoders/dng.h"
#include "codecs/encoders/encoder.h"
#include "codecs/input.h"
#include "ir/edit_codec.h"
#include "ops/rawprepare/settings.h"
#include "runtime/delivery.h"
#include "runtime/dispatch.h"
#include "runtime/photo.h"
#include "runtime/point.h"
#include "session/prepare_import.h"

#include <fcntl.h>
#include <format>
#include <glib/gi18n.h>
#include <sys/stat.h>
#include <unistd.h>

namespace dt
{
namespace
{
namespace fs = std::filesystem;

struct output_file
{
  std::string path;
  int fd;
  explicit output_file (const fs::path &folder)
      : path ((folder / ".darktable-XXXXXX").string ()),
        fd (mkstemp (path.data ()))
  {
    if (fd < 0)
      throw std::system_error (errno, std::generic_category ());
  }
  output_file (const output_file &) = delete;
  ~output_file ()
  {
    // rollback only the file created by this job, even after publication
    struct stat saved{}, current{};
    if (!path.empty () && !fstat (fd, &saved)
        && !lstat (path.c_str (), &current) && saved.st_dev == current.st_dev
        && saved.st_ino == current.st_ino)
      unlink (path.c_str ());
    close (fd);
  }
  void
  publish (const fs::path &requested)
  {
    if (fsync (fd))
      throw std::system_error (errno, std::generic_category ());
    for (unsigned seq = 0;; ++seq)
      {
        auto name = seq ? requested.parent_path ()
                              / std::format ("{}_{:02}{}",
                                             requested.stem ().string (), seq,
                                             requested.extension ().string ())
                        : requested;
        auto next = name.string ();
        if (!renameat2 (AT_FDCWD, path.c_str (), AT_FDCWD, next.c_str (),
                        RENAME_NOREPLACE))
          {
            path = std::move (next);
            return;
          }
        if (errno != EEXIST)
          throw std::system_error (errno, std::generic_category ());
      }
  }
};

std::string
_task (const restore_settings &s)
{
  return s.raw                     ? "rawdenoise"
         : s.parameters.scale == 1 ? "denoise"
                                   : "upscale";
}

fs::path
_destination (const original_input &input, const restore_settings *s)
{
  const auto &src = input.path;
  if (!s)
    return src.parent_path () / (src.stem ().string () + "-hdr.dng");
  auto pattern = s->pattern;
  if (pattern.empty ())
    pattern = "$(FILE_FOLDER)/$(FILE.NAME)_"
              + (s->raw ? std::string ("raw-denoise") : _task (*s));
  std::string path;
  for (std::size_t i = 0; i < pattern.size ();)
    {
      if (pattern.compare (i, 2, "$("))
        {
          path += pattern[i++];
          continue;
        }
      auto end = pattern.find (')', i + 2);
      if (end == std::string::npos)
        throw std::invalid_argument (_ ("invalid output pattern"));
      auto key = pattern.substr (i + 2, end - i - 2);
      if (key == "FILE_FOLDER" || key == "FILE.FOLDER")
        path += src.parent_path ().string ();
      else if (key == "FILE.NAME" || key == "FILE_NAME")
        path += src.stem ().string ();
      else if (key == "VERSION")
        path += std::to_string (input.version.id.value);
      else
        throw std::invalid_argument (_ ("unknown output pattern variable"));
      i = end + 1;
    }
  if (path.empty () || path.back () == '/' || path.contains ('\0'))
    throw std::invalid_argument (_ ("invalid output pattern"));
  return src.parent_path () / (path + (s->raw ? ".dng" : ".tif"));
}

pinned_source
_original (catalog_store &store, const original_input &input)
{
  if (input.live)
    return input.live->resources.originals.at (input.version.source).value ();
  auto resolved = resolve_source (store, input.version.source);
  if (auto *file = std::get_if<resolved_source> (&resolved))
    return file->source;
  throw std::runtime_error (_ ("original file is unavailable or has changed"));
}

document_data
_document (catalog_store &store, const original_input &input)
{
  if (input.live)
    return { input.version, input.live->root, input.live->resources };
  auto saved = load_revision (store, input.version.head.value ());
  return { input.version, saved.root, std::move (saved.resources) };
}

image_buffer
_convert (const image_buffer &image, dt_colorspaces_color_profile_type_t from,
          dt_colorspaces_color_profile_type_t to)
{
  if (from == to)
    return image;
  return on_host ([&] (device_chain &chain)
                    { return change_space (chain, image, from, to); });
}

struct restored_photo
{
  request_ptr request;
  image_buffer before, after;
};

restored_photo
_rgb (const document_data &doc, const ai::inference &network,
      const restore_settings &s, std::stop_token stop)
{
  auto original = decode_original (*doc.root, doc.resources);
  auto target = DT_COLOR_TARGET_NONE;
  target.type
      = s.profile == DT_COLORSPACE_NONE ? doc.root->working : s.profile;
  auto region = photo_bounds (*doc.root, original);
  auto request = capture_request (doc.root, doc.resources,
                                  { .region = region,
                                    .purpose = render_purpose::export_file,
                                    .depth = s.depth },
                                  bind_target (target));
  auto pixels = render_dispatch{}.render (request, original, stop).pixels;
  auto src = _convert (pixels, doc.root->working, DT_COLORSPACE_LIN_REC709);
  auto dst = ai::restore (network, src, s.parameters, stop);
  return { request, src, dst };
}

sample_buffer<std::uint16_t>
_bayer (const decoded_image &image, const ai::inference &network,
        const restore_settings &s, std::stop_token stop)
{
  auto raw = normalized_mosaic (image);
  std::array<float, 4> gains{ 1, 1, 1, 1 };
  const auto &f = image.facts;
  if (f.xyz_to_camera)
    gains = sensor_gains ({}, f);
  else if (f.as_shot_neutral)
    {
      const auto &n = *f.as_shot_neutral;
      gains = { n[1] / n[0], 1, n[1] / n[2], 1 };
    }
  return ai::restore_codes (
      image, ai::restore_bayer (network, raw, f, gains, s.parameters, stop));
}

std::string
_recipe (const ai::inference &network, const restore_settings &s,
         const std::string &task)
{
  auto &p = network.provider;
  auto &m = network.package;
  auto text = std::format (
      "{} model={} version={} provider={} runtime={} device={} scale={} "
      "strength={} preserve={} tile={} bits={} compression={} profile={}",
      task, m.id, m.version, p.name, p.runtime, p.device, s.parameters.scale,
      s.parameters.strength, s.parameters.preserve, s.parameters.tile,
      sample_bits (s.depth), s.compression, int (s.profile));
  for (auto &[name, file] : m.files)
    text += " " + name + "=" + ai::digest (file.expected);
  return text;
}
}

std::vector<original_input>
capture_originals (catalog_store &store, std::span<const version_id> selection,
                   const document_session *live)
{
  std::vector<original_input> result;
  for (auto id : selection)
    {
      auto path = version_location (store, id);
      auto info = find_version (store, id);
      if (!path || !info || !info->head)
        throw std::invalid_argument (
            _ ("no original for selected photograph"));
      auto &input = result.emplace_back (*info, *path);
      if (live && live->version ().id == id)
        input.live = live->capture_save ();
    }
  return result;
}

derived_result
derive_images (catalog_store &store, std::span<const original_input> sources,
               const std::variant<hdr_settings, restore_settings> &settings,
               std::stop_token stop,
               const std::function<void (std::size_t, std::size_t)> &progress)
{
  if (sources.empty ())
    throw std::invalid_argument (_ ("select a photograph"));
  check_canceled (stop);
  const auto *s = std::get_if<restore_settings> (&settings);
  std::optional<ai::inference> network;
  if (s)
    network.emplace (s->ai, _task (*s));
  std::vector<std::unique_ptr<output_file>> staged;
  std::vector<photo_import> photos;
  derived_result result;
  for (std::size_t index = 0; index < (s ? sources.size () : 1); ++index)
    {
      check_canceled (stop);
      auto &source = sources[index];
      std::vector<derived_input> inputs;
      std::optional<hdr_result> merged;
      if (!s)
        {
          const auto &hdr = std::get<hdr_settings> (settings);
          merged = merge_hdr (
              sources.size (),
              [&] (std::size_t i)
                {
                  auto bytes = _original (store, sources[i]);
                  auto image = decode_source (bytes);
                  if (!image.integer_mosaic ()
                      || !image.facts.traits ().color_sensor ())
                    {
                      auto name = sources[i].path.filename ().string ();
                      throw std::invalid_argument (
                          std::vformat (_ ("HDR merge aborted: `{}' is not a "
                                           "raw exposure (already merged HDR, "
                                           "monochrome or non-raw image)"),
                                        std::make_format_args (name)));
                    }
                  return hdr_frame{ std::move (image),
                                    read_camera (bytes.bytes ()) };
                },
              hdr, stop);
          auto recipe = std::format (
              "hdr align={} reference={} auto_reference={} proxy_scale={} "
              "gamma={} clahe={} keypoints={}",
              hdr.auto_align && hdr_alignment_available (), merged->reference,
              hdr.auto_reference, hdr.proxy_scale, hdr.feature_gamma,
              hdr.clahe_clip, hdr.sift_keypoints);
          for (auto &frame : sources)
            inputs.push_back ({ frame.version.source, recipe });
        }
      auto dest
          = _destination (sources[merged ? merged->reference : index], s);
      fs::create_directories (dest.parent_path ());
      auto &file = *staged.emplace_back (
          std::make_unique<output_file> (dest.parent_path ()));
      if (merged)
        write_dng (file.fd, merged->camera, merged->mosaic, stop,
                   merged->metadata);
      else
        {
          std::string recipe = _recipe (*network, *s, _task (*s));
          if (s->raw)
            {
              auto bytes = _original (store, source);
              auto frame = decode_source (bytes);
              auto output = _bayer (frame, *network, *s, stop);
              write_dng (file.fd, frame.facts, output, stop, frame.metadata,
                         dng_source{ bytes, source.path.filename ().string (),
                                     s->mark_output });
            }
          else
            {
              auto doc = _document (store, source);
              auto rgb = _rgb (doc, *network, *s, stop);
              auto pixels = _convert (rgb.after, DT_COLORSPACE_LIN_REC709,
                                      doc.root->working);
              auto request = *rgb.request;
              request.options.region = pixels.bounds ();
              export_output output{ .path = dest,
                                    .compression = s->compression };
              auto *tiff = find_encoder (export_format::tiff);
              const auto job = tiff->prepare (output, request.delivery,
                                              pixels.bounds (), s->depth);
              auto encoded = deliver_pixels (request, { pixels, {} });
              tiff->write (file.fd, encoded, nullptr, job, stop);
              recipe += " edit="
                        + ai::digest (
                            pinned_asset (encode_edit (doc.root)).id ());
            }
          inputs.push_back ({ source.version.source, std::move (recipe) });
        }
      check_canceled (stop);
      file.publish (dest);
      result.files.emplace_back (file.path);
      if (!s || s->add_to_catalog)
        {
          auto photo = prepare_import (file.path, stop);
          photo.inputs = std::move (inputs);
          photos.push_back (std::move (photo));
        }
      if (progress)
        progress (s ? index + 1 : sources.size (), sources.size ());
    }
  check_canceled (stop);
  if (!photos.empty ())
    {
      edit_events worker;
      result.imported = import_photos (store, worker, photos);
    }
  for (auto &file : staged)
    file->path.clear ();
  return result;
}

restoration_preview
preview_restoration (catalog_store &store, const original_input &source,
                     const restore_settings &settings, std::stop_token stop)
{
  check_canceled (stop);
  ai::inference model (settings.ai, _task (settings));
  auto doc = _document (store, source);
  if (!settings.raw)
    {
      auto result = _rgb (doc, model, settings, stop);
      return { result.before, result.after };
    }
  auto original = decode_original (*doc.root, doc.resources);
  auto mosaic = _bayer (original, model, settings, stop);
  auto render = [&] (const decoded_image &frame)
    {
      auto request
          = capture_request (doc.root, doc.resources,
                             { .region = photo_bounds (*doc.root, frame) });
      auto evaluated = render_dispatch{}.render (request, frame, stop);
      return _convert (evaluated.pixels, doc.root->working,
                       DT_COLORSPACE_LIN_REC709);
    };
  auto before = render (original);
  original.pixels = mosaic;
  return { before, render (original) };
}
}
