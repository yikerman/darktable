/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "catalog/file_ops.h"
#include "catalog/revision.h"
#include "core/work_queue.h"
#include "tests/unit/support/edits.h"
#include "tests/unit/support/profile.h"

#include <csignal>
#include <fstream>
#include <sys/wait.h>
#include <unistd.h>

using namespace dt;
namespace fs = std::filesystem;

static bool
_interrupt (auto action)
{
  const auto child = fork ();
  if (child < 0)
    return false;
  if (!child)
    {
      action ();
      raise (SIGKILL);
      _exit (1);
    }
  int status;
  return waitpid (child, &status, 0) == child && WIFSIGNALED (status)
         && WTERMSIG (status) == SIGKILL;
}

static bool
_rejects (auto fn)
{
  try
    {
      fn ();
    }
  catch (const std::invalid_argument &)
    {
      return true;
    }
  return false;
}

int
main ()
{
  const cases::profile paths;
  const auto original = paths.home / "old";
  const auto target = paths.output / "moved";
  const auto copy = paths.output / "copy";
  const auto snapshot = paths.output / "backup";
  const auto restored = paths.output / "restored";
  std::ofstream (original) << "photograph";
  const auto photo = pinned_source::read (original).value ();
  const auto source = photo.id ();
  edit_events events;
  version_id a, b;
  revision_id head;
  file_intent moving;
  {
    catalog_store store (paths.database);
    a = import_source (store, events, original);
    edit image{};
    image.source = source;
    revision_resources resources;
    resources.originals.emplace (source, photo);
    head = save_revision (store, events, *find_version (store, a),
                          cases::valid (image), resources)
               .value ();
    b = duplicate_version (store, events, a);
    moving
        = plan_file_op (store, source, file_operation::move, original, target);
    if (!_rejects (
            [&]
              {
                plan_file_op (store, source, file_operation::erase, original);
              })
        || !_rejects ([&] { import_source (store, events, original); })
        || !fs::exists (original) || fs::exists (target))
      return 1;
    store.backup (snapshot);
  }

  if (!_interrupt ([&] { apply_file_op (moving); }))
    return 2;
  std::ofstream (original) << "replacement";
  const auto replacement = pinned_source::read (original)->id ();
  std::vector<catalog_change> changes;
  auto watch = events.subscribe (
      [&] (const edit_event &event)
        {
          if (const auto *change = std::get_if<catalog_change> (&event))
            changes.push_back (*change);
        });
  catalog_store::restore (snapshot, restored);
  for (const auto &db : { paths.database, restored })
    {
      catalog_store store (db);
      const auto pending = pending_file_ops (store);
      if (pending.size () != 1 || pending.front ().id != moving.id
          || reconcile_file_op (store, events, moving.id)
                 != file_state::complete
          || reconcile_file_op (store, events, moving.id)
                 != file_state::absent)
        return 3;
      if (pinned_source::read (original)->id () != replacement
          || std::get<resolved_source> (resolve_source (store, source))
                     .source.id ()
                 != source
          || find_version (store, a)->head != head
          || find_version (store, b)->head != head
          || changes.back ().versions != std::vector{ a, b })
        return 4;
    }
  if (changes.size () != 2)
    return 5;

  file_intent erasing;
  {
    catalog_store store (paths.database);
    auto canceled
        = plan_file_op (store, source, file_operation::copy, target, copy);
    std::stop_source stop;
    stop.request_stop ();
    try
      {
        apply_file_op (canceled, stop.get_token ());
        return 6;
      }
    catch (const job_canceled &)
      {
      }
    if (reconcile_file_op (store, events, canceled.id) != file_state::unchanged
        || fs::exists (copy))
      return 7;

    auto collision
        = plan_file_op (store, source, file_operation::move, target, copy);
    std::ofstream (copy) << "occupied";
    const auto occupied = pinned_source::read (copy)->id ();
    try
      {
        apply_file_op (collision);
        return 8;
      }
    catch (const std::system_error &e)
      {
        if (e.code () != std::errc::file_exists)
          throw;
      }
    if (reconcile_file_op (store, events, collision.id)
            != file_state::unchanged
        || pinned_source::read (copy)->id () != occupied
        || pinned_source::read (target)->id () != source
        || changes.size () != 2)
      return 9;
    fs::remove (copy);

    work_queue queue;
    auto copying
        = plan_file_op (store, source, file_operation::copy, target, copy);
    auto job = queue.submit ([copying] (std::stop_token stop)
                               { apply_file_op (copying, stop); });
    job->get ();
    if (reconcile_file_op (store, events, copying.id) != file_state::complete
        || pinned_source::read (copy)->id () != source || changes.size () != 3)
      return 10;
    if (!remove_version (store, events, b) || !fs::exists (target)
        || !fs::exists (copy))
      return 11;
    erasing = plan_file_op (store, source, file_operation::erase, target);
  }

  if (!_interrupt ([&] { apply_file_op (erasing); }))
    return 12;
  std::ofstream (target) << "another";
  const auto reused = pinned_source::read (target)->id ();
  {
    catalog_store store (paths.database);
    if (reconcile_file_op (store, events, erasing.id) != file_state::complete
        || fs::exists (erasing.staged.parent_path ())
        || pinned_source::read (target)->id () != reused
        || changes.back ().versions != std::vector{ a }
        || find_version (store, b) || find_version (store, a)->head != head
        || !load_revision (store, head).resources.originals.at (source))
      return 13;

    // replacement before a requested delete is never moved or adopted
    auto stale = plan_file_op (store, source, file_operation::erase, copy);
    std::ofstream (copy) << "still here";
    const auto other = pinned_source::read (copy)->id ();
    if (!_rejects ([&] { apply_file_op (stale); })
        || reconcile_file_op (store, events, stale.id) != file_state::conflict
        || pending_file_ops (store).size () != 1
        || pinned_source::read (copy)->id () != other)
      return 14;
    std::ofstream (copy) << "photograph";
    if (reconcile_file_op (store, events, stale.id) != file_state::unchanged
        || !fs::exists (copy))
      return 15;

    auto last = plan_file_op (store, source, file_operation::erase, copy);
    apply_file_op (last);
    std::ofstream (last.staged) << "replaced staging";
    const auto interloper = pinned_source::read (last.staged)->id ();
    if (reconcile_file_op (store, events, last.id) != file_state::conflict
        || pinned_source::read (last.staged)->id () != interloper)
      return 16;
    std::ofstream (last.staged) << "photograph";
    if (reconcile_file_op (store, events, last.id) != file_state::complete
        || load_revision (store, head).resources.originals.at (source)
        || !pending_file_ops (store).empty ())
      return 17;
  }
  if (pinned_source::read (original)->id () != replacement
      || pinned_source::read (target)->id () != reused)
    return 18;

  // the build and temporary directories can be on different filesystems
  char name[] = "move-volume-XXXXXX";
  if (!mkdtemp (name))
    return 19;
  struct temporary
  {
    fs::path directory;
    ~temporary () { fs::remove_all (directory); }
  } volume{ fs::absolute (name) };
  const auto other_volume = volume.directory / "new";
  file_intent last;
  {
    catalog_store store (paths.database);
    std::ofstream (copy) << "photograph";
    if (import_source (store, events, copy) != a)
      return 20;
    auto transfer = plan_file_op (store, source, file_operation::move, copy,
                                  other_volume);
    apply_file_op (transfer);
    if (reconcile_file_op (store, events, transfer.id) != file_state::complete
        || fs::exists (copy) || fs::exists (transfer.staged.parent_path ())
        || pinned_source::read (other_volume)->id () != source)
      return 21;
    last = plan_file_op (store, source, file_operation::erase, other_volume);
    apply_file_op (last);
    if (!_rejects ([&] { import_source (store, events, last.staged); }))
      return 22;
  }

  // kill after the catalog commit but before the private file is unlinked
  if (!_interrupt (
          [&]
            {
              catalog_store store (paths.database);
              edit_events callbacks;
              auto crash = callbacks.subscribe ([] (const edit_event &)
                                                  { raise (SIGKILL); });
              reconcile_file_op (store, callbacks, last.id);
              _exit (1);
            }))
    return 23;
  if (!fs::exists (last.staged))
    return 24;
  std::ofstream (other_volume) << "photograph";
  catalog_store store (paths.database);
  const auto count = changes.size ();
  if (reconcile_file_op (store, events, last.id) != file_state::complete
      || count != changes.size () || fs::exists (last.staged.parent_path ())
      || pinned_source::read (other_volume)->id () != source
      || load_revision (store, head).resources.originals.at (source))
    return 25;
}
