/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "codecs/ai/models.hpp"
#include "runtime/hdr_alignment.h"
#include "ui/gui/settings.hpp"

#include <glib/gi18n.h>

namespace dt
{
namespace neural
{
inline const setting<bool> enabled{ "plugins/ai", "enabled",
                                    N_ ("enable AI features") };
inline const setting<std::string> models{
  "plugins/ai", "models_path",      N_ ("custom AI models folder"), {}, {}, {},
  {},           file_choice::folder
};
inline const setting<std::string> library{
  "plugins/ai",
  "ort_library_path",
  N_ ("custom ONNX Runtime library path"),
  {},
  {},
  {},
  {},
  file_choice::open
};
inline const setting<std::string> provider{ "plugins/ai", "provider",
                                            N_ ("AI execution provider"),
                                            "auto" };
inline const setting<int> cuda{
  "plugins/ai", "cuda_device_id", N_ ("CUDA GPU device index"), 0, 0, 15
};
inline const setting<int> migraphx{ "plugins/ai",
                                    "migraphx_device_id",
                                    N_ ("MIGraphX/ROCm GPU device index"),
                                    0,
                                    0,
                                    15 };
inline const setting<int> dml{
  "plugins/ai", "dml_device_id", N_ ("DirectML GPU device index"), 0, 0, 15
};

inline ai::preferences
preferences (const settings_store &store)
{
  ai::preferences result{ store.get (enabled), store.get (models),
                          store.get (library), store.get (provider),
                          store.get (cuda),    store.get (migraphx),
                          store.get (dml) };
  if (result.folder.empty ())
    result.folder
        = std::filesystem::path (g_get_user_data_dir ()) / "darktable/models";
  for (auto task : { "denoise", "upscale", "rawdenoise", "mask" })
    result.active[task] = store.text ("plugins/ai/active", task);
  return result;
}

void apply (desk &owner);
hdr_settings alignment (const settings_store &store);
}
}
