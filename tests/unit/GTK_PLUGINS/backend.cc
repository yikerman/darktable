/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "codecs/ai/backend.hpp"
#include "codecs/decoders/decoder.h"
#include "core/work_queue.h"
#include "runtime/operation.h"
#include "tests/unit/support/profile.h"

#if defined(GTK_MAJOR_VERSION) || defined(GDK_MAJOR_VERSION)
#error "headless service headers must not include GTK or GDK"
#endif

#include <algorithm>
#include <fstream>
#include <link.h>
#include <stdexcept>

using namespace dt;
namespace fs = std::filesystem;

static bool
_loaded (std::string_view name)
{
  return dl_iterate_phdr (
      [] (dl_phdr_info *info, std::size_t, void *needle)
        {
          return int (std::string_view (info->dlpi_name)
                          .find (*static_cast<std::string_view *> (needle))
                      != std::string_view::npos);
        },
      &name);
}

template <class Error = std::invalid_argument>
static bool
_rejects (auto action)
{
  try
    {
      action ();
    }
  catch (const Error &)
    {
      return true;
    }
  return false;
}

int
main ()
{
  cases::profile profile;
  if (_loaded ("libgtk") || _loaded ("libonnxruntime")
      || !fs::exists ("libvelvia.so"))
    return 1;
  if (operation ("velvia").name != std::string_view ("velvia")
      || !_rejects ([] { kernel_for ("libvelvia.so"); })
      || !_rejects ([] { operation ("../../../plugins/velvia"); }))
    return 2;
  for (const auto *op : operations ())
    {
      if (&operation (op->name) != op)
        return 3;
      kernel_for (op->name);
    }
  if (_loaded ("libvelvia.so"))
    return 4;

  const auto copy = profile.home / "model.onnx";
  fs::copy_file (fs::path (DT_MODEL_ROOT) / "test-multiply/model.onnx", copy);
  const auto id = pinned_asset::read (copy)->id ();
  ai::runtime runtime;
  auto providers = runtime.providers ();
  if (!DT_TEST_AI)
    {
      if (!providers.empty () || _loaded ("libonnxruntime"))
        return 5;
      if (!_rejects<std::runtime_error> (
              [&]
                {
                  runtime.load ({ *pinned_asset::read (copy),
                                  { "CPU", "1.26", 0 },
                                  {} });
                }))
        return 6;
      return 0;
    }
  const auto cpu
      = std::ranges::find (providers, "CPU", &inference_provider::name);
  if (cpu == providers.end () || !_loaded ("libonnxruntime"))
    return 7;
  auto graph = bind_model ({ copy, id }, *cpu, providers);
  std::ofstream (copy) << "changed";
  if (!_rejects ([&] { bind_model ({ copy, id }, *cpu, providers); }))
    return 8;
  auto model = runtime.load (graph);
  if (model.inputs ().size () != 1 || model.outputs ().size () != 1
      || model.inputs ()[0].name != "x" || model.outputs ()[0].name != "y"
      || model.inputs ()[0].element != ai::type::f32
      || model.outputs ()[0].shape != std::vector<std::int64_t>{ 1, 3, 4, 4 })
    return 9;
  std::array input{ ai::tensor{ { 1, 3, 4, 4 },
                                std::vector<float> (48, -.25f) } };
  const auto output = model.run (input);
  if (output.size () != 1
      || std::get<std::vector<float>> (output[0].values)
             != std::vector<float> (48, -.5f))
    return 10;
  std::stop_source canceled;
  canceled.request_stop ();
  if (!_rejects<job_canceled> (
          [&] { model.run (input, canceled.get_token ()); }))
    return 11;
  graph.provider.runtime += "-changed";
  if (!_rejects ([&] { runtime.load (graph); }))
    return 12;
  graph.provider = *cpu;
  graph.provider.device = 100;
  if (!_rejects ([&] { runtime.load (graph); }))
    return 13;
  input[0].shape = { 1, 3, 2, 8 };
  if (!_rejects ([&] { model.run (input); }))
    return 14;

  auto variable = pinned_asset::read (fs::path (DT_MODEL_ROOT)
                                      / "test-multiply-dynamic/model.onnx")
                      .value ();
  auto dynamic = runtime.load ({ variable, *cpu, {} },
                               { .level = ai::optimization::basic });
  if (dynamic.outputs ()[0].shape[2] >= 0
      || dynamic.run (input).at (0).shape != input[0].shape)
    return 15;
  input[0] = { { 1, 3, 1, 1 }, std::vector<float>{ 0, 1, 2 } };
  if (std::get<std::vector<float>> (dynamic.run (input).at (0).values)
      != std::vector<float>{ 0, 2, 4 })
    return 16;
  auto fixed
      = runtime.load ({ variable, *cpu, {} },
                      { ai::optimization::none, { { "H", 3 }, { "W", 6 } } });
  if (fixed.inputs ()[0].shape != std::vector<std::int64_t>{ 1, 3, 3, 6 })
    return 17;
  input[0].values = std::vector<float> (2);
  if (!_rejects ([&] { dynamic.run (input); }))
    return 18;
  input[0].values = std::vector<std::int64_t> (3);
  if (!_rejects ([&] { dynamic.run (input); })
      || !_rejects ([&] { dynamic.run ({}); }))
    return 19;
  return _loaded ("libgtk") || _loaded ("libvelvia.so") ? 20 : 0;
}
