/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "catalog/catalog_store.h"
#include "catalog/catalog_schema/schema.h"
#include "catalog/catalog_schema/sql.h"

#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <dirent.h>
#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <system_error>
#include <type_traits>
#include <unistd.h>

namespace dt
{
bool
catalog_error::busy () const
{
  return code == SQLITE_BUSY;
}

static void
_check (sqlite3 *db, int code)
{
  if (code != SQLITE_OK)
    throw catalog_error (code,
                         db ? sqlite3_errmsg (db) : sqlite3_errstr (code));
}

static void
_exec (sqlite3 *db, const char *sql)
{
  _check (db, sqlite3_exec (db, sql, nullptr, nullptr, nullptr));
}

void
catalog_store::closer::operator() (sqlite3 *db) const
{
  sqlite3_close_v2 (db);
}

static void
_require_catalog (catalog_store &store)
{
  if (statement (store, "SELECT 1 FROM sqlite_schema WHERE name IN "
                        "('portable_document','portable_recipe')")
          .step ())
    throw catalog_error (SQLITE_READONLY,
                         "import a portable document into a catalog");
}

static int
_current_version ()
{
  return first_catalog + int (catalog_steps ().size ());
}

// 0 is an empty database, which becomes a catalog on the first write
static int
_version (auto &source)
{
  statement row (source,
                 "SELECT application_id, user_version, EXISTS(SELECT 1 FROM "
                 "sqlite_schema)"
                 " FROM pragma_application_id(), pragma_user_version()");
  row.step ();
  const auto application = row.integer (0), version = row.integer (1);
  if (!application && !version && !row.integer (2))
    return 0;
  if (application != 0x4454464B || version < first_catalog)
    throw catalog_error (SQLITE_NOTADB, "unrecognized catalog");
  if (version > _current_version ())
    throw catalog_error (SQLITE_NOTADB,
                         "catalog was saved by a newer version of darktable");
  return int (version);
}

static void
_copy (sqlite3 *from, sqlite3 *to)
{
  auto *backup = sqlite3_backup_init (to, "main", from, "main");
  if (!backup)
    throw catalog_error (sqlite3_errcode (to), sqlite3_errmsg (to));
  const int result = sqlite3_backup_step (backup, -1);
  _check (to, sqlite3_backup_finish (backup));
  if (result != SQLITE_DONE)
    throw catalog_error (result, sqlite3_errstr (result));
}

catalog_store::catalog_store (const std::filesystem::path &file)
    : catalog_store (file, access::create)
{
}

// an idle editor retains undo roots between transactions. the lock and
// SQLite's rollback journal both need a single stable name for the catalog
struct catalog_store::workspace_lock
{
  const std::filesystem::path path;
  int fd;
  workspace_lock (const std::filesystem::path &file, access mode)
      : path (_resolved (file))
  {
    require_single_name (mode == access::create);
    const auto name = path.string () + "-lock";
    constexpr int flags = O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK;
    fd = open (name.c_str (), flags | O_CREAT | O_EXCL, 0666);
    if (fd < 0)
      {
        // check before opening. even closing a second descriptor for a
        // database would release this process's SQLite record locks
        struct stat info{};
        if (lstat (name.c_str (), &info) || !S_ISREG (info.st_mode)
            || info.st_nlink != 1 || info.st_size != 0
            || (fd = open (name.c_str (), flags)) < 0)
          throw catalog_error (SQLITE_CANTOPEN, "cannot open catalog lock");
      }
    try
      {
        hold (mode == access::exclusive);
      }
    catch (...)
      {
        close (fd);
        throw;
      }
  }
  ~workspace_lock () { close (fd); }

  void
  require_single_name (bool creating) const
  {
    struct stat info{};
    if (lstat (path.c_str (), &info))
      {
        if (creating && errno == ENOENT)
          return;
        throw catalog_error (SQLITE_CANTOPEN,
                             "there is no catalog with this name");
      }
    if (!S_ISREG (info.st_mode) || info.st_nlink != 1)
      throw catalog_error (
          SQLITE_CANTOPEN,
          "catalog must be a regular file without hard links");
  }

  // one name for every path to the file. SQLite creates the target of a link
  static std::filesystem::path
  _resolved (const std::filesystem::path &file)
  {
    auto path = std::filesystem::absolute (file);
    for (int links = 0; links < 40 && std::filesystem::is_symlink (path);
         ++links)
      path = path.parent_path () / std::filesystem::read_symlink (path);
    return std::filesystem::weakly_canonical (path);
  }

