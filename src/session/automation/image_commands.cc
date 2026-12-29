/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "catalog/edit_presets.h"
#include "codecs/input.h"
#include "ops/sigmoid/settings.h"
#include "runtime/dispatch.h"
#include "runtime/photo.h"
#include "session/automation/handlers.h"
#include "session/jobs/film_jobs.hpp"
#include "session/prepare_import.h"

#include <algorithm>
#include <cmath>
#include <glib.h>
#include <limits>

namespace dt::automation
{
namespace fs = std::filesystem;

namespace
{
// owned by the jobs and results that still need its files
struct scratch
{
  fs::path path;
  scratch ()
  {
    auto pattern = (fs::temp_directory_path () / "darktable-XXXXXX").string ();
    if (!mkdtemp (pattern.data ()))
      throw std::system_error (errno, std::generic_category ());
    path = pattern;
  }
  scratch (const scratch &) = delete;
  ~scratch ()
  {
    std::error_code ignored;
    fs::remove_all (path, ignored);
  }
};

// a catalog edit pinned on the owner thread, or a file the worker still has to
// read
using source = std::variant<photo, fs::path>;

source
pin (context &c, const value &v, original_bindings &originals,
     render_purpose purpose, const list *changes = nullptr)
{
  if (const auto *path = v.as<std::string> ())
    return fs::path (*path);
  auto image = capture (c, target (c, v), originals, purpose);
  if (purpose == render_purpose::export_file)
    require_revision (v, image.version);
  const auto adding = [] (const value &step)
    {
      const auto *entry = step.as<record> ();
      const auto *spec
          = entry ? find_operation (get<std::string> (*entry, "operation"))
                  : nullptr;
      return spec && spec->uses_variables;
    };
  if (uses_variables (*image.root)
      || (changes && std::ranges::any_of (*changes, adding)))
    image.variables = std::make_shared<const output_variables> (
        capture_output_variables (c.store, image.version.id));
  return image;
}

photo
open (source from, std::stop_token stop)
{
  if (auto *stored = std::get_if<photo> (&from))
    return std::move (*stored);
  const auto prepared = inspect_import (
      read_import_file (std::get<fs::path> (from), stop), stop);
  photo result{ {}, prepared.defaults, {} };
  auto variables = output_variables{ .path = prepared.location,
                                     .metadata = prepared.metadata };
  variables.metadata.erase ("gps");
  result.variables
      = std::make_shared<const output_variables> (std::move (variables));
  auto bytes = pinned_source::read (prepared.location);
  if (!bytes || bytes->id () != prepared.defaults->source)
    throw std::runtime_error ("the original changed while it was read");
  result.resources.originals.emplace (prepared.defaults->source,
                                      std::move (bytes));
  return result;
}

const pinned_source &
original (const photo &p)
{
  const auto &bytes = p.resources.originals.at (p.root->source);
  if (!bytes)
    throw std::runtime_error ("the original is offline or has changed");
  return *bytes;
}

edit_session::snapshot
adjusted (const photo &p, const record &a)
{
  edit next = *p.root;
  const auto last
      = get_int (a, "history_end", std::numeric_limits<int>::max (), 0,
                 std::numeric_limits<int>::max ());
  while (next.stack.size () > std::size_t (last))
    {
      auto shorter = remove_instance (next, next.stack.back ().id);
      if (!shorter)
        reject ("the edit cannot be shown at this point of its history");
      next = **shorter;
    }
  if (get (a, "disable_tone_mappers", false))
    for (auto &item : next.stack)
      if (item.params.is<sigmoid_settings> ())
        item.enabled = false;
  const auto changes = get<list> (a, "changes");
  const auto start = present (validate_order (std::move (next)));
  if (changes.empty ())
    return start;

  edit_session session (start);
  edit_events unheard;
  edit_actions actions (session, unheard);
  change (session, actions, changes);
  return session.current ();
}

photo_delivery
preview (const record &a, int extent)
{
  photo_delivery delivery;
  delivery.high_quality = true;
  delivery.profile
      = bind_target ({ DT_COLORSPACE_SRGB, "", DT_INTENT_PERCEPTUAL, 0,
                       DT_HDR_REFERENCE_WHITE_NITS });
  delivery.depth = precision::u8;
  delivery.max_width = get_int (a, "width", 0, 0, 65535);
  delivery.max_height = get_int (a, "height", 0, 0, 65535);
  delivery.upscale = get (a, "upscale", false);
  if (!delivery.max_width && !delivery.max_height)
    delivery.max_width = delivery.max_height = extent;
  return delivery;
}
}

step
import_images (context &owner, const record &a)
{
  std::vector<fs::path> files;
  for (const auto &path : *find<list> (a, "paths"))
    files.emplace_back (*path.as<std::string> ());
  if (files.empty ())
    reject ("no paths given");
  import_options settings;
  const auto database = owner.store.file ();
  settings.recursive = get (a, "recursive", false);
  settings.ignore_jpeg = get (a, "ignore_jpeg", false);
  return work{ [=] (std::stop_token stop) -> finish
                 {
                   auto store = catalog_store::read_only (database);
                   auto batch
                       = prepare_imports (files, settings, stop, {}, &store);
                   return [batch = std::move (batch)] (context &c)
                     {
                       list images, failures;
                       if (!batch.photos.empty ())
                         for (const auto id :
                              import_photos (c.store, c.events, batch.photos))
                           images.push_back (id.value);
                       for (const auto &failure : batch.failures)
                         failures.push_back (failure);
                       reply result;
                       if (!failures.empty ())
                         {
                           result.status = outcome::failed;
                           result.message = std::to_string (failures.size ())
                                            + " files could not be imported";
                         }
                       else if (images.empty ())
                         result.message = "no photographs found";
                       result.body
                           = record{ { "images", std::move (images) },
                                     { "failures", std::move (failures) } };
                       return result;
                     };
                 } };
}

step
render (context &c, const record &a)
{
  original_bindings originals;
  auto from = pin (c, a.at ("photo"), originals, render_purpose::preview,
                   find<list> (a, "changes"));
  const auto delivery = preview (a, 1024);
  return work{
    [=, engine = c.options.execution] (std::stop_token stop) -> finish
      {
        const auto p = open (from, stop);
        const scratch folder;
        export_output output{ folder.path / "preview.png",
                              export_format::png };
        const auto done = run_batch (photo_batch{ { { p.version.id,
                                                      adjusted (p, a),
                                                      p.resources,
                                                      output,
                                                      {},
                                                      p.variables } },
                                                  delivery,
                                                  engine },
                                     stop);
        const auto &file = done.front ().file;
        if (!file)
          throw job_canceled{};
        if (file->status != file_status::delivered)
          throw std::runtime_error (file->message);
        const auto png = pinned_source::read (output.path);
        if (!png)
          throw std::runtime_error ("cannot read the preview");
        reply result;
        result.png.assign (png->bytes ().begin (), png->bytes ().end ());
        return [=] (context &) { return result; };
      }
  };
}

step
image_stats (context &c, const record &a)
{
  original_bindings originals;
  auto from = pin (c, a.at ("photo"), originals, render_purpose::preview,
                   find<list> (a, "changes"));
  const auto delivery = preview (a, 512);
  return work{
    [=, engine = c.options.execution] (std::stop_token stop) -> finish
      {
        const auto p = open (from, stop);
        const auto root = adjusted (p, a);
        const auto decoded = decode_original (*root, p.resources);
        check_canceled (stop);
        auto options
            = delivery_options (delivery, *root, decoded, color_model::rgb);
        options.purpose = render_purpose::preview;
        options.variables = p.variables;
        for (const auto kind :
             { measurement_kind::picker, measurement_kind::histogram })
          options.measurements.push_back (
              { kind, measurement_space::delivery, options.region });
        const auto request
            = capture_request (root, p.resources, options, delivery.profile);
        const auto image = engine->render (request, decoded, stop);
        const auto &spot
            = std::get<picker_values> (image.observations.at (0).values);
        const auto &scope
            = std::get<scope_counts> (image.observations.at (1).values);

        list channels;
        for (int c = 0; c < 3; ++c)
          {
            std::uint64_t total = 0;
            for (int bin = 0; bin < scope.bins; ++bin)
              total += scope.at (c, bin);
            // the bin holding the first sample at or beyond this fraction
            const auto percentile = [&] (double fraction)
              {
                std::uint64_t seen = 0;
                for (int bin = 0; bin < scope.bins; ++bin)
                  if ((seen += scope.at (c, bin))
                      >= std::max (1., std::ceil (fraction * total)))
                    return bin / double (scope.bins - 1);
                return 1.;
              };
            channels.push_back (
                record{ { "min", double (spot.minimum[c]) },
                        { "max", double (spot.maximum[c]) },
                        { "mean", double (spot.mean[c]) },
                        { "p1", percentile (.01) },
                        { "p50", percentile (.5) },
                        { "p99", percentile (.99) },
                        { "clipped_low", std::int64_t (scope.at (c, 0)) },
                        { "clipped_high",
                          std::int64_t (scope.at (c, scope.bins - 1)) } });
          }
        reply result;
        result.body
            = record{ { "width", std::int64_t (options.region.width) },
                      { "height", std::int64_t (options.region.height) },
                      { "channels", record{ { "red", channels[0] },
                                            { "green", channels[1] },
                                            { "blue", channels[2] } } } };
        return [=] (context &) { return result; };
      }
  };
}

step
get_metadata (context &c, const record &a)
{
  const auto version = image (c, a);
  const auto found = resolve_source (c.store, version.source);
  const auto *resolved = std::get_if<resolved_source> (&found);
  if (!resolved)
    throw rejection (outcome::failed,
                     "the original is offline or has changed");
  return work{
    [=, bytes = resolved->source] (std::stop_token) -> finish
      {
        const auto facts = decode_source (bytes).facts;
        record camera{ { "width", std::int64_t (facts.active.width) },
                       { "height", std::int64_t (facts.active.height) },
                       { "orientation",
                         std::int64_t (facts.exif_orientation) },
                       { "raw", facts.raw () },
                       { "exposure_bias", double (facts.camera_bias) } };
        if (facts.iso > 0)
          camera.emplace ("iso", double (facts.iso));
        if (facts.raw ())
          {
            list black;
            for (const auto level : facts.black)
              black.push_back (double (level));
            camera.emplace ("sensor",
                            record{ { "black", std::move (black) },
                                    { "white", double (facts.white) },
                                    { "baseline_exposure",
                                      double (facts.baseline_exposure) } });
          }
        return [=] (context &now)
          {
            const auto item = read_item (now.store, version.id);
            record metadata;
            for (const auto &[key, text] : item.source_metadata)
              metadata.insert_or_assign (key, text);
            for (const auto &[key, text] : item.facts.metadata)
              metadata.insert_or_assign (key, text);
            return reply{ .body = record{ { "id", version.id.value },
                                          { "metadata", metadata },
                                          { "camera", camera } } };
          };
      }
  };
}

static reply
_changed (const std::optional<style_change> &change, bool include_refused)
{
  if (!change)
    throw rejection (outcome::conflict, "an image changed, nothing was saved");
  list heads;
  for (const auto &update : change->updates)
    heads.push_back (record{ { "id", update.before.id.value },
                             { "revision", update.after.value } });
  record body{ { "images", std::move (heads) } };
  if (include_refused)
    {
      list refused;
      for (const auto &item : change->refused)
        refused.push_back (describe (item));
      body.emplace ("refused", std::move (refused));
    }
  return reply{ .body = std::move (body) };
}

// originals decode on the worker, all heads move together on the owner
static step
_replace (context &c, const std::vector<version_info> &versions,
          std::optional<edit_style> style)
{
  require_closed (c, versions);
  std::vector<photo> photos;
  original_bindings originals;
  for (const auto &v : versions)
    {
      if (v.head)
        {
          photos.push_back (capture (c, v, originals));
          continue;
        }
      const auto blank = document_session::open (c.store, v.id);
      photos.push_back ({ v, blank.editor.current (), blank.resources });
    }
  const auto database = c.store.file ();
  return work{
    [=] (std::stop_token stop) -> finish
      {
        std::vector<reset_target> resets;
        std::vector<photo> next;
        list refused;
        for (auto p : photos)
          {
            check_canceled (stop);
            auto decoded = decode_source (original (p));
            edit fresh = *initial_edit (decoded);
            // the delivery target is not part of the edit history
            fresh.output = p.root->output;
            fresh.output_profile = p.root->output_profile;
            if (!style)
              {
                auto &target = resets.emplace_back (
                    p.version, checked (validate_order (std::move (fresh))));
                target.original = geometry_of (original_frame (decoded));
                target.prepared = defaults_for (std::move (decoded.facts));
                if (p.root->output_profile)
                  target.output_profile
                      = p.resources.assets.at (*p.root->output_profile);
                continue;
              }
            auto change = overwrite_operations (std::move (fresh), p.root,
                                                style->fragment);
            if (change)
              change = check_frame (*change,
                                    geometry_of (original_frame (decoded)));
            if (!change)
              {
                refused.push_back (describe (
                    style_change::refusal{ p.version, change.error () }));
                continue;
              }
            p.root = *change;
            auto extra = style->resources;
            p.resources.revisions.merge (extra.revisions);
            p.resources.assets.merge (extra.assets);
            p.resources.originals.merge (extra.originals);
            next.push_back (std::move (p));
          }
        if (!style)
          {
            auto store = catalog_store::read_only (database);
            import_assets assets{ &store };
            for (auto &target : resets)
              {
                check_canceled (stop);
                assets.prepare (target.prepared, target.defaults,
                                read_metadata (store, target.version.source),
                                target.original);
              }
            return [resets = std::move (resets)] (context &now)
              {
                return _changed (reset_edits (now.store, now.events, resets),
                                 false);
              };
          }
        return [next = std::move (next), refused] (context &now)
          {
            auto result = save_all (now, next);
            if (auto *body = std::get_if<record> (&result.body))
              body->emplace ("refused", refused);
            return result;
          };
      }
  };
}

step
reset_history (context &c, const record &a)
{
  return _replace (c, targets (c, a), {});
}

step
apply_style (context &c, const record &a)
{
  const auto versions = targets (c, a);
  require_closed (c, versions);
  const auto style = load_style (c.store, *find<std::string> (a, "name"));
  if (get (a, "overwrite", false))
    return _replace (c, versions, style);

  const auto missing
      = catalog_detail::missing_style_frames (c.store, versions, style);
  if (missing.empty ())
    return _changed (dt::apply_style (c.store, c.events, versions, style),
                     true);
  return work{
    [=, path = c.store.file ()] (std::stop_token stop) -> finish
      {
        auto store = catalog_store::read_only (path);
        std::map<source_id, source_geometry> frames;
        for (const auto &[id, kind] : missing)
          {
            check_canceled (stop);
            const auto file = resolve_source (store, id);
            if (const auto *pinned = std::get_if<resolved_source> (&file))
              {
                const auto image = decode_source (pinned->source);
                if (image.facts.kind () == kind)
                  frames.emplace (id, geometry_of (original_frame (image)));
              }
          }
        check_canceled (stop);
        return [=] (context &now)
          {
            require_closed (now, versions);
            return _changed (catalog_detail::apply_styles (
                                 now.store, now.events, versions,
                                 { &style, 1 }, paste_mode::append, frames),
                             true);
          };
      }
  };
}

const char *
format_name (export_format format)
{
  return format_names[std::size_t (format)];
}

namespace
{
int
choice (std::span<const char *const> names, std::string_view text,
        const char *what)
{
  const auto it = std::ranges::find (names, text);
  if (it == names.end ())
    reject ("unknown " + std::string (what) + " " + std::string (text));
  return it - names.begin ();
}

export_format
infer_format (const fs::path &path)
{
  g_autofree char *lower = g_ascii_strdown (path.extension ().c_str (), -1);
  const std::string_view suffix = lower;
  if (suffix == ".tiff")
    return export_format::tiff;
  if (suffix == ".jpeg")
    return export_format::jpeg;
  if (suffix == ".heif")
    return export_format::heif;
  for (const auto &f : export_formats ())
    if (*f.extension && suffix == f.extension)
      return f.format;
  reject ("name an export format, the file name has none");
}

struct export_item
{
  value image;
  source from;
  export_output output{};
  std::string key{};
  std::optional<handoff_record> prior{};

