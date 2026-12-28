/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "runtime/device.h"

#include <HalideRuntimeOpenCL.h>
#include <HalideRuntimeVulkan.h>

#include <algorithm>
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

// register AOT cleanup after lazy driver loading, so release runs after
// the last pipeline (HalideRuntime.h:979) and before driver teardown
static void
_device_used (backend target, const halide_device_interface_t *interface)
{
  struct context
  {
    const halide_device_interface_t *api;
    ~context () { halide_device_release (nullptr, api); }
  };
  switch (target)
    {
    case backend::cpu:
      return;
    case backend::opencl:
      {
        static const context opencl{ interface };
        return;
      }
    case backend::vulkan:
      {
        static const context vulkan{ interface };
        return;
      }
    }
}

void
device_chain::upload (halide_buffer_t &view)
{
  const int status = halide_copy_to_device (nullptr, &view, interface);
  _device_used (target (), interface);
  check (status);
  stats.uploaded += view.number_of_elements () * view.type.bytes ();
}

halide_buffer_t *
device_chain::bind (halide_buffer_t *image, std::weak_ptr<const void> host,
                    bool output)
{
  if (image->device_dirty ())
    throw std::invalid_argument ("device input requires a valid host copy");
  const auto use = output ? binding::state::empty : binding::state::external;
  auto &entry
      = buffers.emplace (image, binding{ std::move (host), {}, *image, use })
            .first->second;
  auto &view = entry.view;
  view.device = 0;
  view.device_interface = nullptr;
  view.set_host_dirty (!output);
  if (interface)
    {
      entry.memory = with_room (
          [&] { return budget.reserve (view.size_in_bytes (), stop); });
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

bool
device_chain::reclaim ()
{
  const auto gone = [] (const auto &item)
    { return item.second.host.expired () && item.second.memory; };
  if (std::ranges::none_of (buffers, gone))
    return false;
  // submitted kernels can still use it
  check (synchronize ());
  std::erase_if (buffers,
                 [&] (auto &item)
                   {
                     if (!gone (item))
                       return false;
                     if (item.second.view.device)
                       halide_device_free (nullptr, &item.second.view);
                     return true;
                   });
  return true;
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

// waits for the kernels of all chains. Halide 23 (6e4f6288) has one queue for
// each device API and ignores the buffer of halide_device_sync(), see
// src/runtime/opencl.cpp:848. halide_vulkan_run() waits after every kernel
int
device_chain::synchronize ()
{
  if (!std::exchange (pending, false))
    return 0;
  const int status = halide_device_sync_global (nullptr, interface);
  _device_used (target (), interface);
  return status ? halide_error_code_device_sync_failed : 0;
}

void
device_chain::finish (halide_buffer_t *result)
{
  check (synchronize ());
  check_canceled (stop);
  auto it = buffers.find (result);
  // what the attempt got from outside is on the host already
  if (it == buffers.end () || it->second.use == binding::state::external)
    return;
  if (it->second.use != binding::state::written)
    throw std::invalid_argument ("unwritten result");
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
