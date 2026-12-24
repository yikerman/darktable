/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "common/revision.h"
#include "imageio/edited_export.h"
#include "imageio/input.h"

#include <glib/gi18n.h>
#include <charconv>
#include <clocale>
#include <cstdio>
#include <string_view>

using namespace dt;

static revision_closure _load(const char *catalog, std::string_view version)
{
  version_id id{};
  const auto end = version.data() + version.size();
  const auto parsed = std::from_chars(version.data(), end, id.value);
  if(parsed.ec != std::errc{} || parsed.ptr != end || id.value <= 0)
    throw std::invalid_argument(_("expected a positive version ID"));

  auto store = catalog_store::read_only(catalog);
  const auto info = find_version(store, id);
  if(!info || !info->head) throw std::invalid_argument(_("version has no saved edit"));
  return load_revision(store, *info->head);
}

int main(int argc, char **argv)
{
  std::setlocale(LC_MESSAGES, "");
  textdomain("darktable");
  if(argc != 4)
  {
    const bool help = argc == 2 && (std::string_view(argv[1]) == "--help" || std::string_view(argv[1]) == "-h");
    std::fputs(_("usage: darktable-cli CATALOG VERSION_ID OUTPUT.tif\n"
                 "export the saved edit as a full-resolution float TIFF without replacing existing files\n"),
               help ? stdout : stderr);
    return help ? 0 : 2;
  }

  try
  {
    const auto document = _load(argv[1], argv[2]);
    const auto &image = *document.root;
    const auto &original = document.resources.originals.at(image.source);
    if(!original) throw std::invalid_argument(_("original is offline or has changed"));
    const auto decoded = decode_source(*original, decode_quality::full, image.working);
    if(decoded.facts.decoder == image_decoder::bayer)
      throw std::invalid_argument(_("this export requires an RGB original"));
    render_options options{decoded.rgb().bounds()};
    options.exposure.emplace(image.source, exposure_facts{decoded.facts.camera_bias});
    const auto job = pin_export(document.root, document.resources, options, {argv[3]});
    const auto result = reconcile_file(job.output.path, deliver_decoded(job, decoded));
    if(result.status == file_status::skipped) throw std::runtime_error(_("output already exists"));
    if(result.status == file_status::unknown) throw std::runtime_error(_("file publication could not be confirmed"));
    if(!result.message.empty()) std::fprintf(stderr, "darktable-cli: %s\n", result.message.c_str());
    return result.status == file_status::delivered ? 0 : 1;
  }
  catch(const std::exception &error)
  {
    std::fprintf(stderr, "darktable-cli: %s\n", error.what());
    return 1;
  }
}
