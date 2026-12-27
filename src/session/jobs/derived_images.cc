/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "session/jobs/derived_images.hpp"
#include "codecs/decoders/decoder.h"
#include "codecs/encoders/dng.h"
#include "codecs/encoders/encoder.h"
#include "codecs/input.h"
#include "dt_hl_pack_u16_cpu.h"
#include "ir/edit_codec.h"
#include "ops/demosaic/settings.h"
#include "ops/highlights/settings.h"
#include "ops/rawdenoise/settings.h"
#include "ops/rawprepare/settings.h"
#include "runtime/camera.h"
#include "runtime/delivery.h"
#include "runtime/dispatch.h"
#include "runtime/matrix.h"
#include "runtime/photo.h"
#include "runtime/point.h"
#include "session/prepare_import.h"

#include <algorithm>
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

std::array<float, 4>
_balance (const input_facts &f, ai::white_balance mode)
{
  if (mode != ai::white_balance::none)
    {
      if (f.xyz_to_camera
          && (mode == ai::white_balance::daylight || !f.as_shot_neutral))
        return sensor_gains ({}, f);
      if (f.as_shot_neutral)
        {
          const auto &n = *f.as_shot_neutral;
          return { n[1] / n[0], 1, n[1] / n[2], 1 };
        }
    }
  return { 1, 1, 1, 1 };
}

image_buffer
_sensor (const document_data &doc, decoded_image frame, std::stop_token stop)
{
  auto &f = frame.facts;
  f.exif_orientation = 1;
  edit input{};
  input.source = frame.source;
  input.input = f.traits ();
  input.working = DT_COLORSPACE_LIN_REC709;
  // keep camera RGB up to the graph. four-color demosaic itself combines the
  // four D65-balanced filters into three linear Rec.709 components
  if (!f.fourth)
    input.color.profile = input.working;
  for (const auto &item : doc.root->stack)
    if (item.enabled)
      {
        if (item.params.is<rawprepare_settings> ())
          {
            auto p = item.params.as<rawprepare_settings> ();
            if (!f.fourth)
              p.reference_gains = std::array{ 1.f, 1.f, 1.f, 1.f };
            input.stack.push_back ({ item.id, p });
          }
        else if (item.params.is<ops::highlights_settings> ()
                 || item.params.is<demosaic_settings> ())
          input.stack.push_back ({ item.id, item.params });
      }
  const auto root = checked (validate_order (std::move (input)));
  const auto request
      = capture_request (root, doc.resources,
                         { .region = photo_bounds (*root, frame),
                           .purpose = render_purpose::export_file });
  return render_dispatch{}.render (request, frame, stop).pixels;
}

// D65, before the profile connection space
// (colorspaces_inline_conversions.h:384-400)
constexpr std::array<float, 9> rec709{ 3.2404542f, -1.5371385f, -.4985314f,
                                       -.9692660f, 1.8760108f,  .0415560f,
                                       .0556434f,  -.2040259f,  1.0572252f };
constexpr std::array<float, 9> rec2020{
  1.7166511880f, -.3556707838f, -.2533662814f, -.6666843518f, 1.6164812366f,
  .0157685458f,  .0176398574f,  -.0427706133f, .9421031212f
};

cmsMAT3
_rows (const std::array<float, 9> &rows)
{
  cmsMAT3 m;
  for (int i = 0; i < 9; ++i)
    m.v[i / 3].n[i % 3] = rows[i];
  return m;
}

input_facts
_linear_camera (const decoded_image &frame, pixel_rect area)
{
  auto f = frame.facts;
  if (f.fourth)
    {
      const operation_context context{ .frame = original_frame (frame),
                                       .window = tag<space::output> (area),
                                       .working = DT_COLORSPACE_LIN_REC709 };
      const auto matrix = camera_to_working (context);
      const auto gains = sensor_gains ({}, f);
      const auto &n = *f.as_shot_neutral;
      const std::array channels{ n[0], n[1], n[2], f.fourth->neutral };
      std::array<float, 3> neutral{};
      for (int c = 0; c < 4; ++c)
        for (int i = 0; i < 3; ++i)
          neutral[i] += matrix[c * 3 + i] * gains[c] * channels[c];
      if (std::ranges::min (neutral) <= 0)
        throw std::invalid_argument (_ ("invalid four-color white balance"));
      const float maximum = std::ranges::max (neutral);
      for (auto &v : neutral)
        v /= maximum;
      f.as_shot_neutral = neutral;
      f.xyz_to_camera = rec709;
      f.fourth.reset ();
    }
  f.decoder = image_decoder::linear_raw;
  f.full = f.active = area;
  f.floating_raw = false;
  f.black = {};
  f.white = 65535;
  f.xtrans.reset ();
  f.pre_gain.reset ();
  f.post_gain.reset ();
  return f;
}

struct raw_result
{
  input_facts camera;
  sample_buffer<std::uint16_t> codes;
  std::string stem;
};

