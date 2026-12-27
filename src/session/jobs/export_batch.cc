/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "session/jobs/export_batch.h"
#include "codecs/input.h"
#include "runtime/photo.h"

#include <algorithm>
#include <cmath>
#include <glib/gi18n.h>
#include <limits>
#include <set>

namespace dt
{
static handoff_status
_handoff (catalog_store &store, const handoff_request &request,
          const handoff_destination &destination, bool retry,
          std::stop_token stop)
{
  if (destination.id != request.destination || !destination.submit)
    throw std::invalid_argument ("wrong handoff destination");
  check_canceled (stop);
  const auto claim = catalog_detail::claim_handoff (
      store, request, destination.deduplicates, retry);
  if (!claim.submit)
    return claim.record.status;

  handoff_status status;
  try
    {
      check_canceled (stop);
      status = destination.submit (claim.record.request, stop);
    }
  catch (...)
    {
      // cancellation can race acceptance. only the receiver can certify
      // non-delivery.
      status = handoff_status::unknown;
    }
  try
    {
      return confirm_handoff (store, claim.record, status);
    }
  catch (const catalog_error &)
    {
      // the submission may have succeeded. the durable pending row blocks
      // blind retry.
      return handoff_status::unknown;
    }
}

handoff_status
deliver_handoff (catalog_store &store, const handoff_request &request,
                 const handoff_destination &destination, std::stop_token stop)
{
  return _handoff (store, request, destination, false, stop);
}

handoff_status
retry_handoff (catalog_store &store, std::string_view key,
               const handoff_destination &destination, std::stop_token stop)
{
  const auto prior = find_handoff (store, key);
  if (!prior)
    throw std::invalid_argument ("no such handoff");
  return _handoff (store, prior->request, destination, true, stop);
}

export_batch
capture_batch (const browse_targets &targets,
               const std::function<pinned_export (version_id)> &pin)
{
  export_batch batch{ targets.generation, {} };
  std::set<std::filesystem::path> paths;
  for (const auto version : targets.versions)
    {
      auto item = pin (version);
      validate_export (item);
      if (!paths.insert (item.output.path.lexically_normal ()).second)
        throw std::invalid_argument ("duplicate batch output path");
      batch.items.push_back ({ version, std::move (item) });
    }
  return batch;
}

static std::vector<batch_outcome>
_run (std::vector<batch_outcome> results, std::stop_token stop,
      const file_handoff &after_file, auto prepare)
{
  for (std::size_t i = 0; i < results.size () && !stop.stop_requested (); ++i)
    {
      auto &out = results[i];
      try
        {
          std::optional<decoded_image> decoded;
          const batch_item &item = prepare (i, decoded);
          const auto &job = item.submission;
          auto file = decoded ? deliver_decoded (job, *decoded, stop)
                              : deliver_file (job, stop);
          out.file = reconcile_file (out.path, std::move (file));
          if (!after_file || out.file->status != file_status::delivered
              || stop.stop_requested ())
            continue;
          try
            {
              out.handoff = after_file (item, *out.file, stop);
            }
          catch (...)
            {
              out.handoff = handoff_status::unknown;
            }
        }
      catch (const job_canceled &)
        {
          break;
        }
      catch (const std::exception &e)
        {
          out.file = file_result{ file_status::failed, {}, e.what () };
        }
    }
  return results;
}

std::vector<batch_outcome>
run_batch (const export_batch &batch, std::stop_token stop,
           const file_handoff &after_file)
{
  std::vector<batch_outcome> results;
  for (const auto &item : batch.items)
    results.push_back ({ item.version, item.submission.output.path });
  return _run (std::move (results), stop, after_file,
               [&] (std::size_t i, auto &) -> const batch_item &
                 { return batch.items[i]; });
}

std::span<const export_format_info>
export_formats ()
{
  using enum export_format;
  using enum precision;
  const auto fixed = [] (dt_colorspaces_color_profile_type_t type)
    {
      return dt_color_target_t{ type, "", DT_INTENT_RELATIVE_COLORIMETRIC, 0,
                                DT_HDR_REFERENCE_WHITE_NITS };
    };
  static const export_format_info formats[]{
    { tiff, "TIFF", ".tif", { u16, u8, f16, f32 } },
    { png, "PNG", ".png", { u16, u8 } },
    { jpeg, "JPEG", ".jpg", { u8 }, true },
    { ppm, "PPM", ".ppm", { u16 }, true, fixed (DT_COLORSPACE_REC709) },
    { pfm, "PFM", ".pfm", { f32 }, true, fixed (DT_COLORSPACE_LIN_REC709) },
    { pdf, "PDF", ".pdf", { u8, u16 } },
    { jxl, "JPEG XL", ".jxl", { u16, u8, u10, u12, f16, f32 } },
    { heif, "HEIF", ".heic", { u10, u8, u12 } },
    { webp, "WebP", ".webp", { u8 } },
    { exr,
      "OpenEXR",
      ".exr",
      { f16, f32 },
      false,
      fixed (DT_COLORSPACE_LIN_REC709) },
    { j2k, "JPEG 2000", ".jp2", { u16, u8, u10, u12 }, true },
    { avif, "AVIF", ".avif", { u10, u8, u12 } },
    { xcf, "XCF", ".xcf", { u16, u8, f16, f32 } },
    { copy, "copy", "", {} }
  };
  return formats;
}

export_output
file_destination (const export_settings &settings, const library_item &item,
                  const std::filesystem::path &original)
{
  auto output = settings.output;
  std::string name;
  const auto pattern = std::string_view (settings.pattern);
  for (std::size_t i = 0; i < pattern.size ();)
    {
      const auto remaining = pattern.substr (i);
      if (remaining.starts_with ("{name}"))
        {
          name += original.stem ().string ();
          i += 6;
        }
      else if (remaining.starts_with ("{version}"))
        {
          name += std::to_string (item.version.id.value);
          i += 9;
        }
      else
        name += pattern[i++];
    }
  if (name.empty () || name == "." || name == ".."
      || name.find ('/') != name.npos)
    throw std::invalid_argument (_ ("enter a filename without a folder"));
  const auto &format = *std::ranges::find (export_formats (), output.format,
                                           &export_format_info::format);
  output.path /= name
                 + (format.format == export_format::copy
                        ? original.extension ().string ()
                        : format.extension);
  for (const auto &key : settings.metadata)
    {
      if (auto value = item.facts.metadata.find (key);
          value != item.facts.metadata.end ())
        output.metadata[key] = value->second;
      else if (auto value = item.source_metadata.find (key);
               value != item.source_metadata.end ())
        output.metadata[key] = value->second;
    }
  return output;
}

render_options
delivery_options (const photo_delivery &delivery, const edit &image,
                  const decoded_image &original, color_model model)
{
  const auto full = photo_bounds (image, original);
  render_options options{ full };
  options.depth = delivery.depth;
  options.dithering = delivery.dithering;
  options.plane = delivery.plane;
  options.format = { model, model == color_model::cmyk ? channel_role::ink
                                                       : channel_role::alpha };
  if (delivery.max_width || delivery.max_height)
    {
      const auto scale = [] (int limit, int extent)
        {
          if (!limit)
            return std::numeric_limits<double>::infinity ();
          // the output grid rounds up, so a one-ulp overshoot adds a whole
          // pixel
          const auto ratio = double (limit) / extent;
          return ratio * extent > limit ? std::nextafter (ratio, 0.) : ratio;
        };
      options.grid.scale = std::min (scale (delivery.max_width, full.width),
                                     scale (delivery.max_height, full.height));
      if (!delivery.upscale)
        options.grid.scale = std::min (options.grid.scale, 1.);
      options.region = photo_bounds (image, original, options);
    }
  return options;
}

std::vector<batch_outcome>
run_batch (const photo_batch &batch, std::stop_token stop,
           const file_handoff &after_file)
{
  std::set<std::filesystem::path> paths;
  std::vector<batch_outcome> results;
  for (const auto &item : batch.items)
    {
      const auto path = std::filesystem::absolute (item.output.path);
      if (!paths.insert (path.lexically_normal ()).second)
        throw std::invalid_argument ("duplicate batch output path");
      results.push_back ({ item.version, path });
    }
  const auto &delivery = batch.delivery;
  return _run (
      std::move (results), stop, after_file,
      [&] (std::size_t i, auto &decoded)
        {
          const auto &item = batch.items[i];
          const auto &image = *item.root;
          const auto &resources = item.resources;
          const auto &source = resources.originals.at (image.source);
          if (!source)
            throw std::invalid_argument ("original is offline or has changed");
          std::optional<pinned_asset> profile;
          if (!delivery.profile && image.output_profile)
            profile = resources.assets.at (*image.output_profile);
          const auto target = bind_delivery (image.output, std::move (profile),
                                             delivery.profile);
          decoded = decode_original (image, resources);
          check_canceled (stop);
          const auto options
              = delivery_options (delivery, image, *decoded, target.model);
          auto job = pin_export (item.root, resources, options, item.output,
                                 target);
          if (batch.create_directories)
            {
              validate_export (job);
              check_canceled (stop);
              std::filesystem::create_directories (
                  job.output.path.parent_path ());
            }
          job.execution = batch.execution;
          return batch_item{ item.version, std::move (job) };
        });
}
}
