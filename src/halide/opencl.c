/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "halide/device.h"
#include "common/darktable.h"
#include <HalideRuntimeOpenCL.h>

// Halide only searches the first platform and compares compute units, whose size
// differs between vendors. Its name and index overrides cannot tell apart platforms
// with overlapping names, so supply the context of the exact device instead

// Halide loads the OpenCL library and exports this lookup from the AOT runtime
extern void *halide_opencl_get_symbol(void *user_context, const char *name);

// the few entry points and constants of the OpenCL 1.2 ABI used here
typedef int32_t (DT_HALIDE_API *_get_platforms_t)(uint32_t, void **, uint32_t *);
typedef int32_t (DT_HALIDE_API *_get_devices_t)(void *, uint64_t, uint32_t, void **, uint32_t *);
typedef int32_t (DT_HALIDE_API *_get_info_t)(void *, uint32_t, size_t, void *, size_t *);
typedef void *(DT_HALIDE_API *_create_context_t)(const intptr_t *, uint32_t, void *const *, void *, void *, int32_t *);
typedef void *(DT_HALIDE_API *_create_queue_t)(void *, void *, uint64_t, int32_t *);
typedef int32_t (DT_HALIDE_API *_release_t)(void *);

enum
{
  CL_PLATFORM_NAME = 0x0902,
  CL_PLATFORM_VENDOR = 0x0903,
  CL_DEVICE_TYPE = 0x1000,
  CL_DEVICE_GLOBAL_MEM_SIZE = 0x101F,
  CL_DEVICE_AVAILABLE = 0x1027,
  CL_DEVICE_COMPILER_AVAILABLE = 0x1028,
  CL_DEVICE_NAME = 0x102B,
  CL_DEVICE_HOST_UNIFIED_MEMORY = 0x1035,
  CL_CONTEXT_PLATFORM = 0x1084,
};
static const uint64_t CL_DEVICE_TYPE_GPU = 1 << 2;
static const uint64_t CL_DEVICE_TYPE_ALL = 0xFFFFFFFF;

// written once at startup
static void *_platform, *_device;
static halide_acquire_cl_context_t _acquire_default;
// guarded by Halide's context lock
static void *_context, *_queue;

static void *_symbol(const char *name)
{
  return halide_opencl_get_symbol(NULL, name);
}

static char *_info_string(_get_info_t info, void *object, const uint32_t param)
{
  char text[256] = "";
  if(info(object, param, sizeof(text) - 1, text, NULL)) return g_strdup("unknown");
  return g_strdup(g_strstrip(text));
}

static uint32_t _info_bool(_get_info_t info, void *device, const uint32_t param)
{
  uint32_t value = 0;
  return info(device, param, sizeof(value), &value, NULL) ? 0 : value;
}

static uint64_t _info_long(_get_info_t info, void *device, const uint32_t param)
{
  uint64_t value = 0;
  return info(device, param, sizeof(value), &value, NULL) ? 0 : value;
}

static void _add_devices(GPtrArray *list, void *platform)
{
  const _get_devices_t get_devices = _symbol("clGetDeviceIDs");
  const _get_info_t platform_info = _symbol("clGetPlatformInfo");
  const _get_info_t device_info = _symbol("clGetDeviceInfo");
  uint32_t count = 0;
  if(!get_devices || !platform_info || !device_info
     || get_devices(platform, CL_DEVICE_TYPE_ALL, 0, NULL, &count) || !count)
    return;
  void **const ids = g_new0(void *, count);
  if(get_devices(platform, CL_DEVICE_TYPE_ALL, count, ids, NULL)) count = 0;

  char *const platform_name = _info_string(platform_info, platform, CL_PLATFORM_NAME);
  char *const vendor = _info_string(platform_info, platform, CL_PLATFORM_VENDOR);
  for(uint32_t i = 0; i < count; i++)
  {
    if(!_info_bool(device_info, ids[i], CL_DEVICE_AVAILABLE)
       || !_info_bool(device_info, ids[i], CL_DEVICE_COMPILER_AVAILABLE))
      continue;
    char *const device_name = _info_string(device_info, ids[i], CL_DEVICE_NAME);
    dt_halide_devices_add(
      list, (dt_halide_device_t){ .name = g_strdup_printf("%s/%s", platform_name, device_name),
                                  .platform = platform,
                                  .id = ids[i],
                                  .gpu = (_info_long(device_info, ids[i], CL_DEVICE_TYPE) & CL_DEVICE_TYPE_GPU) != 0,
                                  .translated = !strcmp(platform_name, "OpenCLOn12"),
                                  .discrete = !_info_bool(device_info, ids[i], CL_DEVICE_HOST_UNIFIED_MEMORY),
                                  .generic = g_str_has_prefix(vendor, "Mesa"),
                                  .memory = _info_long(device_info, ids[i], CL_DEVICE_GLOBAL_MEM_SIZE) });
    g_free(device_name);
  }
  g_free(vendor);
  g_free(platform_name);
  g_free(ids);
}

static void _create_context(void)
{
  const _create_context_t create_context = _symbol("clCreateContext");
  const _create_queue_t create_queue = _symbol("clCreateCommandQueue");
  const intptr_t properties[] = { CL_CONTEXT_PLATFORM, (intptr_t)_platform, 0 };
  int32_t err = 0;
  _context = create_context(properties, 1, &_device, NULL, NULL, &err);
  if(_context) _queue = create_queue(_context, _device, 0, &err);
  if(_queue) return;
  dt_print(DT_DEBUG_ALWAYS, "[halide] can't create the OpenCL context (error %d)", err);
  dt_halide_opencl_cleanup();
}

// Halide's own handler takes the lock. Its release, which stays in place, runs
// even after an error here, so report a failure as an empty context
static int _acquire(void *user_context, void **context, void **queue, bool create)
{
  const int err = _acquire_default(user_context, context, queue, false);
  if(err) return err;
  if(!_context && create) _create_context();
  *context = _context;
  *queue = _queue;
  return 0;
}

GPtrArray *dt_halide_opencl_devices(void)
{
  GPtrArray *const list = dt_halide_devices_new();
  const _get_platforms_t get_platforms = _symbol("clGetPlatformIDs");
  uint32_t count = 0;
  if(get_platforms && !get_platforms(0, NULL, &count) && count)
  {
    void **const platforms = g_new0(void *, count);
    if(!get_platforms(count, platforms, NULL))
      for(uint32_t i = 0; i < count; i++) _add_devices(list, platforms[i]);
    g_free(platforms);
  }
  return list;
}

void dt_halide_opencl_use(const dt_halide_device_t *device)
{
  _platform = device->platform;
  _device = device->id;
  _acquire_default = halide_set_acquire_cl_context(_acquire);
}

void dt_halide_opencl_cleanup(void)
{
  if(_queue) ((_release_t)_symbol("clReleaseCommandQueue"))(_queue);
  if(_context) ((_release_t)_symbol("clReleaseContext"))(_context);
  _queue = _context = NULL;
}
// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on
