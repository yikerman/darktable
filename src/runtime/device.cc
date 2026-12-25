/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "runtime/device.h"

#include <HalideRuntimeOpenCL.h>
#include <HalideRuntimeVulkan.h>

#include <stdexcept>

// the default AOT handler aborts before the caller can act on the return code
extern "C" void
halide_error (void *context, const char *message)
{
  halide_print (context, message);
}

namespace dt
{
static const halide_device_interface_t *
_interface (backend target)
{
  switch (target)
    {
    case backend::cpu:
      return nullptr;
#ifdef DT_DEVICE_OPENCL
    case backend::opencl:
      return halide_opencl_device_interface ();
#endif
#ifdef DT_DEVICE_VULKAN
    case backend::vulkan:
      return halide_vulkan_device_interface ();
#endif
    default:
      return nullptr;
    }
}

bool
backend_built (backend target)
{
  return target == backend::cpu || _interface (target);
}

device_chain::device_chain (device_stats &stats, memory_budget budget,
                            std::stop_token stop)
    : stats (stats), budget (std::move (budget)), stop (stop),
      interface (_interface (stats.target))
{
  if (!interface && target () != backend::cpu)
    throw std::invalid_argument ("backend not built");
}

void
device_chain::check (int status) const
{
  if (!status)
    return;
  if (interface)
    switch (status)
      {
      case halide_error_code_copy_to_host_failed:
      case halide_error_code_copy_to_device_failed:
      case halide_error_code_device_malloc_failed:
      case halide_error_code_device_sync_failed:
      case halide_error_code_device_free_failed:
      case halide_error_code_device_run_failed:
      case halide_error_code_gpu_device_error:
      case halide_error_code_device_buffer_copy_failed:
        throw failure{ status };
      }
  throw std::runtime_error ("Halide call failed with status "
                            + std::to_string (status));
}

halide_buffer_t *
device_chain::lookup (halide_buffer_t *image, bool output)
{
  auto it = buffers.find (image);
  if (it == buffers.end ())
    {
      if (output)
        throw std::invalid_argument ("cannot overwrite an external input");
      return nullptr;
    }
  auto &entry = it->second;
  if (output != (entry.use == binding::state::empty))
    throw std::invalid_argument ("invalid kernel buffer lifetime");
  if (output)
    entry.use = binding::state::written;
  else if (interface && entry.view.host_dirty ())
    upload (entry.view);
  return &entry.view;
}

void
device_chain::upload (halide_buffer_t &view)
{
  check (halide_copy_to_device (nullptr, &view, interface));
  stats.uploaded += view.number_of_elements () * view.type.bytes ();
}

halide_buffer_t *
device_chain::bind (halide_buffer_t *image, std::shared_ptr<void> owner,
                    bool output)
{
  if (image->device_dirty ())
    throw std::invalid_argument ("device input requires a valid host copy");
  const auto use = output ? binding::state::empty : binding::state::external;
  auto &entry
      = buffers.emplace (image, binding{ std::move (owner), {}, *image, use })
            .first->second;
  auto &view = entry.view;
  view.device = 0;
  view.device_interface = nullptr;
  view.set_host_dirty (!output);
  if (interface)
    {
      entry.memory = budget.reserve (view.size_in_bytes (), stop);
      if (!output)
        upload (view);
    }
  return &view;
}

void
device_chain::reuse (halide_buffer_t *image)
{
  const auto it = buffers.find (image);
  if (it == buffers.end () || it->second.use == binding::state::external)
    throw std::invalid_argument ("cannot overwrite an external input");
  it->second.use = binding::state::empty;
}

void
device_chain::release (halide_buffer_t *image)
{
  const auto it = buffers.find (image);
  if (it == buffers.end () || it->second.use == binding::state::external)
    throw std::invalid_argument ("buffer must be owned by this attempt");
  // submitted kernels can still use it
  check (synchronize ());
  if (it->second.view.device)
    halide_device_free (nullptr, &it->second.view);
  buffers.erase (it);
}

void
device_chain::read_host (halide_buffer_t *input)
{
  check_canceled (stop);
  if (!input->host || input->device_dirty ())
    throw std::invalid_argument ("unavailable host input");
  const auto it = buffers.find (input);
  if (it == buffers.end ())
    return;
  if (it->second.use == binding::state::empty)
    throw std::invalid_argument ("unwritten host input");
  if (it->second.view.device_dirty ())
    finish (input);
}

int
device_chain::synchronize ()
{
  if (!std::exchange (pending, false))
    return 0;
  return halide_device_sync_global (nullptr, interface)
             ? halide_error_code_device_sync_failed
             : 0;
}

void
device_chain::finish (halide_buffer_t *result)
{
  check (synchronize ());
  check_canceled (stop);
  auto it = buffers.find (result);
  if (it == buffers.end () || it->second.use != binding::state::written)
    throw std::invalid_argument ("result must be owned by this attempt");
  auto &view = it->second.view;
  if (view.device_dirty ())
    {
      check (halide_copy_to_host (nullptr, &view));
      stats.downloaded += view.number_of_elements () * view.type.bytes ();
    }
  result->set_host_dirty ();
  check_canceled (stop);
}

device_chain::~device_chain ()
{
  // an exception or cancellation can occur between submissions
  synchronize ();
  for (auto &[id, entry] : buffers)
    if (entry.view.device)
      halide_device_free (nullptr, &entry.view);
}
}
