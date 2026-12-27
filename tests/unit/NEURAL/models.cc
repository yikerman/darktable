/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "codecs/ai/models.hpp"
#include "core/work_queue.h"
#include "tests/unit/support/profile.h"

#include <fstream>
#include <source_location>

namespace
{
using namespace dt;
namespace fs = std::filesystem;

void
_require (bool ok,
          std::source_location where = std::source_location::current ())
{
  if (!ok)
    throw std::runtime_error ("model test failed at "
                              + std::to_string (where.line ()));
}

void
_reject (auto run)
{
  try
    {
      run ();
    }
  catch (const std::exception &)
    {
      return;
    }
  throw std::runtime_error ("accepted an invalid model");
}

pinned_asset
_json (std::string_view text)
{
  return pinned_asset (
      { reinterpret_cast<const std::uint8_t *> (text.data ()), text.size () });
}
}

int
main ()
{
  cases::profile paths;
  auto root = paths.home / "models", dir = paths.home / "local";
  fs::create_directory (dir);
  auto cfg = dir / "config.json";
  const std::string config
      = R"({"id":"scale","task":"denoise","version":"1","model_card":{"license":"CC0","source":"local fixture"}})";
  std::ofstream (cfg) << config;
  fs::copy_file (DT_GRAPH, dir / "model.onnx");
  ai::preferences p{ .folder = root };
  _reject ([&] { ai::inference session (p, "denoise"); });
  _require (!fs::exists (root));
  auto m = ai::install (root, cfg);
  _require (m.source == "local fixture" && m.license == "CC0"
            && m.origin == dir);
  _require (ai::installed (root).size () == 1);
  p.enabled = true;
  _require (ai::inference_available () == bool (DT_TEST_AI));
  std::optional<ai::session> loaded;
  if (ai::inference_available ())
    {
      _reject ([] { ai::runtime invalid ("relative/path"); });
      ai::inference session (p, "denoise");
      loaded = session.open ("model");
    }
  else
    _reject ([&] { ai::inference session (p, "denoise"); });
  std::ofstream (root / "scale/model.onnx", std::ios::app) << "changed";
  _reject ([&] { ai::verify (ai::installed (root).at (0)); });
  _reject ([&] { ai::inference (p, "denoise").open ("model"); });
  if (loaded)
    {
      const ai::tensor input{ { 1, 3, 1, 1 },
                              std::vector<float>{ .125f, 1.f, -.75f } };
      auto out = loaded->run ({ &input, 1 });
      _require (std::get<std::vector<float>> (out.at (0).values)
                == std::vector{ .25f, 2.f, -1.5f });
    }
  std::ofstream (cfg) << R"({"id":"scale","task":"denoise","version":"2"})";
  auto updated = ai::install (root, dir);
  _require (updated.version == "2");
  ai::verify (updated);
  _reject ([&] { ai::remove (m); });
  std::ofstream (cfg) << R"({"id":"../other","task":"denoise"})";
  _reject ([&] { ai::install (root, dir); });
  std::stop_source cancel;
  cancel.request_stop ();
  _reject ([&] { ai::install (root, dir, cancel.get_token ()); });
  _require (ai::installed (root).at (0).version == "2");
  ai::remove (updated);
  _require (fs::is_empty (root));
  const auto zip = pinned_asset::read (DT_PACKAGE).value ();
  int calls = 0;
  auto read = [&] (const std::string &url, std::stop_token)
    {
      ++calls;
      if (url
          == "https://raw.githubusercontent.com/test/models/HEAD/"
             "releases-index.json")
        return _json (R"({"compatible_releases":{"5.7.0":"fixture"}})");
      if (url
          == "https://github.com/test/models/releases/download/fixture/"
             "versions.json")
        return _json (
            R"({"models":{"scale":{"version":"3","license":"CC0","sha256":"sha256:)"
            + ai::digest (zip.id ()) + R"("}}})");
      _require (url
                == "https://github.com/test/models/releases/download/fixture/"
                   "scale.dtmodel");
      return zip;
    };
  _reject ([&] { ai::check_updates ("test/../../bad", read); });
  _require (calls == 0);
  auto item = ai::check_updates ("test/models", read).at (0);
  _require (calls == 2 && item.license == "CC0");
  if (ai::archives_available ())
    {
      auto remote = ai::install (root, item, read);
      _require (remote.version == "3" && remote.origin == "test/models");
      ai::verify (remote);
      ai::remove (remote);
    }
  else
    _reject ([&] { ai::install (root, item, read); });
  item.digest.bytes[0] ^= 1;
  _reject ([&] { ai::install (root, item, read); });
  _require (fs::is_empty (root));

  fs::copy_file (DT_GRAPH, dir / "model_linear.onnx");
  std::ofstream (cfg) << R"({"id":"raw","task":"rawdenoise","attributes":{
    "input_sizes":[192,256],
    "model_linear":{"input_sizes":[128],"input_kind":"linear_v1","input_colorspace":"srgb_linear","output_scale":"absolute","target_mean":null},
    "model_bayer":{"wb_norm":"none","bayer_orientation":"native"},
    "model_xtrans":{"input_kind":"xtrans_v1","target_mean":"0.5","wb_norm":"daylight","input_colorspace":"camRGB"}}})";
  const auto raw = ai::install (root, dir);
  const auto linear = raw.variant ("model_linear"),
             xtrans = raw.variant ("model_xtrans"),
             bayer = raw.variant ("model_bayer");
  _require (linear.tile == 128 && !linear.match_gain && linear.target_mean == 0
            && linear.balance == ai::white_balance::as_shot
            && linear.primaries == DT_COLORSPACE_LIN_REC709);
  _require (xtrans.tile == 192 && xtrans.match_gain
            && xtrans.target_mean == .5f
            && xtrans.balance == ai::white_balance::daylight
            && xtrans.primaries == DT_COLORSPACE_NONE);
  _require (!bayer.force_rggb && !bayer.mirror_cropped
            && bayer.balance == ai::white_balance::none);
  std::ofstream (cfg)
      << R"({"id":"raw","task":"rawdenoise","attributes":{"model_linear":{"input_kind":"xtrans_v1"}}})";
  _reject ([&] { ai::install (root, dir); });
  std::ofstream (cfg)
      << R"({"id":"raw","task":"rawdenoise","attributes":{"model_xtrans":{"input_kind":"linear_v1"}}})";
  _reject ([&] { ai::install (root, dir); });
  std::ofstream (cfg) << R"({"id":"raw","task":"rawdenoise","attributes":{}})";
  _reject ([&] { ai::install (root, dir).variant ("model_linear"); });
}