  batch_outcome outcome{};
  std::optional<std::string> error{};
};

struct export_job
{
  std::optional<fs::path> out_path, out_dir;
  bool custom_pattern = false;
  list requested;
  export_settings settings;
  std::vector<export_item> items;
  photo_delivery delivery;
  std::shared_ptr<render_dispatch> engine;
  std::string key;
  std::weak_ptr<const registration> selected;
  std::optional<storage_batch> remote;
  std::shared_ptr<scratch> folder;
  bool canceled = false;

  std::shared_ptr<const registration>
  receiver () const
  {
    auto held = selected.lock ();
    // a nested command can still hold a removed callback alive
    return held && !held->revoked.stop_requested () ? held : nullptr;
  }

  std::shared_ptr<const registration>
  require_receiver (const context &c) const
  {
    if (key.empty ())
      return {};
    if (auto held = receiver ())
      return held;
    check_canceled (c.stop);
    throw rejection (outcome::unavailable, "the destination was removed");
  }
};

using batch = std::shared_ptr<export_job>;

template <typename T>
pending
await (std::future<T> result, auto resume)
{
  auto ready = std::move (result).share ();
  return { [ready]
             {
               return ready.wait_for (std::chrono::seconds (0))
                      == std::future_status::ready;
             },
           [ready, resume = std::move (resume)] (context &c)
             { return resume (c, ready); } };
}

const char *
status_name (const batch_outcome &o)
{
  constexpr const char *names[]{ "delivered", "skipped", "failed", "unknown" };
  return o.file ? names[std::size_t (o.file->status)] : "canceled";
}

const char *
status_name (handoff_status status)
{
  constexpr const char *names[]{ "unknown", "delivered", "undelivered" };
  return names[std::size_t (status)];
}

bool
settled (const export_item &item, const destination &receiver)
{
  if (!item.prior)
    return false;
  return item.prior->status == handoff_status::delivered
         || (item.prior->status == handoff_status::unknown
             && !(item.prior->deduplicated && receiver.deduplicates));
}

handoff_request
submission (const export_item &item, const destination &receiver)
{
  const auto &content = item.outcome.file->content.value ().bytes;
  handoff_request request{ item.key,
                           receiver.id,
                           { content.begin (), content.end () },
                           std::get<photo> (item.from).version.head };
  if (item.prior && item.prior->request != request)
    reject ("this key names an earlier edit of the image, use another key");
  return request;
}

reply
report (context &c, const export_job &job,
        const std::exception *error = nullptr)
{
  reply result;
  if (error)
    result.message = error->what ();
  list items;
  std::vector<version_id> exported;
  bool unknown = false, failed = error != nullptr, canceled = job.canceled;
  for (const auto &item : job.items)
    {
      const auto &o = item.outcome;
      record entry{ { "image", item.image } };
      const auto message = item.error ? *item.error
                           : o.file   ? o.file->message
                                      : "";
      failed |= item.error.has_value ();
      if (!job.folder && o.file)
        entry.emplace ("path", o.path.string ());
      if (!job.folder && std::holds_alternative<photo> (item.from) && o.file
          && o.file->status == file_status::delivered)
        exported.push_back (o.version);
      if (!o.handoff || o.file)
        {
          entry.emplace ("file", status_name (o));
          canceled |= !o.file;
          failed |= o.file && o.file->status == file_status::failed;
          unknown |= o.file && o.file->status == file_status::unknown;
        }
      if (!item.key.empty ())
        entry.emplace ("key", item.key);
      if (o.handoff)
        {
          entry.emplace ("delivery", status_name (*o.handoff));
          unknown |= *o.handoff == handoff_status::unknown;
          failed |= *o.handoff == handoff_status::undelivered;
        }
      if (!message.empty ())
        entry.emplace ("message", message);
      items.push_back (std::move (entry));
    }
  // a catalog failure cannot withdraw files already published
  if (!exported.empty ())
    try
      {
        record_delivery (c.store, c.events, exported, delivery::exported);
      }
    catch (const std::exception &error)
      {
        failed = true;
        result.message
            = std::string ("could not record export - ") + error.what ();
      }

  if (unknown)
    {
      result.status = outcome::unknown;
      result.message
          = "a delivery could not be confirmed and was not repeated";
    }
  else if (failed)
    {
      result.status = outcome::failed;
      if (result.message.empty ())
        result.message = "some images were not exported";
    }
  else if (canceled)
    {
      result.status = outcome::canceled;
      result.message = "canceled";
    }
  result.body = record{ { "items", std::move (items) } };
  return result;
}

step
finalize (context &c, const batch &job)
{
  if (auto target = job->receiver ())
    try
      {
        std::vector<batch_outcome> outcomes;
        for (const auto &item : job->items)
          outcomes.push_back (item.outcome);
        if (job->remote)
          return await (job->remote->end (outcomes),
                        [job] (context &now, const auto &done)
                          {
                            try
                              {
                                done.get ();
                              }
                            catch (const std::exception &error)
                              {
                                return report (now, *job, &error);
                              }
                            return report (now, *job);
                          });
        if (target->receiver.end)
          target->receiver.end (job->key, outcomes);
      }
    catch (const std::exception &error)
      {
        return report (c, *job, &error);
      }
  return report (c, *job);
}

step
deliver (context &c, const batch &job, std::size_t index = 0)
{
  for (; index < job->items.size (); ++index)
    {
      auto &item = job->items[index];
      auto &o = item.outcome;
      if (!item.key.empty () && o.file
          && o.file->status == file_status::delivered && !o.handoff)
        {
          if (c.stop.stop_requested ())
            job->canceled = true;
          else if (const auto selected = job->receiver ())
            try
              {
                const auto &receiver = selected->receiver;
                const auto request = submission (item, receiver);
                const delivered_file file{ job->key, o.version, item.output,
                                           index + 1, job->items.size () };
                if (job->remote)
                  {
                    const auto claim = catalog_detail::claim_handoff (
                        c.store, request, receiver.deduplicates,
                        item.prior.has_value ());
                    o.handoff = claim.record.status;
                    if (claim.submit)
                      return await (
                          job->remote->store (file),
                          [job, index, record = claim.record] (
                              context &now, const auto &answer)
                            {
                              // a lost answer after submission leaves the
                              // pending claim
                              auto &out = job->items[index].outcome;
                              try
                                {
                                  out.handoff = confirm_handoff (
                                      now.store, record, answer.get ());
                                }
                              catch (const std::exception &)
                                {
                                  out.handoff = handoff_status::unknown;
                                }
                              return deliver (now, job, index + 1);
                            });
                  }
                else
                  {
                    const handoff_destination send{
                      receiver.id, receiver.deduplicates,
                      [&] (const handoff_request &, std::stop_token)
                        { return receiver.store (file); }
                    };
                    o.handoff = item.prior ? retry_handoff (c.store, item.key,
                                                            send, c.stop)
                                           : deliver_handoff (c.store, request,
                                                              send, c.stop);
                  }
              }
            catch (const job_canceled &)
              {
                job->canceled = true;
              }
            catch (const std::exception &error)
              {
                item.error = error.what ();
              }
          else
            item.error = "the destination was removed";
        }
      // an interrupted retry cannot settle an earlier lost acknowledgement
      if (!o.handoff && item.prior)
        o.handoff = item.prior->status;
    }
  return finalize (c, job);
}

step
render_export (context &c, const batch &job)
{
  const auto selected = job->require_receiver (c);
  const auto &out_path = job->out_path, &out_dir = job->out_dir;
  const auto &settings = job->settings;
  original_bindings originals;
  std::set<fs::path> paths;
  for (const auto &v : job->requested)
    {
      export_item item{ v,
                        pin (c, v, originals, render_purpose::export_file) };
      job->require_receiver (c);
      library_item facts{};
      fs::path file;
      auto naming = settings;
      if (const auto *p = std::get_if<photo> (&item.from))
        {
          facts = read_item (c.store, p->version.id);
          item.image = p->version.id.value;
          item.outcome.version = p->version.id;
          file = version_location (c.store, p->version.id)
                     .value_or (fs::path{});
          if (file.empty ())
            reject ("the original of image "
                    + std::to_string (p->version.id.value)
                    + " has no location");
        }
      else
        {
          file = fs::absolute (std::get<fs::path> (item.from));
          if (!job->custom_pattern)
            naming.pattern = "{name}";
        }
      if (selected)
        {
          item.key
              = job->key + "/" + std::to_string (item.outcome.version.value);
          item.prior = find_handoff (c.store, item.key);
          if (item.prior
              && item.prior->request.destination != selected->receiver.id)
            reject ("this key belongs to another destination");
        }
      naming.output.path = job->folder ? job->folder->path
                           : out_dir
                               ? fs::absolute (*out_dir)
                               : file.parent_path () / "darktable_exported";
      item.output = file_destination (naming, facts, file.filename ());
      if (out_path)
        item.output.path = fs::absolute (*out_path);
      if (!paths.insert (item.output.path.lexically_normal ()).second)
        reject ("duplicate file names, include {version} in the pattern");
      item.outcome.path = item.output.path;
      job->items.push_back (std::move (item));
    }
  const bool create_directories = !job->folder && !out_path && !out_dir;

  for (auto &item : job->items)
    if (selected && settled (item, selected->receiver))
      item.outcome.handoff = item.prior->status;
  const auto finish_export
      = [job] (context &now) { return deliver (now, job); };
  return work{
    [job, create_directories, finish_export] (std::stop_token stop) -> finish
      {
        for (auto &item : job->items)
          {
            if (stop.stop_requested ())
              break;
            if (item.outcome.handoff)
              continue;
            try
              {
                const auto p = open (item.from, stop);
                const photo_batch batch{ { { item.outcome.version,
                                             p.root,
                                             p.resources,
                                             item.output,
                                             {},
                                             p.variables } },
                                         job->delivery,
                                         job->engine,
                                         create_directories };
                item.outcome = run_batch (batch, stop).front ();
              }
            catch (const job_canceled &)
              {
                break;
              }
            catch (const std::exception &error)
              {
                item.outcome.file
                    = file_result{ file_status::failed, {}, error.what () };
              }
          }
        return finish_export;
      },
    finish_export
  };
}

step
prepare_export (context &c, const batch &job)
{
  try
    {
      check_canceled (c.stop);
      return render_export (c, job);
    }
  catch (const job_canceled &)
    {
      job->canceled = true;
      return finalize (c, job);
    }
}

void
select_images (export_job &job, const std::vector<version_id> &ids,
               const std::vector<version_id> &chosen)
{
  list kept;
  for (const auto id : chosen)
    {
      const auto same = std::ranges::find (ids, id);
      kept.push_back (same == ids.end () ? value (id.value)
                                         : job.requested[same - ids.begin ()]);
    }
  job.requested = std::move (kept);
}

step
begin_export (context &c, const batch &job, bool supported)
{
  const auto selected = job->require_receiver (c);
  const auto format = job->settings.output.format;
  if (!supported)
    reject (selected->receiver.id + " does not accept "
            + std::ranges::find (export_formats (), format,
                                 &export_format_info::format)
                  ->name);
  check_canceled (c.stop);
  std::vector<version_id> ids;
  for (const auto &v : job->requested)
    {
      if (v.as<std::string> ())
        reject ("import a file before sending it to a destination");
      ids.push_back (target (c, v).id);
    }
  if (!job->out_path && !job->out_dir)
    job->folder = std::make_shared<scratch> ();
  if (job->remote && job->remote->begin)
    {
      auto result = job->remote->begin (format, ids);
      return await (
          std::move (result),
          [job, ids = std::move (ids)] (context &now, const auto &answer)
            {
              select_images (*job, ids, answer.get ());
              return prepare_export (now, job);
            });
    }
  if (selected->receiver.begin)
    select_images (*job, ids,
                   selected->receiver.begin (job->key, format, ids));
  return prepare_export (c, job);
}
}

step
export_images (context &c, const record &a)
{
  const auto &requested = *find<list> (a, "images");
  if (requested.empty ())
    reject ("no images given");
  const auto *out_path = find<std::string> (a, "out_path"),
             *out_dir = find<std::string> (a, "out_dir");
  const auto *format = find<std::string> (a, "format");
  if (out_path && (out_dir || requested.size () != 1))
    reject ("out_path names the file of a single image");

  auto job = std::make_shared<export_job> ();
  if (out_path)
    job->out_path = *out_path;
  if (out_dir)
    job->out_dir = *out_dir;
  job->requested = requested;
  job->engine = c.options.execution;
  auto &settings = job->settings;
  settings.output.format
      = format     ? export_format (choice (format_names, *format, "format"))
        : out_path ? infer_format (*out_path)
                   : export_format::jpeg;
  const auto &info = *std::ranges::find (
      export_formats (), settings.output.format, &export_format_info::format);
  if (!format_available (info.format))
    throw rejection (outcome::unavailable,
                     std::string (info.name) + " is not part of this build");
  settings.output.discard_alpha = info.opaque;
  settings.output.collision = get (a, "replace", false)
                                  ? collision_policy::replace
                                  : collision_policy::skip;
  for (const auto &[name, field] :
       { std::pair{ "quality", &export_output::quality },
         std::pair{ "compression", &export_output::compression } })
    if (a.contains (name))
      settings.output.*field = get_int (a, name, 0, 0, 100);
  for (const auto &name : get<list> (a, "metadata"))
    settings.metadata.insert (*name.as<std::string> ());
  if (const auto *pattern = find<std::string> (a, "pattern"))
    {
      settings.pattern = *pattern;
      job->custom_pattern = true;
    }

  job->delivery = preview (a, 0);
  job->delivery.profile.reset ();
  if (info.profile)
    job->delivery.profile = bind_target (*info.profile);
  if (!info.depths.empty ())
    job->delivery.depth = info.depths.front ();
  if (const auto *depth = find<std::string> (a, "depth"))
    {
      job->delivery.depth = precision (choice (depth_names, *depth, "depth"));
      if (std::ranges::find (info.depths, job->delivery.depth)
          == info.depths.end ())
        reject (std::string (info.name) + " does not store " + *depth
                + " samples");
    }

  if (const auto name = get<std::string> (a, "destination"); !name.empty ())
    {
      const auto found = c.destinations.find (name);
      if (found == c.destinations.end ())
        throw rejection (outcome::unavailable,
                         "no destination " + name + " is registered");
      const auto selected = found->second;
      job->selected = selected;
      job->key = get<std::string> (a, "key");
      if (job->key.empty ())
        {
          g_autofree char *fresh = g_uuid_string_random ();
          job->key = fresh;
        }
      if (selected->open)
        {
          job->remote
              = selected->open (selected->revoked.get_token (), c.stop);
          if (job->remote->supports)
            return await (
                job->remote->supports (info.format),
                [job] (context &now, const auto &answer)
                  { return begin_export (now, job, answer.get ()); });
        }
      const auto &target = selected->receiver;
      return begin_export (c, job,
                           !target.supports || target.supports (info.format));
    }
  if (a.contains ("key"))
    reject ("a key needs a destination");
  return render_export (c, job);
}
}
