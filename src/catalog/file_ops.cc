/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "catalog/file_ops.h"
#include "catalog/catalog_schema/locations.h"
#include "catalog/catalog_schema/sql.h"
#include "catalog/retention.h"
#include "core/work_queue.h"

#include <algorithm>
#include <cerrno>
#include <fcntl.h>
#include <set>
#include <sys/stat.h>
#include <unistd.h>

namespace dt
{
namespace fs = std::filesystem;

static constexpr const char *_fields
    = "id,source,kind,old_path,new_path,token,cleanup,purpose,device,inode,"
      "keep_source";

static file_intent
_read (statement &row)
{
  file_intent item{};
  item.id = row.integer (0);
  std::ranges::copy (row.blob (1), item.source.bytes.begin ());
  const auto kind = row.text (2);
  item.operation = kind == "move"   ? file_operation::move
                   : kind == "copy" ? file_operation::copy
                                    : file_operation::erase;
  const auto purpose = row.text (7);
  item.purpose = purpose == "trash"   ? file_purpose::trash
                 : purpose == "local" ? file_purpose::local
                                      : file_purpose::file;
  if (item.operation != file_operation::copy && !row.is_null (9))
    item.identity.emplace (row.integer (8), row.integer (9));
  if (!row.is_null (10))
    item.keep_source = row.integer (10) != 0;
  item.from = row.text (3);
  item.to = row.text (4);
  item.staged
      = item.from.parent_path () / (".darktable-" + row.text (5)) / "original";
  return item;
}

std::vector<file_intent>
pending_file_ops (catalog_store &store)
{
  std::vector<file_intent> pending;
  const auto sql
      = std::string ("SELECT ") + _fields + " FROM file_intents ORDER BY id";
  statement rows (store, sql.c_str ());
  while (rows.step ())
    pending.push_back (_read (rows));
  return pending;
}

static bool
_matches (const fs::path &path, source_id source)
{
  if (!fs::is_regular_file (fs::symlink_status (path)))
    return false;
  const auto bytes = pinned_source::read (path);
  if (!bytes)
    throw std::runtime_error ("cannot verify file contents");
  return bytes->id () == source;
}

static bool
_same_file (const file_intent &item, const fs::path &path)
{
  struct stat info{};
  return !item.identity
         || (lstat (path.c_str (), &info) == 0
             && std::int64_t (info.st_dev) == item.identity->first
             && std::int64_t (info.st_ino) == item.identity->second);
}

static bool
_owned (catalog_write &tx, const fs::path &binding, const fs::path &file)
{
  struct stat info{};
  return lstat (file.c_str (), &info) == 0 && S_ISREG (info.st_mode)
         && statement (tx,
                       "SELECT 1 FROM managed_copies WHERE path=? AND "
                       "device=? AND inode=?",
                       binding.native (), std::int64_t (info.st_dev),
                       std::int64_t (info.st_ino))
                .step ();
}

static bool
_alternative (catalog_store &store, source_id source, const fs::path &except)
{
  for (const auto &[path, offline] : source_locations (store, source))
    if (!offline && path != except && catalog_detail::location (path) == path
        && _matches (path, source))
      return true;
  statement embedded (store,
                      "SELECT payload FROM embedded_originals JOIN assets ON "
                      "assets.id=source WHERE source=?",
                      source.bytes);
  return embedded.step () && pinned_source (embedded.blob (0)).id () == source;
}

// reverse the retention walk: only live roots that reach these bytes matter
static bool
_needed (catalog_store &store, source_id source, const fs::path &path,
         const retained_work *undo)
{
  statement siblings (
      store,
      "SELECT id,removed FROM versions WHERE source=? AND location IS NOT ?",
      source.bytes, path.native ());
  while (siblings.step ())
    if (!siblings.integer (1)
        || (undo
            && undo->versions.contains (version_id{ siblings.integer (0) })))
      return true;
  statement users (store, R"SQL(
WITH RECURSIVE dependent(id) AS (
  SELECT id FROM revisions WHERE source=?1
  UNION SELECT r.revision FROM revision_refs r JOIN dependent d ON d.id=r.target
)
SELECT d.id,r.source<>?1,v.id,v.removed,
       EXISTS(SELECT 1 FROM style_refs WHERE target=d.id) OR
       EXISTS(SELECT 1 FROM handoffs WHERE revision=d.id)
FROM dependent d JOIN revisions r ON r.id=d.id
LEFT JOIN versions v ON v.location IS NOT ?2 AND (v.head=d.id OR v.initial=d.id)
)SQL",
                   source.bytes, path.native ());
  while (users.step ())
    if (users.integer (4)
        || (!users.is_null (2)
            && (!users.integer (3)
                || (undo
                    && undo->versions.contains (
                        version_id{ users.integer (2) }))))
        || (undo && users.integer (1)
            && undo->revisions.contains (revision_id{ users.integer (0) })))
      return true;
  return false;
}

