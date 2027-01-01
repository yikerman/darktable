/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "session/jobs/export_batch.h"
#include "codecs/input.h"
#include "runtime/photo.h"
#include "session/jobs/sidecar.h"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <format>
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

void
validate_masks (const photo_delivery &delivery, const export_output &output)
{
  const bool named = !delivery.mask.empty ();
  const bool single = delivery.plane || named;
  if ((named && delivery.plane)
      || (!named && bool (delivery.plane) != bool (output.mask_name))
      || (output.mask_name && output.mask_name->empty ())
      || (delivery.all_masks && single)
      || ((delivery.all_masks || single) && !supports_masks (output.format)))
    throw std::invalid_argument (_ ("invalid mask layer selection"));
}

render_options
delivery_options (const photo_delivery &delivery, const edit &image,
                  const decoded_image &original, color_model model)
{
  const auto full = photo_bounds (image, original);
  render_options options{ full };
  options.purpose = render_purpose::export_file;
  options.all_masks = delivery.all_masks;
  options.depth = delivery.depth;
  options.dithering = delivery.dithering;
  options.filters = delivery.filters;
  options.plane = delivery.plane;
  if (!delivery.mask.empty ())
    {
      for (const auto &[id, plane] : image.masks)
        if (plane.name == delivery.mask)
          {
            if (options.plane)
              throw std::invalid_argument (_ ("ambiguous mask name"));
            options.plane = id;
          }
      if (!options.plane)
        throw std::invalid_argument (_ ("no mask with this name"));
    }
  options.format = { model, model == color_model::cmyk ? channel_role::ink
                                                       : channel_role::alpha };
  if (delivery.scale || delivery.max_width || delivery.max_height)
    {
      const auto ratio = [] (int limit, int extent)
        {
          return limit ? double (limit) / extent
                       : std::numeric_limits<double>::infinity ();
        };
      const double scale
          = std::min (delivery.upscale ? 100. : 1.,
                      delivery.scale.value_or (std::min (
                          ratio (delivery.max_width, full.width),
                          ratio (delivery.max_height, full.height))));
      options.grid.scale = scale;
      options.resize_early = !delivery.high_quality && scale < 1;
      options.region = photo_bounds (image, original, options);
      // the sampling grid covers partial edge pixels, file dimensions count
      // whole pixels
      options.region.width = std::min (options.region.width,
                                       int (std::floor (scale * full.width)));
      options.region.height = std::min (
          options.region.height, int (std::floor (scale * full.height)));
      if (!options.region.width || !options.region.height)
        throw std::invalid_argument (_ ("export size is less than one pixel"));
    }
  return options;
}

