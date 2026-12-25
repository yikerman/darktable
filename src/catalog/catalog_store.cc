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
#include <fcntl.h>
#include <sys/file.h>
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
  if (statement (store,
                 "SELECT 1 FROM sqlite_schema WHERE name='portable_document'")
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

// an idle editor can retain undo roots between SQLite transactions. serialize
// offline collection against the workspace without opening extra descriptors
// on the database itself (which would interfere with SQLite's record locks).
// the lock is a file NAME-lock beside the catalog. it stays there, because
// removing it would let two processes lock different files.
struct catalog_store::workspace_lock
{
  int fd;
  workspace_lock (const std::filesystem::path &file, access mode)
  {
    if (mode != access::create && !std::filesystem::is_regular_file (file))
      throw catalog_error (SQLITE_CANTOPEN,
                           "there is no catalog with this name");
    const auto name = _resolved (file).string () + "-lock";
    fd = open (name.c_str (), O_RDONLY | O_CREAT | O_CLOEXEC, 0666);
    if (fd < 0)
      fd = open (
          name.c_str (),
          O_RDONLY
              | O_CLOEXEC); // of another user, or on a read-only file system
    if (fd < 0)
      {
        // where nothing can be written, nothing changes under a reader
        if (mode == access::read_only)
          return;
        throw std::system_error (errno, std::generic_category (), name);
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
  ~workspace_lock ()
  {
    if (fd >= 0)
      close (fd);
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
  const int code = sqlite3_open_v2 (file.c_str (), &handle, flags, nullptr);
  db.reset (handle);
  _check (handle, code);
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
                      std::initializer_list<value> args)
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

void
catalog_store::backup (const std::filesystem::path &destination) const
{
  if (!sqlite3_get_autocommit (connection ()))
    throw catalog_error (SQLITE_BUSY, "cannot back up during a catalog write");

  // publish one validated file in the destination directory, without replacing
  // an existing catalog or making a partially copied file available for
  // restore
  const auto directory
      = std::filesystem::absolute (destination).parent_path ();
  auto temp = (directory / ".darktable-XXXXXX").string ();
  const int fd = mkstemp (temp.data ());
  _io_check (fd);
  try
    {
      _io_check (close (fd));
      {
        catalog_store copy (nullptr, temp, SQLITE_OPEN_READWRITE);
        _copy (connection (), copy.connection ());

        statement integrity (copy, "PRAGMA integrity_check");
        if (!integrity.step () || integrity.text (0) != "ok"
            || statement (copy, "PRAGMA foreign_key_check").step ())
          throw catalog_error (SQLITE_CORRUPT,
                               "inconsistent catalog snapshot");
      }
      _io_check (renameat2 (AT_FDCWD, temp.c_str (), AT_FDCWD,
                            destination.c_str (), RENAME_NOREPLACE));
    }
  catch (...)
    {
      unlink (temp.c_str ());
      throw;
    }
  const int dir
      = open (directory.c_str (), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
  _io_check (dir);
  const int result = fsync (dir);
  const int error = errno;
  _io_check (close (dir));
  if (result < 0)
    throw std::system_error (error, std::generic_category ());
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