  void
  hold (bool exclusive)
  {
    if (!flock (fd, (exclusive ? LOCK_EX : LOCK_SH) | LOCK_NB))
      return;
    if (errno == EWOULDBLOCK)
      throw catalog_error (SQLITE_BUSY, "catalog in use");
    throw std::system_error (errno, std::generic_category ());
  }
};

catalog_store::catalog_store (std::shared_ptr<workspace_lock> lock,
                              const std::filesystem::path &file, int flags)
    : workspace (std::move (lock))
{
  sqlite3 *handle;
  const auto &path = workspace ? workspace->path : file;
  if (workspace)
    flags |= SQLITE_OPEN_NOFOLLOW;
  const int code = sqlite3_open_v2 (path.c_str (), &handle, flags, nullptr);
  db.reset (handle);
  _check (handle, code);
  if (workspace)
    workspace->require_single_name (false);
  _check (handle, sqlite3_busy_timeout (handle, 1000));
  if (!(flags & SQLITE_OPEN_READONLY) && sqlite3_db_readonly (handle, "main"))
    throw catalog_error (SQLITE_READONLY, "catalog is read-only");

  _exec (handle, "PRAGMA foreign_keys=ON; PRAGMA synchronous=EXTRA;");
  if (!statement (
           *this,
           "SELECT 1 FROM pragma_foreign_keys(), pragma_synchronous(), "
           "pragma_journal_mode()"
           " WHERE foreign_keys=1 AND synchronous=3 AND journal_mode='delete'")
           .step ())
    throw catalog_error (SQLITE_ERROR,
                         "catalog durability settings unavailable");
}

catalog_store::catalog_store (const std::filesystem::path &file, access mode)
    : catalog_store (file.empty () || mode == access::snapshot
                         ? nullptr
                         : std::make_shared<workspace_lock> (file, mode),
                     file,
                     mode == access::read_only || mode == access::snapshot
                         ? SQLITE_OPEN_READONLY
                     : mode == access::create
                         ? SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE
                         : SQLITE_OPEN_READWRITE)
{
  const bool read_only = mode == access::read_only || mode == access::snapshot;
  const int version = _version (*this);
  if (!version && mode != access::create)
    throw catalog_error (SQLITE_NOTADB, "unrecognized catalog");
  if (!read_only)
    _require_catalog (*this);
  if (version == _current_version ())
    return;

  if (read_only)
    {
      catalog_store copy (nullptr, {},
                          SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE);
      _copy (connection (), copy.connection ());
      copy.upgrade ();
      _exec (copy.connection (), "PRAGMA query_only=ON");
      db = std::move (copy.db);
      return;
    }
  if (version)
    {
      // connections of an earlier build would not notice the change. the lock
      // is not converted atomically, so another process can finish the upgrade
      workspace->hold (true);
      if (_version (*this) != _current_version ())
        {
          const auto base = file.string () + ".v" + std::to_string (version);
          auto name = base;
          for (int i = 2; std::filesystem::exists (name); ++i)
            name = base + "-" + std::to_string (i);
          backup (name);
        }
    }
  upgrade ();
  if (version && mode != access::exclusive)
    workspace->hold (false);
}

// a step can replace a table that others refer to. the setting does nothing
// inside a transaction, so this encloses the write
struct catalog_store::unchecked_references
{
  catalog_store &store;