static bool
_can_retire (catalog_store &store, const file_intent &item)
{
  return !item.keep_source
         || (!*item.keep_source
             && !_needed (store, item.source, item.from, nullptr))
         || _alternative (store, item.source, item.from);
}

bool
last_location (catalog_store &store, source_id source, const fs::path &path,
               std::span<const version_id> targets, const retained_work *undo)
{
  const auto live = source_versions (store, source);
  return std::ranges::is_permutation (live, targets)
         && !_needed (store, source, path, undo) && _matches (path, source);
}

static void
_copy_versions (catalog_write &tx, catalog_change &change,
                const fs::path &destination,
                std::span<const version_id> targets)
{
  for (auto id : targets)
    {
      const auto copy = catalog_detail::duplicate (tx, id, true);
      // one unambiguous destination group takes new members. otherwise
      // ungrouped_version starts a new group
      statement (tx,
                 "UPDATE versions SET location=?1,position=NULL,"
                 "photo_group=(SELECT min(photo_group) FROM versions WHERE "
                 "location=?1 AND removed=0"
                 " HAVING count(DISTINCT photo_group)=1) WHERE id=?2",
                 destination.native (), copy.value)
          .run ();
      change.versions.push_back (copy);
    }
}

bool
copy_existing (catalog_store &store, edit_events &events, source_id source,
               const fs::path &from, const fs::path &to,
               std::span<const version_id> targets)
{
  const auto destination = catalog_detail::location (to);
  if (destination == from || !fs::exists (fs::symlink_status (destination)))
    return false;
  catalog_write tx (store);
  const auto present = [&] (const fs::path &file)
    {
      return !catalog_detail::reserved (tx, file)
             && statement (tx,
                           "SELECT 1 FROM locations WHERE path=? AND source=? "
                           "AND offline=0",
                           file.native (), source.bytes)
                    .step ()
             && _matches (file, source);
    };
  if (!present (destination) || !present (from))
    return false;
  const std::set<version_id> selected (targets.begin (), targets.end ());
  if (selected.size () != targets.size ()
      || !std::ranges::includes (location_versions (store, from), selected))
    throw std::invalid_argument ("the versions of this file changed");
  catalog_change change;
  _copy_versions (tx, change, destination, targets);
  tx.commit ();
  events.publish (std::move (change));
  return true;
}

