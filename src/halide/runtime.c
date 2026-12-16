/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "common/darktable.h"
#include "develop/pixelpipe.h"
#include "halide/kernels.h"

#include <HalideRuntime.h>
#include <HalideRuntimeCuda.h>
#include <HalideRuntimeOpenCL.h>

// HalideRuntimeVulkan.h uses C++ default arguments even in its C interface
extern const struct halide_device_interface_t *halide_vulkan_device_interface(void);

struct dt_halide_buffer_t
{
  halide_buffer_t buffer;
  halide_dimension_t shape[3];
};

// the default AOT error handler aborts the process. Let the pipe discard the attempt
static void _error(void *context, const char *message)
{
  dt_print(DT_DEBUG_ALWAYS, "[halide] %s", message);
}

const dt_halide_backend_t *dt_halide_backend(const char *name)
{
#define KERNEL(op, target) .op = dt_hl_##op##_##target,
#define BACKEND(target, api) { #target, api, DT_HALIDE_KERNELS(KERNEL, target) }
  static const dt_halide_backend_t backends[] = {
    BACKEND(cpu, NULL),
    BACKEND(opencl, halide_opencl_device_interface),
    BACKEND(cuda, halide_cuda_device_interface),
    BACKEND(vulkan, halide_vulkan_device_interface)
  };
#undef BACKEND
#undef KERNEL
  static gsize initialized;
  if(g_once_init_enter(&initialized))
  {
    halide_set_error_handler(_error);
    halide_set_num_threads(dt_get_num_threads());
    g_once_init_leave(&initialized, 1);
  }
  if(!name || !*name) return &backends[0];
  for(size_t i = 0; i < G_N_ELEMENTS(backends); i++)
    if(!strcmp(name, backends[i].name)) return &backends[i];
  dt_print(DT_DEBUG_ALWAYS, "[halide] unknown target '%s'", name);
  return NULL;
}

const char *dt_halide_name(const dt_halide_backend_t *backend)
{
  return backend->name;
}

gboolean dt_halide_on_device(const dt_halide_backend_t *backend)
{
  return backend->device != NULL;
}

static void _bind(dt_halide_buffer_t *image, const dt_iop_roi_t *roi, void *host)
{
  *image = (dt_halide_buffer_t){
    .buffer = { .host = host, .type = { .code = halide_type_float, .bits = 32 },
                .dimensions = 3, .dim = image->shape },
    .shape = { { roi->x, roi->width, 4, 0 }, { roi->y, roi->height, 4 * roi->width, 0 }, { 0, 4, 1, 0 } }
  };
}

void dt_halide_free(dt_halide_buffer_t *image)
{
  if(!image) return;
  halide_device_free(NULL, &image->buffer);
  g_free(image);
}

void dt_halide_process_cpu(dt_dev_pixelpipe_iop_t *piece, const void *input, void *output,
                           const dt_iop_roi_t *in, const dt_iop_roi_t *out)
{
  dt_halide_buffer_t src, dst;
  _bind(&src, in, (void *)input);
  _bind(&dst, out, output);
  const dt_halide_call_t call = { dt_halide_backend(NULL), &src.buffer, &dst.buffer };
  piece->process_failed = piece->process_halide(piece, &call) != 0;
}

int dt_halide_download(const dt_halide_buffer_t *image, void *host)
{
  halide_buffer_t view = image->buffer;
  view.host = host;
  return halide_copy_to_host(NULL, &view);
}

int dt_halide_run(const dt_dev_pixelpipe_iop_t *piece, dt_halide_buffer_t *resident,
                  const void *input, void *output, dt_halide_buffer_t **result)
{
  const dt_halide_backend_t *const backend = piece->pipe->halide;
  dt_halide_buffer_t src, dst;
  if(!resident)
  {
    _bind(&src, &piece->processed_roi_in, (void *)input);
    src.buffer.flags = halide_buffer_flag_host_dirty;
    resident = &src;
  }

  dt_halide_buffer_t *const out = output ? &dst : g_new(dt_halide_buffer_t, 1);
  _bind(out, &piece->processed_roi_out, output);
  // a buffer without host or device storage is a bounds query in the AOT ABI
  if(!output)
  {
    const int err = halide_device_malloc(NULL, &out->buffer, backend->device());
    if(err)
    {
      g_free(out);
      return err;
    }
  }
  const dt_halide_call_t call = { backend, &resident->buffer, &out->buffer };
  int err = piece->process_halide(piece, &call);
  if(!err && output) err = halide_copy_to_host(NULL, &out->buffer);
  if(resident == &src && src.buffer.device) halide_device_free(NULL, &src.buffer);
  if(output)
  {
    if(out->buffer.device) halide_device_free(NULL, &out->buffer);
  }
  else if(err)
    dt_halide_free(out);
  else
    *result = out;
  return err;
}
// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on