  explicit unchecked_references (catalog_store &store) : store (store)
  {
    _exec (store.connection (), "PRAGMA foreign_keys=OFF");
  }
  ~unchecked_references ()
  {
    // a connection that no longer checks references is unusable
    if (store.db
        && sqlite3_exec (store.db.get (), "PRAGMA foreign_keys=ON", nullptr,
                         nullptr, nullptr)
               != SQLITE_OK)
      store.db.reset ();
  }
};

// the caller owns the whole database, except when it is still empty and
// another opener can win the race for the first write
void
catalog_store::upgrade ()
{
  auto *handle = connection ();
  const unchecked_references guard (*this);
  catalog_write tx (*this);
  int version = _version (tx);
  if (!version)
    {
      _exec (handle, catalog_schema);
      version = first_catalog;
    }
  for (const auto *step : catalog_steps ().subspan (version - first_catalog))
    {
      _exec (handle, step);
      _exec (handle,
             ("PRAGMA user_version=" + std::to_string (++version)).c_str ());
    }
  if (statement (tx, "PRAGMA foreign_key_check").step ())
    throw catalog_error (SQLITE_CORRUPT,
                         "inconsistent catalog references after upgrade");
  tx.commit ();
}

sqlite3 *
catalog_store::connection () const
{
  if (!db)
    throw catalog_error (SQLITE_ABORT,
                         "catalog unavailable after failed rollback");
  return db.get ();
}

catalog_write::catalog_write (catalog_store &store) : store (store)
{
  _exec (store.connection (), "BEGIN IMMEDIATE");
}

void
catalog_write::require_active () const
{
  if (!active)
    throw catalog_error (SQLITE_ABORT, "catalog write already ended");
}

void
catalog_write::rollback () noexcept
{
  if (!active)
    return;
  active = false;
  // SQLite may already have rolled back the transaction after an I/O error
  sqlite3 *db = store.db.get ();
  if (!sqlite3_get_autocommit (db)
      && sqlite3_exec (db, "ROLLBACK", nullptr, nullptr, nullptr) != SQLITE_OK)
    store.db.reset ();
}

catalog_write::~catalog_write () { rollback (); }

void
catalog_write::commit ()
{
  require_active ();
  try
    {
      _exec (store.connection (), "COMMIT");
      active = false;
    }
  catch (...)
    {
      rollback ();
      throw;
    }
}

statement::statement (catalog_store &store, catalog_write *tx, const char *sql,
                      std::span<const value> args)
try : writer (tx)
  {
    if (tx)
      tx->require_active ();
    sqlite3 *db = store.connection ();
    sqlite3_stmt *query;
    const char *tail;
    _check (db, sqlite3_prepare_v2 (db, sql, -1, &query, &tail));
    stmt.reset (query);
    if (!query || *tail
        || sqlite3_bind_parameter_count (query)
               != static_cast<int> (args.size ()))
      throw catalog_error (
          SQLITE_MISUSE,
          "expected one catalog statement with all parameters bound");
    if (!tx && !sqlite3_stmt_readonly (query))
      throw catalog_error (SQLITE_MISUSE, "mutation requires a catalog write");

    int index = 0;
    for (const auto &arg : args)
      {
        ++index;
        _check (db, std::visit (
                        [&]<typename T> (T v)
                          {
                            if constexpr (std::is_same_v<T, std::nullptr_t>)
                              return sqlite3_bind_null (query, index);
                            if constexpr (std::is_same_v<T, std::int64_t>)
                              return sqlite3_bind_int64 (query, index, v);
                            if constexpr (std::is_same_v<T, double>)
                              return sqlite3_bind_double (query, index, v);
                            if constexpr (std::is_same_v<T, std::string_view>)
                              return sqlite3_bind_text64 (
                                  query, index, v.empty () ? "" : v.data (),
                                  v.size (), SQLITE_TRANSIENT, SQLITE_UTF8);
                            if constexpr (std::is_same_v<T, bytes>)
                              return v.empty ()
                                         ? sqlite3_bind_zeroblob (query, index,
                                                                  0)
                                         : sqlite3_bind_blob64 (
                                               query, index, v.data (),
                                               v.size (), SQLITE_TRANSIENT);
                          },
                        arg));
      }
  }
catch (...)
  {
    if (tx)
      tx->rollback ();
    throw;
  }

bool
statement::step ()
{
  if (done)
    return false;
  if (writer)
    writer->require_active ();
  const int code = sqlite3_step (stmt.get ());
  if (code == SQLITE_ROW)
    return true;
  done = true;
  if (code == SQLITE_DONE)
    return false;
  catalog_error error (code, sqlite3_errmsg (sqlite3_db_handle (stmt.get ())));
  if (writer)
    writer->rollback ();
  throw error;
}

std::int64_t
statement::run ()
{
  if (!writer || done || sqlite3_column_count (stmt.get ()))
    {
      if (writer)
        writer->rollback ();
      throw catalog_error (SQLITE_MISUSE,
                           "expected a write without result columns");
    }
  step ();
  return sqlite3_changes64 (sqlite3_db_handle (stmt.get ()));
}

std::string
statement::text (int i) const
{
  const auto p
      = reinterpret_cast<const char *> (sqlite3_column_text (stmt.get (), i));
  return p ? std::string (p, sqlite3_column_bytes (stmt.get (), i))
           : std::string ();
}

statement::bytes
statement::blob (int i) const
{
  const auto p = static_cast<const std::uint8_t *> (
      sqlite3_column_blob (stmt.get (), i));
  return { p,
           static_cast<std::size_t> (sqlite3_column_bytes (stmt.get (), i)) };
}

static void
_io_check (int result)
{
  if (result < 0)
    throw std::system_error (errno, std::generic_category ());
}

std::filesystem::path
catalog_store::file () const
{
  return sqlite3_db_filename (connection (), "main");
}

namespace
{
namespace fs = std::filesystem;

// the lock covers both the database and its journal. a scan must never
// follow a link or act on the name of a directory alone
struct copy_stage
{
  const fs::path &path;
  const int fd;
  bool owned = false;

