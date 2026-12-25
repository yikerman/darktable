/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "catalog/revision.h"
#include "session/automation/commands.h"
#ifdef DT_LUA
#include "session/lua/runtime.h"
#endif
#include "codecs/input.h"
#include "runtime/photo.h"
#include "session/edited_export.h"

#include <charconv>
#include <clocale>
#include <cstdio>
#include <glib/gi18n.h>
#include <string_view>

using namespace dt;

static revision_closure
_load (const char *catalog, std::string_view version)
{
  version_id id{};
  const auto end = version.data () + version.size ();
  const auto parsed = std::from_chars (version.data (), end, id.value);
  if (parsed.ec != std::errc{} || parsed.ptr != end || id.value <= 0)
    throw std::invalid_argument (_ ("expected a positive version ID"));

  auto store = catalog_store::read_only (catalog);
  const auto info = find_version (store, id);
  if (!info || !info->head)
    throw std::invalid_argument (_ ("version has no saved edit"));
  return load_revision (store, *info->head);
}

// the same commands, checks and outcomes as every other automation client
static int
_automate (std::string_view mode, const char *catalog,
           std::span<char *const> arguments)
{
  auto store = catalog_store::existing (catalog);
  edit_events events;
  work_queue workers;
  automation::command_service service (store, events, workers);
  if (mode == "--command")
    {
      const auto given = arguments.size () > 1
                             ? automation::parse_json (arguments[1])
                             : automation::record{};
      if (!given.as<automation::record> ())
        throw std::invalid_argument (_ ("expected a JSON object"));
      const auto reply
          = service.run (arguments[0], *given.as<automation::record> ());
      const automation::record result{ { "status", automation::outcome_name (
                                                       reply.status) },
                                       { "message", reply.message },
                                       { "result", reply.body } };
      std::puts (automation::write_json (result).c_str ());
      return reply.status == automation::outcome::completed ? 0 : 1;
    }
#ifdef DT_LUA
  bool succeeded = false;
  automation::lua_runtime lua (service, events);
  lua.run_file (arguments[0], { arguments.begin () + 1, arguments.end () },
                [&] (bool ok, const std::string &text)
                  {
                    succeeded = ok;
                    if (!ok)
                      std::fprintf (stderr, "darktable-cli: %s\n",
                                    text.c_str ());
                  });
  lua.finish ();
  return succeeded ? 0 : 1;
#else
  throw std::runtime_error (_ ("this build has no Lua"));
#endif
}

int
main (int argc, char **argv)
{
  std::setlocale (LC_MESSAGES, "");
  textdomain ("darktable");
  const std::string_view mode = argc > 1 ? argv[1] : "";
  if ((mode == "--command" && (argc == 4 || argc == 5))
      || (mode == "--lua" && argc >= 4))
    {
      try
        {
          return _automate (mode, argv[2], { argv + 3, argv + argc });
        }
      catch (const std::exception &error)
        {
          std::fprintf (stderr, "darktable-cli: %s\n", error.what ());
          return 1;
        }
    }
  if (argc != 4)
    {
      const bool help = argc == 2
                        && (std::string_view (argv[1]) == "--help"
                            || std::string_view (argv[1]) == "-h");
      std::fputs (
          _ ("usage: darktable-cli CATALOG VERSION_ID OUTPUT.tif\n"
             "       darktable-cli --command CATALOG NAME [JSON]\n"
             "       darktable-cli --lua CATALOG SCRIPT [ARGUMENT ...]\n"
             "export the saved edit as a full-resolution float TIFF without "
             "replacing existing files,\n"
             "run one automation command and print its outcome as JSON, or "
             "run a script\n"),
          help ? stdout : stderr);
      return help ? 0 : 2;
    }

  try
    {
      const auto document = _load (argv[1], argv[2]);
      const auto &image = *document.root;
      const auto &original = document.resources.originals.at (image.source);
      if (!original)
        throw std::invalid_argument (_ ("original is offline or has changed"));
      const auto decoded
          = decode_source (*original, decode_quality::full, image.working);
      render_options options{ photo_bounds (image, decoded) };
      options.exposure.emplace (image.source, camera_exposure (decoded));
      const auto job = pin_export (document.root, document.resources, options,
                                   { argv[3] });
      const auto result
          = reconcile_file (job.output.path, deliver_decoded (job, decoded));
      if (result.status == file_status::skipped)
        throw std::runtime_error (_ ("output already exists"));
      if (result.status == file_status::unknown)
        throw std::runtime_error (
            _ ("file publication could not be confirmed"));
      if (!result.message.empty ())
        std::fprintf (stderr, "darktable-cli: %s\n", result.message.c_str ());
      return result.status == file_status::delivered ? 0 : 1;
    }
  catch (const std::exception &error)
    {
      std::fprintf (stderr, "darktable-cli: %s\n", error.what ());
      return 1;
    }
}