static pinned_export
_pin (const photo_export &item, const photo_delivery &delivery,
      std::optional<decoded_image> &decoded, std::stop_token stop)
{
  validate_masks (delivery, item.output);
  if (item.output.format == export_format::copy)
    return pin_export (item.root, item.resources, {}, item.output);

  const auto &image = *item.root;
  const auto &resources = item.resources;
  if (!resources.originals.at (image.source))
    throw std::invalid_argument ("original is offline or has changed");
  std::optional<pinned_asset> profile;
  if (!delivery.profile && image.output_profile)
    profile = resources.assets.at (*image.output_profile);
  const auto target
      = bind_delivery (image.output, std::move (profile), delivery.profile);
  decoded = decode_original (image, resources);
  check_canceled (stop);
  auto options = delivery_options (delivery, image, *decoded, target.model);
  if (item.variables)
    {
      auto v = *item.variables;
      const auto crop = photo_bounds (image, *decoded);
      v.crop = { crop.width, crop.height };
      v.exported = { options.region.width, options.region.height };
      options.variables
          = std::make_shared<const output_variables> (std::move (v));
    }
  auto output = item.output;
  if (!delivery.mask.empty () && !output.mask_name)
    output.mask_name = delivery.mask;
  return pin_export (item.root, resources, std::move (options),
                     std::move (output), target);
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
  return _run (
      std::move (results), stop, after_file,
      [&] (std::size_t i, auto &decoded)
        {
          const auto &item = batch.items[i];
          auto job = _pin (item, batch.delivery, decoded, stop);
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

void
set_export_size (photo_delivery &delivery, const export_size &size)
{
  delivery.scale.reset ();
  delivery.max_width = delivery.max_height = 0;
  if (size.unit == size_unit::scale)
    {
      const auto part = [] (std::string_view s)
        {
          if (s.empty ())
            return 1.;
          double v;
          const auto end = s.data () + s.size ();
          auto [p, ec]
              = std::from_chars (s.data (), end, v, std::chars_format::fixed);
          if (ec != std::errc{} || p != end || !std::isfinite (v) || v < 0)
            throw std::invalid_argument (_ ("invalid scale"));
          return v == 0 ? 1. : v;
        };
      const auto factor = std::string_view (size.factor);
      const auto slash = factor.find ('/');
      delivery.scale
          = part (factor.substr (0, slash))
            / (slash == factor.npos ? 1. : part (factor.substr (slash + 1)));
      return;
    }
  if (size.dpi < 72 || size.dpi > 9600)
    throw std::invalid_argument (_ ("invalid print resolution"));
  const auto pixels = [&] (double length)
    {
      const auto value
          = size.unit == size_unit::pixels
                ? length
                : std::ceil (float (length) * size.dpi
                             / (size.unit == size_unit::cm ? 2.54f : 1.f));
      if (!(value >= 0 && value <= 1000000) || value != std::floor (value))
        throw std::invalid_argument (_ ("invalid export dimension"));
      return int (value);
    };
  delivery.max_width = pixels (size.width);
  delivery.max_height = pixels (size.height);
}

export_size
convert_export_size (export_size size, size_unit unit)
{
  if (size.unit == unit)
    return size;
  if (size.unit == size_unit::scale)
    size.unit = size_unit::pixels;
  photo_delivery d;
  set_export_size (d, size);
  const auto length = [&] (int pixels) -> double
    {
      if (unit == size_unit::pixels || unit == size_unit::scale)
        return pixels;
      const float units = unit == size_unit::cm ? 2.54f : 1.f;
      auto x = float (pixels) * units / size.dpi;
      while (std::ceil (x * size.dpi / units) > pixels)
        x = std::nextafter (x, 0.f);
      return x;
    };
  size.unit = unit;
  size.width = length (d.max_width);
  size.height = length (d.max_height);
  return size;
}

static const export_format_info &
_format (export_format format)
{
  const auto formats = export_formats ();
  auto it = std::ranges::find (formats, format, &export_format_info::format);
  if (it == formats.end () || !format_available (format))
    throw std::invalid_argument (_ ("encoder unavailable"));
  return *it;
}

export_settings
default_export (export_format format)
{
  const auto &info = _format (format);
  const auto supports = supported_metadata (format);
  export_settings s;
  s.output.format = format;
  s.output.discard_alpha = info.opaque;
  if (!info.depths.empty ())
    s.delivery.depth = info.depths.front ();
  if (info.profile)
    s.target = *info.profile;
  s.pattern = "$(FILE_FOLDER)/darktable_exported/$(FILE_NAME)";
  s.exif = supports.exif;
  s.tags = s.rating = supports.xmp;
  if (supports.xmp)
    s.metadata = { "artist", "creator",     "copyright", "rights",
                   "title",  "description", "publisher" };
  return s;
}

export_metadata
select_metadata (const export_settings &s, const output_variables &v)
{
  export_metadata chosen;
  chosen.exif = s.exif;
  chosen.resolution
      = s.size.unit == size_unit::inch || s.size.unit == size_unit::cm
            ? s.size.dpi
            : 300;
  chosen.iptc = s.iptc;
  if (s.rating)
    chosen.rating = v.stars;
  if (s.tags)
    chosen.flat_tags = v.flat_tags;
  if (s.hierarchy)
    chosen.hierarchical_tags = v.hierarchical_tags;
  for (const auto &key : s.metadata)
    if (const auto i = v.metadata.find (key);
        i != v.metadata.end () && !i->second.empty ())
      {
        if (key == "creator")
          chosen.authors.push_back (i->second);
        else if (key == "rights")
          chosen.text["copyright"] = i->second;
        else if (key == "publisher")
          chosen.custom.emplace ("Xmp.dc.publisher", i->second);
        else if (key.starts_with ("Xmp."))
          chosen.custom.emplace (key, i->second);
        else
          chosen.text[key] = i->second;
      }
  if (s.gps)
    if (const auto i = v.metadata.find ("gps");
        i != v.metadata.end () && !i->second.empty ())
      chosen.location = geo::parse_point (i->second);
  for (const auto &[key, pattern] : s.formulas)
    chosen.custom.emplace (
        key, expand_variables (pattern, v, variable_context::text));
  return chosen;
}

static std::filesystem::path
_numbered (const std::filesystem::path &path, unsigned number)
{
  if (!number)
    return path;
  return path.parent_path ()
         / std::format ("{}_{:02}{}", path.stem ().string (), number,
                        path.extension ().string ());
}

std::vector<photo_batch>
capture_exports (catalog_store &store, std::span<const version_id> ids,
                 std::span<const export_settings> settings,
                 const live_export *live, bool sidecars, std::stop_token stop)
{
  namespace fs = std::filesystem;
  original_bindings originals;
  const bool copies_only
      = !sidecars
        && std::ranges::all_of (
            settings, [] (const auto &s)
              { return s.output.format == export_format::copy; });
  const auto load = [&] (revision_id revision)
    {
      if (!copies_only)
        return load_revision (store, revision, originals);

      auto doc = load_owned_revision (store, revision);
      const auto source = doc.root->source;
      auto [it, fresh] = originals.try_emplace (source);
      if (fresh)
        {
          auto file = resolve_source (store, source);
          if (auto *value = std::get_if<resolved_source> (&file))
            it->second = std::move (value->source);
        }
      doc.resources.originals.at (source) = it->second;
      return doc;
    };
  std::map<version_id, live_export> documents;
  std::map<std::string, edit_style> styles;
  std::set<fs::path> reserved;
  auto environment = capture_environment ();
  std::vector<photo_batch> result;
  for (const auto &s : settings)
    {
      check_canceled (stop);
      const auto &info = _format (s.output.format);
      const bool copy = info.format == export_format::copy;
      if (!sidecars)
        validate_masks (s.delivery, s.output);
      auto &batch = result.emplace_back ();
      batch.delivery = s.delivery;
      if (!sidecars && !copy)
        {
          if (!s.style.empty () && !styles.contains (s.style))
            styles.emplace (s.style, load_style (store, s.style));
          if (s.target.type != DT_COLORSPACE_NONE)
            {
              std::optional<pinned_asset> profile;
              if (s.target.type == DT_COLORSPACE_FILE)
                {
                  const auto &bound = s.delivery.profile;
                  if (bound && *s.target.filename
                      && bound->settings.type == DT_COLORSPACE_FILE
                      && std::string_view (bound->settings.filename)
                             == s.target.filename)
                    profile = bound->profile;
                  else
                    profile = pinned_asset::read (s.target.filename);
                  if (!profile)
                    throw std::invalid_argument (
                        _ ("cannot read ICC profile"));
                }
              batch.delivery.profile
                  = bind_target (s.target, std::move (profile));
            }
        }
      set_export_size (batch.delivery, s.size);
      batch.create_directories = true;
      batch.unique = s.conflict == export_conflict::unique;
      batch.sidecars = sidecars;
      auto pattern = s.pattern;
      if (ids.size () > 1 && !pattern.contains ('$'))
        pattern += "_$(SEQUENCE)";
      unsigned sequence = 0;
      for (const auto id : ids)
        {
          check_canceled (stop);
          auto v
              = capture_output_variables (store, id,
                                          { s.omit_hierarchy.value_or (false),
                                            s.include_private, s.synonyms },
                                          s.gps, s.hidden);
          v.jobcode = "export";
          v.environment = environment;
          v.sequence = ++sequence;
          if (v.path.empty ())
            throw std::invalid_argument (
                _ ("original has no primary location"));
          const auto ext = copy ? v.path.extension ().string ()
                                : std::string (info.extension);
          if (!ext.empty ())
            v.export_extension = ext.substr (1);
          v.maximum = { batch.delivery.max_width, batch.delivery.max_height };
          if (!documents.contains (id))
            {
              if (live && id == live->version)
                documents.emplace (id, *live);
              else
                {
                  const auto version = find_version (store, id);
                  if (!version || !version->head)
                    throw std::invalid_argument (
                        _ ("version has no saved edit"));
                  auto doc = load (*version->head);
                  documents.emplace (id,
                                     live_export{ id, std::move (doc.root),
                                                  std::move (doc.resources) });
                }
            }
          auto doc = documents.at (id);
          if (!copy && !sidecars && !s.style.empty ())
            doc.root = checked (preview_styles (
                store, id, doc.root, std::span (&styles.at (s.style), 1),
                s.style_mode, doc.resources));
          auto output = s.output;
          const auto needs_size = [] (std::string_view text)
            { return text.contains ("WIDTH") || text.contains ("HEIGHT"); };
          if (!copy && !sidecars
              && (needs_size (pattern)
                  || std::ranges::any_of (
                      s.formulas, [&] (auto &entry)
                        { return needs_size (entry.second); })))
            {
              if (!doc.resources.originals.at (doc.root->source))
                throw std::invalid_argument (
                    _ ("original is offline or has changed"));
              const auto decoded = decode_original (
                  *doc.root, doc.resources,
                  [stop] (std::size_t) { check_canceled (stop); });
              check_canceled (stop);
              const auto crop = photo_bounds (*doc.root, decoded);
              const auto bounds = delivery_options (batch.delivery, *doc.root,
                                                    decoded, color_model::rgb)
                                      .region;
              v.crop = { crop.width, crop.height };
              v.exported = { bounds.width, bounds.height };
            }
          if (sidecars)
            {
              output.path = v.path;
              output.selected_metadata = select_metadata (s, v);
              batch.items.push_back (
                  { id, doc.root, doc.resources, std::move (output) });
              continue;
            }
          const bool newer = s.conflict == export_conflict::newer;
          output.collision = newer || s.conflict == export_conflict::replace
                                 ? collision_policy::replace
                                 : collision_policy::skip;
          const auto changed
              = newer ? std::optional (
                            read_activity (store, id).changed.value_or (
                                activity_time{}))
                      : std::nullopt;
          if (!copy && supported_metadata (info.format).xmp)
            output.selected_metadata = select_metadata (s, v);
          if (pattern.empty ())
            throw std::invalid_argument (_ ("empty export pattern"));
          std::shared_ptr<const output_variables> variables;
          if (!copy && uses_variables (*doc.root))
            variables = std::make_shared<const output_variables> (v);
          for (const auto &name : expand_paths (pattern, v))
            {
              check_canceled (stop);
              fs::path path (name);
              if (name.empty () || name.contains ('\0')
                  || path.filename () == "." || path.filename () == "..")
                throw std::invalid_argument (
                    _ ("missing or invalid export filename"));
              if (path.filename ().empty ())
                path /= v.path.stem ();
              if (!s.output.path.empty ())
                {
                  if (path.is_absolute ()
                      || std::ranges::find (path, "..") != path.end ())
                    throw std::invalid_argument (
                        _ ("filename leaves the chosen export folder"));
                  path = s.output.path / path;
                }
              if (g_ascii_strcasecmp (path.extension ().c_str (),
                                      ext.c_str ()))
                path += ext;
              path = fs::absolute (path);
              for (unsigned n = 0;; ++n)
                {
                  output.path = _numbered (path, n);
                  if (batch.unique && fs::exists (output.path))
                    continue;
                  if (reserved.insert (output.path.lexically_normal ()).second)
                    break;
                }
              batch.items.push_back (
                  { id, doc.root, doc.resources, output, changed, variables });
            }
        }
    }
  return result;
}

std::vector<batch_outcome>
run_exports (std::span<const photo_batch> batches, std::stop_token stop,
             const std::function<void (std::size_t, std::size_t)> &progress)
{
  std::size_t total = 0;
  for (const auto &batch : batches)
    total += batch.items.size ();
  std::vector<batch_outcome> results;
  std::set<std::filesystem::path> delivered;
  for (const auto &batch : batches)
    for (auto item : batch.items)
      {
        if (progress)
          progress (results.size (), total);
        auto path = item.output.path;
        auto &out = results.emplace_back (item.version, path);
        try
          {
            if (batch.sidecars)
              {
                out.path += ".xmp";
                out.file = write_sidecar (
                    path, item.output.selected_metadata.value (), stop);
                continue;
              }
            for (unsigned n = 0; !stop.stop_requested (); ++n)
              {
                item.output.path = _numbered (path, n);
                const auto key
                    = std::filesystem::weakly_canonical (item.output.path);
                if (delivered.contains (key)
                    || (batch.unique
                        && std::filesystem::exists (item.output.path)))
                  continue;
                if (item.changed && std::filesystem::exists (item.output.path)
                    && std::chrono::floor<std::chrono::seconds> (
                           std::chrono::file_clock::to_sys (
                               std::filesystem::last_write_time (
                                   item.output.path)))
                           > *item.changed)
                  {
                    out.path = item.output.path;
                    out.file = file_result{ file_status::skipped,
                                            {},
                                            _ ("not modified since export") };
                    break;
                  }
                out = run_batch (photo_batch{ { item },
                                              batch.delivery,
                                              batch.execution,
                                              batch.create_directories },
                                 stop)
                          .front ();
                if (out.file && out.file->status == file_status::delivered)
                  delivered.insert (key);
                if (!batch.unique || !out.file
                    || out.file->status != file_status::skipped)
                  break;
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
}
