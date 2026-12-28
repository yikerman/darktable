/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ops/watermark/settings.h"
#include "session/jobs/export_batch.h"
#include "session/session_store.h"
#include "tests/unit/COLOR_BOUNDARY/check.h"
#include "tests/unit/support/profile.h"

#include <bit>
#include <format>
#include <glib.h>
#include <png.h>

using namespace dt;
using cases::check;
namespace fs = std::filesystem;

namespace
{
using rgb = std::array<std::uint8_t, 3>;
constexpr rgb base{ 64, 128, 180 };

void
_source (const fs::path &path, bool marker)
{
  png_image image{};
  image.version = PNG_IMAGE_VERSION;
  image.width = 240;
  image.height = 120;
  image.format = PNG_FORMAT_RGBA;
  using rgba = std::array<std::uint8_t, 4>;
  std::vector<rgba> pixels;
  for (int y = 0; y < 120; ++y)
    for (int x = 0; x < 240; ++x)
      pixels.push_back (!marker   ? rgba{ base[0], base[1], base[2], 255 }
                        : x < 80  ? rgba{}
                        : x < 160 ? rgba{ 255, 0, 0, 128 }
                                  : rgba{ 0, 0, 255, 255 });
  check (png_image_write_to_file (&image, path.c_str (), 0, pixels.data (), 0,
                                  nullptr));
}

void
_verify (const fs::path &path, rgb middle)
{
  png_image image{};
  image.version = PNG_IMAGE_VERSION;
  check (png_image_begin_read_from_file (&image, path.c_str ()));
  check (image.width == 240 && image.height == 120);
  image.format = PNG_FORMAT_RGB;
  std::vector<rgb> pixels (image.width * image.height);
  check (png_image_finish_read (&image, nullptr, pixels.data (), 0, nullptr));
  for (unsigned i = 0; i < pixels.size (); ++i)
    {
      const auto x = i % 240;
      const auto expected = x < 80    ? base
                            : x < 160 ? middle
                                      : rgb{ 32, 64, 218 };
      for (int c = 0; c < 3; ++c)
        check (std::abs (pixels[i][c] - expected[c]) <= 1);
    }
}

void
_cli (const cases::profile &paths, version_id id)
{
  int status;
  const auto command
      = std::format ("'{}' --export '{}' {} --preset mark", DT_CLI_PATH,
                     paths.database.string (), id.value);
  check (g_spawn_command_line_sync (command.c_str (), nullptr, nullptr,
                                    &status, nullptr)
         && status == 0);
}
}

int
main ()
{
  const cases::profile paths;
  const auto path = paths.home / "original.png";
  const auto custom = paths.home / "mark.PNG";
  _source (path, false);
  _source (custom, true);
  catalog_store store (paths.database);
  edit_events events;
  const auto id = import_source (store, events, path);
  const auto ids = std::array{ id };
  change_facts (store, events, ids,
                { .metadata = { { "title", "red" }, { "gps", "47,8" } } });
  auto doc = document_session::open (store, id);
  auto settings = default_export (export_format::png);
  settings.pattern = (paths.output / "marked").string ();
  settings.delivery.depth = precision::u8;
  save_setting (store, "export", "mark", encode_export (settings));
  auto root = *doc.editor.current ();
  const auto save = [&] (ops::watermark_settings marker)
    {
      root.stack = { { instance_id{ 41 }, std::move (marker) } };
      check (doc.editor.apply (checked (validate_order (root)))
             == edit_result::changed);
      check (doc.save (store, events));
    };
  constexpr std::string_view svg
      = R"svg(<svg xmlns="http://www.w3.org/2000/svg" width="$(WIDTH.EXPORT)" height="$(HEIGHT.EXPORT)"><rect x="80" width="80" height="120" fill="$(TITLE)" opacity=".5"/><rect x="160" width="80" height="120" fill="blue"/></svg>)svg";
  save ({ .filename = "check.svg",
          .artwork = doc.own (pinned_asset (
              { std::bit_cast<const std::uint8_t *> (svg.data ()),
                svg.size () })),
          .opacity = 50 });
  const auto frozen = capture_exports (store, ids, std::array{ settings });
  const auto &variables = *frozen.at (0).items.at (0).variables;
  check (!variables.metadata.contains ("gps")
         && variables.metadata.at ("title") == "red");
  change_facts (store, events, ids, { .metadata = { { "title", "blue" } } });
  check (run_exports (frozen).front ().file.value ().status
         == file_status::delivered);
  _verify (paths.output / "marked.png", { 112, 96, 135 });
  _cli (paths, id);
  _verify (paths.output / "marked_01.png", { 48, 96, 199 });
  save ({ .filename = "mark.PNG",
          .artwork = doc.own (pinned_asset::read (custom).value ()),
          .opacity = 50 });
  fs::remove (custom);
  _cli (paths, id);
  _verify (paths.output / "marked_02.png", { 112, 96, 135 });
}