raw_result
_raw (const document_data &doc, const decoded_image &frame,
      const ai::inference &network, const restore_settings &s,
      std::stop_token stop)
{
  const auto &f = frame.facts;
  if (!f.traits ().color_sensor () || f.fuji_rotation_pos)
    throw std::invalid_argument (_ ("unsupported sensor for raw denoise"));
  const std::string stem
      = f.kind () == input_kind::bayer ? "model_bayer"
        : f.xtrans && network.package.available ("model_xtrans")
            ? "model_xtrans"
            : "model_linear";
  if (!network.package.available (stem))
    throw std::invalid_argument (
        _ ("selected model does not support this task"));
  const auto policy = network.package.variant (stem);
  if (f.kind () == input_kind::bayer)
    {
      const auto raw = normalized_mosaic (frame);
      auto output = ai::restore_bayer (
          network, raw, f, _balance (f, policy.balance), s.parameters, stop);
      return { f, ai::restore_codes (frame, output), stem };
    }

  const auto original = _sensor (doc, frame, stop);
  auto camera = _linear_camera (frame, original.bounds ());
  const auto wb = _balance (camera, policy.balance);
  auto transform = diagonal ({ { wb[0], wb[1], wb[2] } });
  if (camera.xyz_to_camera && policy.primaries != DT_COLORSPACE_NONE)
    {
      const auto from_xyz = _rows (
          policy.primaries == DT_COLORSPACE_LIN_REC709 ? rec709 : rec2020);
      transform = product (
          product (from_xyz, inverse (_rows (*camera.xyz_to_camera))),
          transform);
    }
  const auto convert = [] (const image_buffer &pixels, const cmsMAT3 &matrix)
    {
      return on_host (
          [&] (device_chain &chain)
            { return apply_matrix (chain, pixels, columns (matrix)); });
    };
  auto result = ai::restore_linear (
      network,
      s.parameters.strength ? convert (original, transform) : original, stem,
      s.parameters, stop);
  if (s.parameters.strength)
    result = convert (result, inverse (transform));
  check_canceled (stop);
  auto codes
      = sample_buffer<std::uint16_t>::allocate (camera.full, result.format ());
  if (dt_hl_pack_u16_cpu (result.raw (), 0, 0, 65535, codes.raw ()))
    throw std::runtime_error (_ ("cannot pack linear DNG"));
  return { std::move (camera), std::move (codes), stem };
}

std::string
_recipe (const ai::inference &network, const restore_settings &s,
         const std::string &task, const std::string &stem = {})
{
  auto &p = network.provider;
  auto &m = network.package;
  auto text = std::format (
      "{} model={} version={} provider={} runtime={} device={} scale={} "
      "strength={} preserve={} tile={} bits={} compression={} profile={}",
      task, m.id, m.version, p.name, p.runtime, p.device, s.parameters.scale,
      s.parameters.strength, s.parameters.preserve,
      stem.empty () ? s.parameters.tile : m.variant (stem).tile,
      sample_bits (s.depth), s.compression, int (s.profile));
  if (!stem.empty ())
    text += " graph=" + stem;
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
          auto doc = _document (store, source);
          std::string recipe;
          if (s->raw)
            {
              const auto &bytes
                  = doc.resources.originals.at (source.version.source)
                        .value ();
              auto frame = decode_source (bytes);
              const auto output = _raw (doc, frame, *network, *s, stop);
              write_dng (file.fd, output.camera, output.codes, stop,
                         frame.metadata,
                         dng_source{ bytes, source.path.filename ().string (),
                                     s->mark_output });
              recipe = _recipe (*network, *s, _task (*s), output.stem);
            }
          else
            {
              recipe = _recipe (*network, *s, _task (*s));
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
            }
          recipe += " edit="
                    + ai::digest (pinned_asset (encode_edit (doc.root)).id ());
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
  auto output = _raw (doc, original, model, settings, stop);
  auto render = [&] (const decoded_image &frame, const valid_edit &root)
    {
      auto request = capture_request (
          root, doc.resources, { .region = photo_bounds (*root, frame) });
      auto evaluated = render_dispatch{}.render (request, frame, stop);
      return _convert (evaluated.pixels, root->working,
                       DT_COLORSPACE_LIN_REC709);
    };
  edit preview = *doc.root;
  std::erase_if (preview.stack, [] (const instance &item)
                   { return item.params.is<ops::rawdenoise_settings> (); });
  auto before = render (original, checked (validate_order (preview)));
  if (output.camera.kind () == input_kind::linear_raw)
    {
      // evaluate the same quantized camera codes and RGB edit as on reopen
      const auto &codes = output.codes;
      original.pixels = unpack_samples<std::uint16_t> (
          output.camera.full,
          { codes.samples ().data_handle (),
            std::size_t (codes.row_stride ()) * codes.bounds ().height },
          4, 1.f, { .padding = true });
      preview.input = output.camera.traits ();
      std::erase_if (preview.stack,
                     [] (const instance &item)
                       {
                         return operation (item.params.name)
                                    .formats (input_kind::linear_raw)
                                    .reads
                                == picture::mosaic;
                       });
      preview.stack.front ().params = rawprepare_settings{};
      if (preview.input.color == sensor_color::unknown)
        preview.stack.front ().params = rawprepare_settings{ _balance (
            output.camera, ai::white_balance::as_shot) };
    }
  else
    original.pixels = output.codes;
  original.facts = std::move (output.camera);
  return { before,
           render (original, checked (validate_order (std::move (preview)))) };
}
}
