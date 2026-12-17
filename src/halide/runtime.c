/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "common/darktable.h"
#include "develop/pixelpipe.h"
#include "halide/kernels.h"

#include <HalideRuntimeCuda.h>
#include <HalideRuntimeOpenCL.h>

// HalideRuntimeVulkan.h uses C++ default arguments even in its C interface
extern const struct halide_device_interface_t *halide_vulkan_device_interface(void);

// the default AOT error handler aborts the process. Let the pipe discard the attempt
static void _error(void *context, const char *message)
{
  dt_print(DT_DEBUG_ALWAYS, "[halide] %s", message);
}

#define KERNEL(op, target) .op = dt_hl_##op##_##target,
#define BACKEND(target, api) { #target, api, DT_HALIDE_KERNELS(KERNEL, target) }
static const dt_halide_backend_t _backends[] = {
  BACKEND(cpu, NULL),
  BACKEND(opencl, halide_opencl_device_interface),
  BACKEND(cuda, halide_cuda_device_interface),
  BACKEND(vulkan, halide_vulkan_device_interface)
};
#undef BACKEND
#undef KERNEL

const dt_halide_backend_t *dt_halide_backend(const char *name)
{
  static gsize initialized;
  if(g_once_init_enter(&initialized))
  {
    halide_set_error_handler(_error);
    halide_set_num_threads(dt_get_num_threads());
    g_once_init_leave(&initialized, 1);
  }
  if(!name || !*name) return &_backends[0];
  for(size_t i = 0; i < G_N_ELEMENTS(_backends); i++)
    if(!strcmp(name, _backends[i].name)) return &_backends[i];
  dt_print(DT_DEBUG_ALWAYS, "[halide] unknown target '%s'", name);
  return NULL;
}

void dt_halide_cleanup(void)
{
  // release shared contexts after all pipes finish, while the drivers are still loaded
  for(size_t i = 0; i < G_N_ELEMENTS(_backends); i++)
    if(_backends[i].device) halide_device_release(NULL, _backends[i].device());
  halide_shutdown_thread_pool();
}

const char *dt_halide_name(const dt_halide_backend_t *backend)
{
  return backend->name;
}

gboolean dt_halide_on_device(const dt_halide_backend_t *backend)
{
  return backend->device != NULL;
}

void dt_halide_bind_channels(dt_halide_buffer_t *image, const dt_iop_roi_t *roi,
                             void *host, int channels)
{
  *image = (dt_halide_buffer_t){
    .buffer = { .host = host, .type = { .code = halide_type_float, .bits = 32 },
                .dimensions = 3, .dim = image->shape },
    .shape = { { roi->x, roi->width, channels, 0 }, { roi->y, roi->height, channels * roi->width, 0 },
               { 0, channels, 1, 0 } }
  };
}

void dt_halide_bind(dt_halide_buffer_t *image, const dt_iop_roi_t *roi, void *host)
{
  dt_halide_bind_channels(image, roi, host, 4);
}

void dt_halide_bind_image(dt_halide_buffer_t *image, const dt_iop_roi_t *roi, void *host,
                          const dt_iop_buffer_dsc_t *format)
{
  dt_halide_bind_channels(image, roi, host, format->channels);
  if(format->datatype == TYPE_UINT16)
    image->buffer.type = (struct halide_type_t){ .code = halide_type_uint, .bits = 16 };
}

void dt_halide_free(dt_halide_buffer_t *image)
{
  if(!image) return;
  halide_device_free(NULL, &image->buffer);
  dt_free_align(image->storage);
  g_free(image);
}

dt_halide_buffer_t *dt_halide_wrap(const dt_iop_roi_t *roi, void *host,
                                   const dt_iop_buffer_dsc_t *format)
{
  dt_halide_buffer_t *const image = g_new(dt_halide_buffer_t, 1);
  dt_halide_bind_image(image, roi, host, format);
  image->buffer.flags = halide_buffer_flag_host_dirty;
  return image;
}

dt_halide_buffer_t *dt_halide_table(const float *values, int length)
{
  // the piece owns the coefficients, the call owns any device copy
  dt_halide_buffer_t *const table = g_new(dt_halide_buffer_t, 1);
  *table = (dt_halide_buffer_t){
    .buffer = { .host = (uint8_t *)values, .type = { .code = halide_type_float, .bits = 32 },
                .dimensions = 1, .dim = table->shape, .flags = halide_buffer_flag_host_dirty },
    .shape = { { 0, length, 1, 0 } }
  };
  return table;
}

dt_halide_buffer_t *dt_halide_alloc_channels(const dt_halide_backend_t *backend,
                                             const dt_iop_roi_t *roi, const int channels)
{
  dt_halide_buffer_t *const image = g_new(dt_halide_buffer_t, 1);
  dt_halide_bind_channels(image, roi, NULL, channels);
  // a buffer without host or device storage is a bounds query in the AOT ABI
  if(dt_halide_on_device(backend))
  {
    if(!halide_device_malloc(NULL, &image->buffer, backend->device())) return image;
  }
  else
  {
    image->storage = dt_alloc_align_float((size_t)roi->width * roi->height * channels);
    image->buffer.host = (uint8_t *)image->storage;
    if(image->storage) return image;
  }
  g_free(image);
  return NULL;
}

dt_halide_buffer_t *dt_halide_alloc(const dt_halide_backend_t *backend, const dt_iop_roi_t *roi)
{
  return dt_halide_alloc_channels(backend, roi, 4);
}

int dt_halide_download(const dt_halide_buffer_t *image, void *host)
{
  halide_buffer_t view = image->buffer;
  view.host = host;
  return halide_copy_to_host(NULL, &view);
}
// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on
