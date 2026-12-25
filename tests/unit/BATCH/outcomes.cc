/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "catalog/catalog_schema/sql.h"
#include "ops/exposure/settings.h"
#include "session/jobs/export_batch.h"
#include "tests/unit/INPUT/fixtures.h"
#include "tests/unit/support/edits.h"
#include "tests/unit/support/profile.h"

#include <fstream>
#include <sys/wait.h>
#include <unistd.h>

using namespace dt;
namespace fs = std::filesystem;
using enum handoff_status;

static bool
_interrupted (const cases::profile &paths, const handoff_request &request,
              bool deduplicate)
{
  const auto effect = paths.output / request.key;
  const auto child = fork ();
  if (child == 0)
    {
      catalog_store store (paths.database);
      const handoff_destination receiver{
        request.destination, deduplicate,
        [&] (const handoff_request &sent, std::stop_token) -> handoff_status
          {
            // the intent must already be durable, and the caller's writer slot
            // released
            catalog_store observer (paths.database);
            catalog_write tx (observer);
            const auto seen = find_handoff (observer, sent.key);
            if (!seen || seen->request != request || seen->status != unknown)
              _exit (1);
            tx.commit ();
            std::ofstream (effect) << "accepted";
            _exit (73);
          }
      };
      deliver_handoff (store, request, receiver);
      _exit (2);
    }
  int status;
  return child > 0 && waitpid (child, &status, 0) == child
         && WIFEXITED (status) && WEXITSTATUS (status) == 73
         && fs::file_size (effect) == 8;
}

static int
_handoffs (const cases::profile &paths)
{
  const handoff_request printer{ "print-1", "printer", { 0, 1, 2 } };
  const handoff_request upload{ "upload-1", "gallery", { 7, 0, 3 } };
  if (!_interrupted (paths, printer, false)
      || !_interrupted (paths, upload, true))
    return 1;

  catalog_store store (paths.database);
  const auto remaining = unresolved_handoffs (store);
  if (remaining.size () != 2 || remaining[0].status != unknown
      || remaining[1].status != unknown)
    return 2;

  int calls = 0;
  const auto submit = [&] (const handoff_request &sent, std::stop_token)
    {
      ++calls;
      if (sent != upload)
        return undelivered;
      // receiver deduplicates by the original key. a changed key has another
      // effect.
      if (!fs::exists (paths.output / sent.key))
        std::ofstream (paths.output / sent.key) << "accepted";
      return delivered;
    };
  handoff_destination local{ printer.destination, false, submit };
  if (retry_handoff (store, printer.key, local) != unknown || calls)
    return 3;
  local.deduplicates = true;
  if (retry_handoff (store, printer.key, local) != unknown || calls)
    return 4;
  if (deliver_handoff (store, printer, local) != unknown || calls)
    return 5;
  auto mismatch = printer;
  mismatch.item.back () = 9;
  try
    {
      deliver_handoff (store, mismatch, local);
      return 6;
    }
  catch (const std::invalid_argument &)
    {
    }

  handoff_destination dedup{ upload.destination, true, submit };
  auto original = find_handoff (store, upload.key).value ();
  if (retry_handoff (store, upload.key, dedup) != delivered || calls != 1
      || fs::file_size (paths.output / upload.key) != 8)
    return 7;
  if (confirm_handoff (store, original, undelivered) != delivered
      || retry_handoff (store, upload.key, dedup) != delivered || calls != 1)
    return 8;
  if (confirm_handoff (store, remaining[0], delivered) != delivered
      || !unresolved_handoffs (store).empty ())
    return 9;

  handoff_request send{ "send", "mail", { 3, 2, 1 } };
  int attempts = 0;
  const handoff_destination receiver{
    "mail", false,
    [&] (const handoff_request &, std::stop_token) -> handoff_status
      {
        if (++attempts == 1)
          return undelivered;
        throw std::runtime_error ("lost receipt");
      }
  };
  if (deliver_handoff (store, send, receiver) != undelivered || attempts != 1)
    return 10;
  const auto refused = find_handoff (store, send.key).value ();
  if (retry_handoff (store, send.key, receiver) != unknown || attempts != 2)
    return 11;
  if (confirm_handoff (store, refused, undelivered) != unknown
      || retry_handoff (store, send.key, receiver) != unknown || attempts != 2)
    return 12;

  // a second writer cannot race an ordinary destination's pending submission
  catalog_store observer (paths.database);
  int nested = 0;
  const handoff_request direct{ "print-2", "printer", { 1, 5 } };
  const handoff_destination other{
    "printer", false,
    [&] (const handoff_request &r, std::stop_token)
      {
        ++nested;
        if (retry_handoff (observer, r.key, local) != unknown)
          return unknown;
        return delivered;
      }
  };
  if (deliver_handoff (store, direct, other) != delivered || nested != 1
      || calls != 1)
    return 13;

  const handoff_request invalid{
    "invalid", "printer", { 3 }, revision_id{ 123 }
  };
  try
    {
      deliver_handoff (store, invalid, other);
      return 14;
    }
  catch (const catalog_error &)
    {
    }
  if (nested != 1 || find_handoff (observer, invalid.key))
    return 15;

  // a receipt write can fail after the receiver has already accepted the item
  {
    catalog_write tx (store);
    statement (tx, "CREATE TEMP TRIGGER failed_receipt BEFORE UPDATE OF "
                   "status ON handoffs"
                   " BEGIN SELECT RAISE(ABORT,'receipt unavailable'); END")
        .run ();
    tx.commit ();
  }
  const handoff_request accepted{ "print-3", "printer", { 7 } };
  if (deliver_handoff (store, accepted, other) != unknown || nested != 2
      || find_handoff (observer, accepted.key)->status != unknown
      || retry_handoff (observer, accepted.key, other) != unknown
      || nested != 2)
    return 16;
  std::stop_source canceled;
  canceled.request_stop ();
  try
    {
      deliver_handoff (store, { "print-4", "printer", { 8 } }, other,
                       canceled.get_token ());
      return 17;
    }
  catch (const job_canceled &)
    {
    }
  if (nested != 2 || find_handoff (observer, "print-4"))
    return 18;
  return 0;
}