file_intent
plan_file_op (catalog_store &store, source_id source, file_operation operation,
              const fs::path &from, const fs::path &to, file_purpose purpose,
              std::span<const version_id> targets, const retained_work *undo)
{
  const bool erase = operation == file_operation::erase;
  const bool local = purpose == file_purpose::local;
  if ((purpose == file_purpose::trash && (!erase || targets.empty ()))
      || (local && !targets.empty ())
      || (operation == file_operation::move && local))
    throw std::invalid_argument ("invalid file operation");
  if (erase != to.empty ())
    throw std::invalid_argument ("invalid file operation destination");
  const auto path = catalog_detail::location (from);
  const auto destination = erase ? fs::path{} : catalog_detail::location (to);
  struct stat info{};
  if (lstat (path.c_str (), &info) || !_matches (path, source))
    throw std::invalid_argument ("missing or replaced original");

  catalog_write tx (store);
  // a cache and its last primary must not both be retired concurrently
  if (statement (tx,
                 "SELECT 1 FROM file_intents WHERE source=? AND (? OR "
                 "purpose='local' OR kind='delete')",
                 source.bytes, int (local || erase))
          .step ()
      || (local && !erase
          && statement (tx,
                        "SELECT 1 FROM locations WHERE source=? AND offline=1",
                        source.bytes)
                 .step ())
      || catalog_detail::reserved (tx, path)
      || !statement (tx,
                     "SELECT 1 FROM locations WHERE path=? AND source=? AND "
                     "offline=?",
                     path.native (), source.bytes, int (local && erase))
              .step ())
    throw std::invalid_argument ("source location unavailable");
  if (!erase
      && (catalog_detail::reserved (tx, destination)
          || fs::exists (fs::symlink_status (destination))
          || statement (tx, "SELECT 1 FROM locations WHERE path=?",
                        destination.native ())
                 .step ()))
    throw std::invalid_argument ("destination already occupied");

  if (local && erase && !_owned (tx, path, path))
    throw std::invalid_argument ("local copy ownership cannot be verified");
  const bool retire = erase && !targets.empty ();
  const bool keep = retire && _needed (store, source, path, undo);
  if (keep && !_alternative (store, source, path))
    throw std::invalid_argument ("another edit depends on this original");
  const char *use = local                            ? "local"
                    : purpose == file_purpose::trash ? "trash"
                                                     : "file";
  const char *kind = erase                               ? "delete"
                     : operation == file_operation::move ? "move"
                                                         : "copy";
  const auto sql
      = std::string (
            "INSERT INTO "
            "file_intents(source,kind,old_path,new_path,purpose,device,inode,"
            "keep_source)"
            " VALUES(?,?,?,NULLIF(?,''),?,CASE WHEN ?2<>'copy' THEN ?6 END,"
            "CASE WHEN ?2<>'copy' THEN ?7 END, CASE WHEN ?8 THEN ?9 END) "
            "RETURNING ")
        + _fields;
  file_intent item;
  {
    statement row (tx, sql.c_str (), source.bytes, kind, path.native (),
                   destination.native (), use, std::int64_t (info.st_dev),
                   std::int64_t (info.st_ino), int (retire), int (keep));
    row.step ();
    item = _read (row);
  }
  if (!targets.empty ())
    {
      const auto members = location_versions (store, path);
      std::set<version_id> selected (targets.begin (), targets.end ());
      if (selected.size () != targets.size ()
          || !std::ranges::includes (members, selected)
          || (erase && members.size () != selected.size ()))
        throw std::invalid_argument ("the versions of this file changed");
      if (operation != file_operation::move)
        for (auto id : targets)
          statement (tx,
                     "INSERT INTO intent_versions(intent,version) VALUES(?,?)",
                     item.id, id.value)
              .run ();
    }
  tx.commit ();
  return item;
}

struct descriptor
{
  int fd;
  explicit descriptor (int fd) : fd (fd)
  {
    if (fd < 0)
      throw std::system_error (errno, std::generic_category ());
  }
  descriptor (const descriptor &) = delete;
  ~descriptor () { close (fd); }
  void
  sync () const
  {
    if (fsync (fd))
      throw std::system_error (errno, std::generic_category ());
  }
};

static void
_sync (const fs::path &directory)
{
  descriptor (open (directory.c_str (),
                    O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW))
      .sync ();
}

