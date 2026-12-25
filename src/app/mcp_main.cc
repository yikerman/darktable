/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "session/automation/server.h"

#include <clocale>
#include <memory>
#include <unistd.h>

using namespace dt;
namespace fs = std::filesystem;

// removed after the catalog has closed
struct private_catalog
{
  fs::path folder;
  ~private_catalog ()
  {
    std::error_code ignored;
    if (!folder.empty ())
      fs::remove_all (folder, ignored);
  }
};

int
main (int argc, char **argv)
{
  std::setlocale (LC_MESSAGES, "");
  fs::path catalog;
  bool read_only = false;
  for (int i = 1; i < argc; ++i)
    {
      const std::string_view arg = argv[i];
      if (arg == "--read-only")
        read_only = true;
      else if (arg == "--catalog" && i + 1 < argc)
        catalog = argv[++i];
      else
        {
          const bool help = arg == "--help" || arg == "-h";
          std::fputs (
              "usage: darktable-mcp [--catalog FILE] [--read-only]\n"
              "serve the Model Context Protocol on standard input and "
              "output.\n"
              "without --catalog, imported images are forgotten on exit\n",
              help ? stdout : stderr);
          return help ? 0 : 2;
        }
    }

  // a library that prints must not corrupt the protocol
  const int copy = dup (STDOUT_FILENO);
  std::unique_ptr<std::FILE, int (*) (std::FILE *)> out (
      copy < 0 ? nullptr : fdopen (copy, "w"), std::fclose);
  if (!out || dup2 (STDERR_FILENO, STDOUT_FILENO) < 0)
    {
      std::perror ("darktable-mcp");
      return 1;
    }
  try
    {
      private_catalog temporary;
      if (catalog.empty ())
        {
          auto pattern = (fs::temp_directory_path () / "darktable-mcp-XXXXXX")
                             .string ();
          if (!mkdtemp (pattern.data ()))
            throw std::system_error (errno, std::generic_category ());
          temporary.folder = pattern;
          catalog = temporary.folder / "catalog.db";
          catalog_store{ catalog };
        }
      auto store = read_only ? catalog_store::read_only (catalog)
                             : catalog_store::existing (catalog);
      edit_events events;
      work_queue workers;
      automation::command_service service (store, events, workers,
                                           { .read_only = read_only });
      automation::serve_mcp (service, stdin, out.get ());
      return std::fclose (out.release ()) ? 1 : 0;
    }
  catch (const std::exception &error)
    {
      std::fprintf (stderr, "darktable-mcp: %s\n", error.what ());
      return 1;
    }
}
