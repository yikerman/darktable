/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include <cstdlib>
#include <filesystem>
#include <stdexcept>
#include <string>

namespace dt::cases
{
// create once at the start of main, before any library caches its paths
struct profile
{
  const std::filesystem::path home, config, cache, output, database;

  profile ()
      : home (make_home ()), config (home / "config"), cache (home / "cache"),
        output (home / "output"), database (home / "catalog.db")
  {
    std::filesystem::create_directory (output);
    bind ("HOME", home);
    bind ("XDG_CONFIG_HOME", config);
    bind ("XDG_CACHE_HOME", cache);
    bind ("XDG_DATA_HOME", home / "data");
    bind ("XDG_STATE_HOME", home / "state");
    bind ("TMPDIR", home / "tmp");
  }

  profile (const profile &) = delete;

  ~profile () { std::filesystem::remove_all (home); }

private:
  static void
  bind (const char *key, const std::filesystem::path &path)
  {
    std::filesystem::create_directory (path);
    if (setenv (key, path.c_str (), 1))
      throw std::runtime_error (key);
  }

  static std::filesystem::path
  make_home ()
  {
    const auto temp
        = std::filesystem::absolute (std::filesystem::temp_directory_path ());
    auto pattern = (temp / "darktable-XXXXXX").string ();
    if (!mkdtemp (pattern.data ()))
      throw std::runtime_error ("cannot create test profile");
    return pattern;
  }
};
}
