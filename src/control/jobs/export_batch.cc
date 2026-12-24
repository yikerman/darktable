/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "control/jobs/export_batch.h"

#include <set>

namespace dt
{
static handoff_status _handoff(catalog_store &store, const handoff_request &request,
                               const handoff_destination &destination, bool retry, std::stop_token stop)
{
  if(destination.id != request.destination || !destination.submit)
    throw std::invalid_argument("wrong handoff destination");
  check_canceled(stop);
  const auto claim = catalog_detail::claim_handoff(store, request, destination.deduplicates, retry);
  if(!claim.submit) return claim.record.status;

  handoff_status status;
  try
  {
    check_canceled(stop);
    status = destination.submit(claim.record.request, stop);
  }
  catch(...)
  {
    // cancellation can race acceptance. only the receiver can certify non-delivery.
    status = handoff_status::unknown;
  }
  try
  {
    return confirm_handoff(store, claim.record, status);
  }
  catch(const catalog_error &)
  {
    // the submission may have succeeded. the durable pending row blocks blind retry.
    return handoff_status::unknown;
  }
}

handoff_status deliver_handoff(catalog_store &store, const handoff_request &request,
                               const handoff_destination &destination, std::stop_token stop)
{
  return _handoff(store, request, destination, false, stop);
}

handoff_status retry_handoff(catalog_store &store, std::string_view key,
                             const handoff_destination &destination, std::stop_token stop)
{
  const auto prior = find_handoff(store, key);
  if(!prior) throw std::invalid_argument("no such handoff");
  return _handoff(store, prior->request, destination, true, stop);
}

export_batch capture_batch(const browse_targets &targets,
                           const std::function<pinned_export(version_id)> &pin)
{
  export_batch batch{targets.generation, {}};
  std::set<std::filesystem::path> paths;
  for(const auto version : targets.versions)
  {
    auto item = pin(version);
    validate_export(item);
    if(!paths.insert(item.output.path.lexically_normal()).second)
      throw std::invalid_argument("duplicate batch output path");
    batch.items.push_back({version, std::move(item)});
  }
  return batch;
}

std::vector<batch_outcome> run_batch(const export_batch &batch, std::stop_token stop,
                                    const file_handoff &after_file)
{
  std::vector<batch_outcome> results;
  results.reserve(batch.items.size());
  for(const auto &item : batch.items)
    results.push_back({item.version, item.submission.output.path});

  for(std::size_t i = 0; i < batch.items.size() && !stop.stop_requested(); ++i)
  {
    auto &out = results[i];
    const auto &item = batch.items[i];
    try
    {
      out.file = reconcile_file(out.path, deliver_file(item.submission, stop));
    }
    catch(const job_canceled &) { break; }

    if(!after_file || out.file->status != file_status::delivered || stop.stop_requested()) continue;
    try
    {
      out.handoff = after_file(item, *out.file, stop);
    }
    catch(...)
    {
      out.handoff = handoff_status::unknown;
    }
  }
  return results;
}
}
