/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "catalog/file_ops.h"
#include "catalog/catalog_schema/locations.h"
#include "catalog/catalog_schema/sql.h"
#include "core/work_queue.h"

#include <algorithm>
#include <cerrno>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

namespace dt
{
namespace fs = std::filesystem;

static constexpr const char *_fields
    = "id,source,kind,old_path,new_path,token,cleanup";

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

file_intent
plan_file_op (catalog_store &store, source_id source, file_operation operation,
              const fs::path &from, const fs::path &to)
{
  const bool erase = operation == file_operation::erase;
  if (erase != to.empty ())
    throw std::invalid_argument ("invalid file operation destination");
  const auto path = catalog_detail::location (from);
  const auto destination = erase ? fs::path{} : catalog_detail::location (to);
  if (!_matches (path, source))
    throw std::invalid_argument ("missing or replaced original");

  catalog_write tx (store);
  if (catalog_detail::reserved (tx, path)
      || !statement (tx,
                     "SELECT 1 FROM locations WHERE path=? AND source=? AND "
                     "offline=0",
                     path.native (), source.bytes)
              .step ())
    throw std::invalid_argument ("source location unavailable");
  if (!erase
      && (catalog_detail::reserved (tx, destination)
          || fs::exists (fs::symlink_status (destination))
          || statement (tx, "SELECT 1 FROM locations WHERE path=?",
                        destination.native ())
                 .step ()))
    throw std::invalid_argument ("destination already occupied");

  const char *kind = erase                               ? "delete"
                     : operation == file_operation::move ? "move"
                                                         : "copy";
  const auto sql
      = std::string ("INSERT INTO file_intents(source,kind,old_path,new_path)"
                     " VALUES(?,?,?,NULLIF(?,'')) RETURNING ")
        + _fields;
  file_intent item;
  {
    statement row (tx, sql.c_str (), source.bytes, kind, path.native (),
                   destination.native ());
    row.step ();
    item = _read (row);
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

void
copy_original (const fs::path &destination, const pinned_source &source,
               std::stop_token stop)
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
  if (linkat (output.fd, "", AT_FDCWD, destination.c_str (), AT_EMPTY_PATH))
    throw std::system_error (errno, std::generic_category ());
  _sync (directory);
}

void
apply_file_op (const file_intent &item, std::stop_token stop)
{
  check_canceled (stop);
  const auto bytes = fs::is_regular_file (fs::symlink_status (item.from))
                         ? pinned_source::read (item.from)
                         : std::nullopt;
  if (!bytes || bytes->id () != item.source)
    throw std::invalid_argument ("missing or replaced original");
  check_canceled (stop);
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
  if (_private (directory))
    {
      if (fs::exists (fs::symlink_status (item.staged)))
        {
          if (!_matches (item.staged, item.source)
              || (item.operation == file_operation::move
                  && !_matches (item.to, item.source)))
            return file_state::conflict;
          if (unlink (item.staged.c_str ()))
            throw std::system_error (errno, std::generic_category ());
          _sync (directory);
        }
      if (rmdir (directory.c_str ()))
        throw std::system_error (errno, std::generic_category ());
      _sync (item.from.parent_path ());
    }
  statement (tx, "DELETE FROM file_intents WHERE id=?", item.id).run ();
  tx.commit ();
  return file_state::complete;
}

file_state
reconcile_file_op (catalog_store &store, edit_events &events, std::int64_t id)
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
  const bool isolated
      = item.operation != file_operation::copy && _private (directory);
  const bool staged
      = isolated && fs::exists (fs::symlink_status (item.staged));
  if (staged && !_matches (item.staged, item.source))
    return file_state::conflict;
  const bool erase = item.operation == file_operation::erase;
  const bool published = erase ? staged : _matches (item.to, item.source);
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

  const bool kept = item.operation == file_operation::move && !staged
                    && _matches (item.from, item.source);
  if (!erase)
    {
      _sync (item.to.parent_path ());
      statement (tx, "INSERT INTO locations(path,source) VALUES(?,?)",
                 item.to.native (), item.source.bytes)
          .run ();
    }
  if (!kept && item.operation != file_operation::copy)
    {
      if (staged)
        _sync (directory);
      _sync (item.from.parent_path ());
      if (statement (tx, "DELETE FROM locations WHERE path=? AND source=?",
                     item.from.native (), item.source.bytes)
              .run ()
          != 1)
        return file_state::conflict;
    }

  // once the catalog retires the old location, recovery may touch only the
  // private name, including after a crash between unlink and intent removal
  if (isolated)
    statement (tx, "UPDATE file_intents SET cleanup=1 WHERE id=?", id).run ();
  else
    statement (tx, "DELETE FROM file_intents WHERE id=?", id).run ();
  auto change = catalog_detail::affected (tx, item.source);
  tx.commit ();
  events.publish (std::move (change));
  if (isolated)
    return _cleanup (store, item);
  return kept ? file_state::copied : file_state::complete;
}
}
