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
#include "session/interpolation.hpp"
#include "session/jobs/export_batch.h"

#include <charconv>
#include <clocale>
#include <cstdio>
#include <glib/gi18n.h>
#include <string_view>

using namespace dt;

static version_id
_version (std::string_view version)
{
  version_id id{};
  const auto end = version.data () + version.size ();
  const auto parsed = std::from_chars (version.data (), end, id.value);
  if (parsed.ec != std::errc{} || parsed.ptr != end || id.value <= 0)
    throw std::invalid_argument (_ ("expected a positive version ID"));

  return id;
}

static revision_closure
_load (catalog_store &store, version_id id)
{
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

static bool
_export_flag (const char *value)
{
  if (std::string_view (value) == "1" || !g_ascii_strcasecmp (value, "true"))
    return true;
  if (std::string_view (value) == "0" || !g_ascii_strcasecmp (value, "false"))
    return false;
  throw std::invalid_argument (_ ("expected 0, 1, false or true"));
}

static int
_export (const char *catalog, std::string_view version,
         std::span<char *const> args, bool sidecars)
{
  auto store = catalog_store::read_only (catalog);
  const auto id = _version (version);
  auto config = std::filesystem::path (g_get_user_config_dir ()) / "darktable";
  std::vector<export_settings> choices;
  std::optional<bool> high_quality, all_masks;
  for (std::size_t i = 0; i < args.size (); ++i)
    {
      const std::string_view flag = args[i];
      if (++i == args.size ())
        throw std::invalid_argument (_ ("missing export option value"));
      if (flag == "--configdir")
        config = args[i];
      else if (!sidecars && flag == "--hq")
        high_quality = _export_flag (args[i]);
      else if (!sidecars && flag == "--export_masks")
        all_masks = _export_flag (args[i]);
      else if (flag == "--settings")
        choices.push_back (decode_export (args[i]));
      else if (flag == "--preset")
        {
          const auto saved = saved_settings (store, "export");
          auto preset = saved.find (args[i]);
          if (preset == saved.end ())
            throw std::invalid_argument (_ ("unknown export preset"));
          choices.push_back (decode_export (preset->second));
        }
      else
        throw std::invalid_argument (_ ("unknown export option"));
    }
  if (choices.empty ())
    choices.push_back (default_export ());
  if (sidecars && choices.size () != 1)
    throw std::invalid_argument (_ ("choose one setting for XMP"));
  g_autoptr (GKeyFile) profile = g_key_file_new ();
  g_autoptr (GError) error = nullptr;
  if (!g_key_file_load_from_file (profile,
                                  (config / "desktop-gtk4.ini").c_str (),
                                  G_KEY_FILE_NONE, &error)
      && !g_error_matches (error, G_FILE_ERROR, G_FILE_ERROR_NOENT))
    throw std::runtime_error (error->message);
  g_autofree auto *fields = g_key_file_get_string (
      profile, "plugins/lighttable/metadata", "fields", nullptr);
  g_autofree auto *omit = g_key_file_get_string (
      profile, "tagging", "omit_tag_hierarchy", nullptr);
  const auto selected = [&] (const filter_preference &pref)
    {
      g_autofree auto *name
          = g_key_file_get_string (profile, pref.group, pref.key, nullptr);
      return name ? pref.read (name) : pref.initial;
    };
  const interpolation_filters filters{ selected (warp_preference),
                                       selected (scaling_preference) };
  const auto visibility = labels::parse_fields (fields ? fields : "[]");
  for (auto &s : choices)
    {
      if (!sidecars
          && (s.destination != export_destination::disk || s.clipboard))
        throw std::invalid_argument (
            _ ("choose a disk export for the command line"));
      s.delivery.filters = filters;
      if (high_quality)
        s.delivery.high_quality = *high_quality;
      if (all_masks)
        s.delivery.all_masks = *all_masks;
      labels::filter_metadata (visibility, s);
      if (!s.omit_hierarchy)
        s.omit_hierarchy = omit
                           && (std::string_view (omit) == "1"
                               || std::string_view (omit) == "true");
    }
  const auto batches
      = capture_exports (store, std::array{ id }, choices, nullptr, sidecars);
  int code = 0;
  for (const auto &result : run_exports (batches))
    if (result.file && result.file->status == file_status::delivered)
      std::puts (result.path.c_str ());
    else
      {
        const auto reason = result.file && !result.file->message.empty ()
                                ? result.file->message.c_str ()
                                : _ ("output not delivered");
        std::fprintf (stderr, "darktable-cli: %s: %s\n", result.path.c_str (),
                      reason);
        code = 1;
      }
  return code;
}

int
main (int argc, char **argv)
{
  std::setlocale (LC_MESSAGES, "");
  textdomain ("darktable");
  const std::string_view mode = argc > 1 ? argv[1] : "";
  if (((mode == "--export" || mode == "--write-xmp") && argc >= 4)
      || (mode == "--command" && (argc == 4 || argc == 5))
      || (mode == "--lua" && argc >= 4))
    {
      try
        {
          if (mode == "--export" || mode == "--write-xmp")
            return _export (argv[2], argv[3], { argv + 4, argv + argc },
                            mode == "--write-xmp");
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
             "       darktable-cli --export CATALOG VERSION_ID [--configdir "
             "DIR] [--hq BOOL] [--export_masks BOOL] "
             "[--preset NAME | --settings JSON] ...\n"
             "       darktable-cli --write-xmp CATALOG VERSION_ID "
             "[--configdir DIR] [--preset NAME | --settings JSON]\n"
             "       darktable-cli --command CATALOG NAME [JSON]\n"
             "       darktable-cli --lua CATALOG SCRIPT [ARGUMENT ...]\n"
             "use --export to render to disk or --write-xmp to write one "
             "descriptive sidecar, leaving existing XMP untouched\n"
             "export settings use the desktop preset format, for example "
             "{\"format\":\"tiff\",\"depth\":\"f16\",\"pattern\":\"out/"
             "$(FILE_NAME)\"}\n"
             "--hq and --export_masks override high_quality and all_masks "
             "for every export (0|1|false|true, both default to false)\n"
             "without options, export the saved edit as a full-resolution "
             "float TIFF without "
             "replacing existing files,\n"
             "run one automation command and print its outcome as JSON, or "
             "run a script\n"),
          help ? stdout : stderr);
      return help ? 0 : 2;
    }

  try
    {
      auto store = catalog_store::read_only (argv[1]);
      const auto id = _version (argv[2]);
      const auto document = _load (store, id);
      const auto &image = *document.root;
      const auto &original = document.resources.originals.at (image.source);
      if (!original)
        throw std::invalid_argument (_ ("original is offline or has changed"));
      const auto decoded = decode_original (image, document.resources);
      render_options options{ photo_bounds (image, decoded) };
      if (uses_variables (image))
        {
          auto v = capture_output_variables (store, id);
          v.crop = { options.region.width, options.region.height };
          options.variables
              = std::make_shared<const output_variables> (std::move (v));
        }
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