  explicit copy_stage (const fs::path &path)
      : path (path), fd (open (path.c_str (), O_RDONLY | O_DIRECTORY
                                                  | O_CLOEXEC | O_NOFOLLOW))
  {
  }

  copy_stage (const copy_stage &) = delete;

  ~copy_stage ()
  {
    if (owned)
      {
        unlinkat (fd, "snapshot-journal", 0);
        unlinkat (fd, "snapshot", 0);
        unlinkat (fd, "owner", 0);
        rmdir (path.c_str ());
      }
    if (fd >= 0)
      close (fd);
  }

  static std::string
  signature (const struct stat &info)
  {
    return "darktable catalog copy " + std::to_string (info.st_dev) + "/"
           + std::to_string (info.st_ino);
  }

  void
  start ()
  {
    _io_check (fd);
    _io_check (flock (fd, LOCK_EX));
    struct stat info{};
    _io_check (fstat (fd, &info));
    const auto marker = signature (info);
    const int owner
        = openat (fd, "owner", O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
    _io_check (owner);
    owned = true;
    const auto n = write (owner, marker.data (), marker.size ());
    _io_check (close (owner));
    if (n != ssize_t (marker.size ()))
      throw std::runtime_error ("cannot mark catalog copy");
    const int file = openat (fd, "snapshot",
                             O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
    _io_check (file);
    _io_check (close (file));
  }

  void
  recover ()
  {
    struct stat info{};
    struct stat witness{};
    if (fd < 0 || fstat (fd, &info) || info.st_uid != geteuid ()
        || (info.st_mode & 077)
        || fstatat (fd, "owner", &witness, AT_SYMLINK_NOFOLLOW)
        || !S_ISREG (witness.st_mode) || witness.st_uid != geteuid ()
        || witness.st_nlink != 1 || flock (fd, LOCK_EX | LOCK_NB))
      return;
    const auto marker = signature (info);
    std::string contents (marker.size () + 1, '\0');
    const int owner
        = openat (fd, "owner", O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);
    if (owner < 0)
      return;
    const auto n = read (owner, contents.data (), contents.size ());
    close (owner);
    owned = n == ssize_t (marker.size ()) && contents.starts_with (marker);
  }
};
}

void
catalog_store::backup (const std::filesystem::path &destination) const
{
  if (!sqlite3_get_autocommit (connection ()))
    throw catalog_error (SQLITE_BUSY, "cannot back up during a catalog write");

  const auto directory = fs::absolute (destination).parent_path ();
  const auto release = [] (DIR *d) { closedir (d); };
  const std::unique_ptr<DIR, decltype (release)> parent (
      opendir (directory.c_str ()));
  if (!parent)
    throw std::system_error (errno, std::generic_category ());
  while (const auto *entry = readdir (parent.get ()))
    if (std::string_view (entry->d_name).starts_with (".darktable-copy-"))
      copy_stage (directory / entry->d_name).recover ();

  auto name = (directory / ".darktable-copy-XXXXXX").string ();
  if (!mkdtemp (name.data ()))
    throw std::system_error (errno, std::generic_category ());
  const fs::path path (name);
  copy_stage stage (path);
  stage.start ();
  {
    catalog_store copy (nullptr, path / "snapshot", SQLITE_OPEN_READWRITE);
    _copy (connection (), copy.connection ());

    statement integrity (copy, "PRAGMA integrity_check");
    if (!integrity.step () || integrity.text (0) != "ok"
        || statement (copy, "PRAGMA foreign_key_check").step ())
      throw catalog_error (SQLITE_CORRUPT, "inconsistent catalog snapshot");
  }
  // a stale journal could be replayed into the new catalog on first open
  for (const auto *suffix : { "-journal", "-wal", "-shm" })
    if (fs::exists (fs::symlink_status (destination.string () + suffix)))
      throw std::system_error (std::make_error_code (std::errc::file_exists));
  const int dir = dirfd (parent.get ());
  _io_check (renameat2 (stage.fd, "snapshot", dir,
                        destination.filename ().c_str (), RENAME_NOREPLACE));
  _io_check (fsync (stage.fd));
  _io_check (fsync (dir));
}

void
catalog_store::restore (const std::filesystem::path &snapshot,
                        const std::filesystem::path &destination)
{
  auto source = catalog_store::snapshot (snapshot);
  _require_catalog (source);
  source.backup (destination);
}
}