static int
_batch (const cases::profile &paths)
{
  const auto photo = paths.home / "source.tif";
  cases::write_chart (photo);
  catalog_store store (paths.database);
  edit_events events;
  const auto a = import_source (store, events, photo);
  const auto b = duplicate_version (store, events, a);
  const auto c = duplicate_version (store, events, a);
  browse_session browse;
  browse.refresh (store);
  const auto page = browse.page (0, 3);
  browse.select (page.cell (0));
  browse.select (page.cell (2), selection_mode::extend);
  const auto targets = browse.freeze ();
  auto original = pinned_source::read (photo).value ();
  revision_resources resources;
  resources.originals.emplace (original.id (), original);
  auto capture = [&] (version_id id, const fs::path &path)
    {
      edit root{};
      root.source = original.id ();
      root.output.type = DT_COLORSPACE_LIN_REC709;
      root.stack
          = { { instance_id{ 1 }, exposure_settings{ float (id.value) } } };
      return pin_export (cases::valid (std::move (root)), resources,
                         { { 0, 0, 5, 3 } }, { path });
    };

  const auto first = paths.output / "first.tif";
  const auto second = paths.output / "missing" / "second.tif";
  const auto third = paths.output / "third.tif";
  const auto batch = capture_batch (
      targets, [&] (version_id id)
        { return capture (id, id == a   ? first
                              : id == b ? second
                                        : third); });
  try
    {
      capture_batch (targets,
                     [&] (version_id id) { return capture (id, first); });
      return 20;
    }
  catch (const std::invalid_argument &)
    {
    }
  browse.select (page.cell (2));
  fs::remove (photo);
  if (batch.generation != targets.generation || batch.items.size () != 3
      || browse.freeze ().versions.size () != 1)
    return 21;

  std::promise<void> sent, release;
  work_queue queue;
  auto task = queue.submit (
      [&, batch] (std::stop_token stop)
        {
          catalog_store worker (paths.database);
          return run_batch (
              batch, stop,
              [&] (const batch_item &item, const file_result &file,
                   std::stop_token token)
                {
                  const auto &bytes = file.content.value ().bytes;
                  const handoff_request request{
                    "batch-1", "printer", { bytes.begin (), bytes.end () }
                  };
                  if (item.version != a)
                    return undelivered;
                  return deliver_handoff (
                      worker, request,
                      { "printer", false,
                        [&] (const handoff_request &, std::stop_token)
                          {
                            sent.set_value ();
                            release.get_future ().wait ();
                            return delivered;
                          } },
                      token);
                });
        });
  if (sent.get_future ().wait_for (std::chrono::seconds (5))
      != std::future_status::ready)
    {
      release.set_value ();
      return 22;
    }
  task->cancel ();
  release.set_value ();
  const auto partial = task->get ();
  if (partial.size () != 3 || partial[0].version != a
      || partial[0].file->status != file_status::delivered
      || partial[0].handoff != delivered || partial[1].file || partial[2].file
      || fs::exists (second) || task->status () != job_status::completed
      || find_handoff (store, "batch-1")->status != delivered)
    return 23;

  int forwarded = 0;
  const auto final = run_batch (
      batch, {},
      [&] (const batch_item &item, const file_result &, std::stop_token)
        {
          ++forwarded;
          if (item.version != c)
            return undelivered;
          throw job_canceled{};
        });
  if (final[0].file->status != file_status::skipped || final[0].handoff
      || final[1].file->status != file_status::failed || final[1].handoff
      || final[2].file->status != file_status::delivered
      || final[2].handoff != unknown || forwarded != 1)
    return 24;
  return 0;
}

int
main ()
{
  cases::profile paths;
  if (const int result = _handoffs (paths))
    return result;
  return _batch (paths);
}