static void
_copy (const fs::path &destination, const pinned_source &source,
       std::stop_token stop, const std::function<void (int)> &claim)
{
  auto remaining = source.bytes ();
  // unnamed until published. interruption cannot leave a partial destination
  const auto directory = destination.parent_path ();
  descriptor output (
      open (directory.c_str (), O_TMPFILE | O_WRONLY | O_CLOEXEC, 0600));
  while (!remaining.empty ())
    {
      check_canceled (stop);
      const auto n
          = write (output.fd, remaining.data (),
                   std::min<std::size_t> (remaining.size (), 1024 * 1024));
      if (n < 0 && errno == EINTR)
        continue;
      if (n <= 0)
        throw std::system_error (n == 0 ? EIO : errno,
                                 std::generic_category ());
      remaining = remaining.subspan (n);
    }
  output.sync ();
  check_canceled (stop);
  if (claim)
    claim (output.fd);
  if (linkat (output.fd, "", AT_FDCWD, destination.c_str (), AT_EMPTY_PATH))
    throw std::system_error (errno, std::generic_category ());
  _sync (directory);
}

void
copy_original (const fs::path &destination, const pinned_source &source,
               std::stop_token stop)
{
  _copy (destination, source, stop, {});
}

static void
_apply (const file_intent &item, std::stop_token stop,
        const trash_handler &trash, catalog_store *store = nullptr)
{
  check_canceled (stop);
  const auto bytes = fs::is_regular_file (fs::symlink_status (item.from))
                         ? pinned_source::read (item.from)
                         : std::nullopt;
  if (!bytes || bytes->id () != item.source || !_same_file (item, item.from))
    throw std::invalid_argument ("missing or replaced original");
  check_canceled (stop);
  if (item.purpose == file_purpose::trash)
    {
      if (!trash)
        throw std::invalid_argument ("trash unavailable");
      trash (item.from);
      return;
    }
  if (item.operation == file_operation::move)
    {
      if (!renameat2 (AT_FDCWD, item.from.c_str (), AT_FDCWD, item.to.c_str (),
                      RENAME_NOREPLACE))
        {
          _sync (item.to.parent_path ());
          _sync (item.from.parent_path ());
          return;
        }
      if (errno != EXDEV)
        throw std::system_error (errno, std::generic_category ());
    }
  if (item.operation != file_operation::erase)
    {
      if (item.purpose == file_purpose::local)
        {
          if (!store)
            throw std::invalid_argument (
                "publish a local copy with execute_file_op");
          _copy (
              item.to, *bytes, stop,
              [&] (int fd)
                {
                  struct stat info{};
                  if (fstat (fd, &info))
                    throw std::system_error (errno, std::generic_category ());
                  catalog_write tx (*store);
                  if (!statement (tx,
                                  "UPDATE file_intents SET device=?,inode=? "
                                  "WHERE id=?",
                                  std::int64_t (info.st_dev),
                                  std::int64_t (info.st_ino), item.id)
                           .run ())
                    throw std::invalid_argument ("missing local copy intent");
                  tx.commit ();
                });
        }
      else
        copy_original (item.to, *bytes, stop);
      if (item.operation == file_operation::copy)
        return;
      if (!_matches (item.to, item.source))
        throw std::runtime_error ("copy verification failed");
    }

  // isolate the old entry before any unlink. even a name replaced during the
  // rename has to pass content verification in its private directory.
  const auto directory = item.staged.parent_path ();
  if (mkdir (directory.c_str (), 0700))
    throw std::system_error (errno, std::generic_category ());
  if (!renameat2 (AT_FDCWD, item.from.c_str (), AT_FDCWD, item.staged.c_str (),
                  RENAME_NOREPLACE))
    {
      _sync (directory);
      _sync (item.from.parent_path ());
      return;
    }
  throw std::system_error (errno, std::generic_category ());
}

void
apply_file_op (const file_intent &item, std::stop_token stop)
{
  _apply (item, stop, {});
}

static bool
_private (const fs::path &directory)
{
  struct stat info{};
  if (lstat (directory.c_str (), &info))
    {
      if (errno == ENOENT)
        return false;
      throw std::system_error (errno, std::generic_category ());
    }
  if (!S_ISDIR (info.st_mode) || info.st_uid != geteuid ()
      || (info.st_mode & 077))
    throw std::invalid_argument ("invalid staging directory");
  return true;
}

