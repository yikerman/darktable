/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "catalog/edit_presets.h"
#include "codecs/input.h"
#include "ops/exposure/settings.h"
#include "session/jobs/derived_images.hpp"
#include "session/prepare_import.h"
#include "tests/unit/support/edits.h"
#include "tests/unit/support/profile.h"

#include <fstream>
#include <iostream>

int
main ()
{
  dt::cases::profile paths;
  using namespace dt;
  namespace fs = std::filesystem;
  const auto package = paths.home / "package";
  fs::create_directory (package);
  std::ofstream (package / "config.json")
      << R"({"id":"camera","task":"rawdenoise","attributes":{"input_sizes":[256]}})";
  for (const auto *name :
       { "model_bayer.onnx", "model_linear.onnx", "model_xtrans.onnx" })
    fs::copy_file (fs::path (DT_NETWORKS) / name, package / name);
  restore_settings settings{ .ai = { .enabled = true,
                                     .folder = paths.home / "models",
                                     .provider = "CPU" },
                             .raw = true };
  ai::install (settings.ai.folder, package);
  catalog_store store (paths.database);
  edit_events events;
  for (const auto *name : { "bayer4.crw", "mire1.cr2", "mire1-xtrans.raf" })
    {
      std::cout << name << '\n' << std::flush;
      const auto file = paths.output / name;
      fs::copy_file (fs::path (DT_CAMERA_FIXTURES) / name, file);
      const auto original = prepare_import (file);
      const auto ids = import_photos (store, events, { &original, 1 });
      const auto &metadata = original.metadata;
      save_preset (store, name, { exposure_settings{ -.75f }, { "ev" } }, {},
                   { .automatic = true,
                     .conditions = { { "make", metadata.at ("make") },
                                     { "model", metadata.at ("model") } } });
      const auto output
          = derive_images (store, capture_originals (store, ids), settings);
      const auto doc = read_document (store, output.imported.front ());
      if (cases::step<exposure_settings> (*doc.root)
              .params.as<exposure_settings> ()
              .ev
          != -.75f)
        throw std::runtime_error (
            "camera preset did not match the restored file");
      const auto restored = read_item (store, output.imported.front ());
      const auto &facts = restored.source_metadata;
      for (const auto *key : { "make", "model", "iso", "aperture", "exposure",
                               "focal_length", "lens", "width", "height" })
        if (metadata.contains (key)
            && (!facts.contains (key) || facts.at (key) != metadata.at (key)))
          throw std::runtime_error (
              std::string (key) + " changed from " + metadata.at (key) + " to "
              + (facts.contains (key) ? facts.at (key) : "absent"));
      const auto bytes = pinned_source::read (output.files.front ()).value ();
      const auto frame = decode_source (bytes);
      const bool bayer = original.defaults->input.kind == input_kind::bayer;
      if (frame.facts.kind ()
              != (bayer ? input_kind::bayer : input_kind::linear_raw)
          || facts.at ("neural_restore") != "raw-denoise"
          || !embedded_preview (bytes, frame.facts))
        throw std::runtime_error (
            "unexpected camera layout or missing thumbnail");
      std::cout << facts.at ("model") << " " << facts.at ("width") << "x"
                << facts.at ("height") << '\n';
    }
}