static file_state
_cleanup (catalog_store &store, const file_intent &item)
{
  catalog_write tx (store);
  if (!statement (tx, "SELECT 1 FROM file_intents WHERE id=? AND cleanup=1",
                  item.id)
           .step ())
    return file_state::absent;
  const auto directory = item.staged.parent_path ();
  const bool local = item.purpose == file_purpose::local;
  // the token also identifies the recovery name after a second interruption
  const fs::path spare = directory.string () + "-local";
  if (_private (directory))
    {
      if (fs::exists (fs::symlink_status (item.staged)))
        {
          if (!_same_file (item, item.staged)
              || !_matches (item.staged, item.source)
              || !_can_retire (store, item)
              || (item.operation == file_operation::move
                  && !_matches (item.to, item.source)))
            return file_state::conflict;
          if (local && !_owned (tx, item.from, item.staged))
            return file_state::conflict;
          if (local && !_alternative (store, item.source, {}))
            {
              // never overwrite an unrelated file at the former cache name
              if (renameat2 (AT_FDCWD, item.staged.c_str (), AT_FDCWD,
                             item.from.c_str (), RENAME_NOREPLACE))
                {
                  if (errno != EEXIST || catalog_detail::reserved (tx, spare)
                      || statement (tx, "SELECT 1 FROM locations WHERE path=?",
                                    spare.native ())
                             .step ()
                      || renameat2 (AT_FDCWD, item.staged.c_str (), AT_FDCWD,
                                    spare.c_str (), RENAME_NOREPLACE))
                    return file_state::conflict;
                }
            }
          else if (unlink (item.staged.c_str ()))
            throw std::system_error (errno, std::generic_category ());
          _sync (directory);
        }
      if (rmdir (directory.c_str ()))
        throw std::system_error (errno, std::generic_category ());
      _sync (item.from.parent_path ());
    }
  const bool recovered = local && _owned (tx, item.from, spare);
  const bool restored
      = recovered || (local && _owned (tx, item.from, item.from));
  if (recovered)
    statement (tx, "UPDATE locations SET path=? WHERE path=? AND offline=1",
               spare.native (), item.from.native ())
        .run ();
  if (local && !restored)
    statement (tx, "DELETE FROM locations WHERE path=? AND offline=1",
               item.from.native ())
        .run ();
  statement (tx, "DELETE FROM file_intents WHERE id=?", item.id).run ();
  tx.commit ();
  return restored ? file_state::unchanged : file_state::complete;
}

static file_state
_reconcile (catalog_store &store, edit_events &events, std::int64_t id,
            bool acknowledged)
{
  catalog_write tx (store);
  file_intent item;
  bool cleanup;
  {
    const auto sql
        = std::string ("SELECT ") + _fields + " FROM file_intents WHERE id=?";
    statement row (tx, sql.c_str (), id);
    if (!row.step ())
      return file_state::absent;
    item = _read (row);
    cleanup = row.integer (6);
  }
  if (cleanup)
    {
      tx.commit ();
      return _cleanup (store, item);
    }
  const auto directory = item.staged.parent_path ();
  const bool isolated = item.operation != file_operation::copy
                        && item.purpose != file_purpose::trash
                        && _private (directory);
  const bool staged
      = isolated && fs::exists (fs::symlink_status (item.staged));
  if (staged
      && (!_same_file (item, item.staged)
          || !_matches (item.staged, item.source)))
    return file_state::conflict;
  const bool erase = item.operation == file_operation::erase;
  const bool published = item.purpose == file_purpose::trash ? acknowledged
                         : erase ? staged
                                 : _matches (item.to, item.source);
  if (!published)
    {
      if (staged || !_matches (item.from, item.source))
        return file_state::conflict;
      if (isolated && rmdir (directory.c_str ()))
        throw std::system_error (errno, std::generic_category ());
      statement (tx, "DELETE FROM file_intents WHERE id=?", id).run ();
      tx.commit ();
      return file_state::unchanged;
    }

  if (!_can_retire (store, item))
    return file_state::conflict;
  const bool kept = item.operation == file_operation::move && !staged
                    && _same_file (item, item.from)
                    && _matches (item.from, item.source);
  if (!erase)
    _sync (item.to.parent_path ());
  if (!kept && item.operation != file_operation::copy)
    {
      if (staged)
        _sync (directory);
      _sync (item.from.parent_path ());
    }

  auto change = catalog_detail::affected (tx, item.source);
  std::vector<version_id> targets;
  statement selection (
      tx,
      "SELECT version FROM intent_versions WHERE intent=? ORDER BY version",
      id);
  while (selection.step ())
    targets.push_back ({ selection.integer (0) });
  statement (tx, "DELETE FROM intent_versions WHERE intent=?", id).run ();

  if (erase && item.purpose == file_purpose::local)
    {
      // keep the binding and ownership until cleanup can verify the primary
      if (!_owned (tx, item.from, item.staged))
        return file_state::conflict;
    }
  else if (erase)
    {
      for (auto version : targets)
        if (!catalog_detail::remove (tx, version))
          return file_state::conflict;
      if (!targets.empty ())
        statement (tx, "DELETE FROM versions WHERE location=? AND removed=1",
                   item.from.native ())
            .run ();
      if (statement (tx, "DELETE FROM locations WHERE path=? AND source=?",
                     item.from.native (), item.source.bytes)
              .run ()
          != 1)
        return file_state::conflict;
      statement (tx,
                 "UPDATE versions SET location=(SELECT min(path) FROM "
                 "locations WHERE source=?1 AND offline=0)"
                 " WHERE source=?1 AND location IS NULL AND removed=0",
                 item.source.bytes)
          .run ();
    }
  else if (item.operation == file_operation::move && !kept)
    {
      if (statement (tx,
                     "UPDATE locations SET path=? WHERE path=? AND source=?",
                     item.to.native (), item.from.native (), item.source.bytes)
              .run ()
          != 1)
        return file_state::conflict;
    }
  else
    {
      statement (tx,
                 "INSERT INTO locations(path,source,offline) VALUES(?,?,?)",
                 item.to.native (), item.source.bytes,
                 int (item.purpose == file_purpose::local))
          .run ();
      if (item.purpose == file_purpose::local)
        {
          statement (tx,
                     "INSERT INTO managed_copies(path,device,inode) SELECT "
                     "new_path,device,inode FROM file_intents"
                     " WHERE id=? AND inode IS NOT NULL",
                     item.id)
              .run ();
          if (!_owned (tx, item.to, item.to))
            return file_state::conflict;
        }
      _copy_versions (tx, change, item.to, targets);
    }

  // once the catalog retires the old location, recovery may touch only the
  // private name, including after a crash between unlink and intent removal
  if (isolated)
    statement (tx, "UPDATE file_intents SET cleanup=1 WHERE id=?", id).run ();
  else
    statement (tx, "DELETE FROM file_intents WHERE id=?", id).run ();
  tx.commit ();
  events.publish (std::move (change));
  if (isolated)
    return _cleanup (store, item);
  return kept ? file_state::copied : file_state::complete;
}

file_state
reconcile_file_op (catalog_store &store, edit_events &events, std::int64_t id)
{
  return _reconcile (store, events, id, false);
}

file_state
execute_file_op (catalog_store &store, edit_events &events,
                 const file_intent &item, std::stop_token stop,
                 const trash_handler &trash)
{
  try
    {
      if (item.purpose == file_purpose::local
          && item.operation == file_operation::erase
          && !_alternative (store, item.source, {}))
        return reconcile_file_op (store, events, item.id);
      if (!_can_retire (store, item))
        throw std::invalid_argument ("another edit depends on this original");
      _apply (item, stop, trash, &store);
    }
  catch (...)
    {
      reconcile_file_op (store, events, item.id);
      throw;
    }
  return _reconcile (store, events, item.id, true);
}
}
