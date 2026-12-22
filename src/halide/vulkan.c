/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "halide/device.h"
#include "common/darktable.h"
#include <HalideRuntime.h>

// Halide takes the first GPU, or else the first device of any kind, and has no
// override for one device. Show it only the selected one: its Vulkan runtime
// resolves every entry point through a public hook

// Halide loads the Vulkan library and exports this lookup from the AOT runtime
extern void *halide_vulkan_get_symbol(void *user_context, const char *name);

// the few entry points, constants and layouts of the Vulkan 1.0 ABI used here
typedef void (DT_HALIDE_API *_function_t)(void);
typedef _function_t (DT_HALIDE_API *_get_proc_t)(void *, const char *);
typedef int32_t (DT_HALIDE_API *_create_instance_t)(const void *, const void *, void **);
typedef void (DT_HALIDE_API *_destroy_instance_t)(void *, const void *);
typedef int32_t (DT_HALIDE_API *_enumerate_t)(void *, uint32_t *, void **);
typedef void (DT_HALIDE_API *_get_properties_t)(void *, void *);

enum
{
  VK_SUCCESS = 0,
  VK_INCOMPLETE = 5,
  VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO = 1,
  VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU = 1,
  VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU = 2,
  VK_MEMORY_HEAP_DEVICE_LOCAL_BIT = 1,
};

typedef struct _instance_info_t
{
  uint32_t type;
  const void *next;
  uint32_t flags;
  const void *application;
  uint32_t layer_count;
  const char *const *layers;
  uint32_t extension_count;
  const char *const *extensions;
} _instance_info_t;

typedef struct _properties_t
{
  uint32_t api_version, driver_version, vendor, device, type;
  char name[256];
  uint64_t rest[128]; // more than the limits and features that follow
} _properties_t;

typedef struct _memory_t
{
  uint32_t type_count, types[32][2], heap_count;
  struct { uint64_t size; uint32_t flags; } heaps[16];
} _memory_t;

// written once at startup
static char *_selected;
static halide_get_library_symbol_t _symbol_default;
// the loader's own entry point behind the hook, the same at every lookup
static _get_proc_t _get_proc;

static GPtrArray *_list(_get_proc_t get_proc, void *instance)
{
  GPtrArray *const list = dt_halide_devices_new();
  const _enumerate_t enumerate = (_enumerate_t)get_proc(instance, "vkEnumeratePhysicalDevices");
  const _get_properties_t get_properties = (_get_properties_t)get_proc(instance, "vkGetPhysicalDeviceProperties");
  const _get_properties_t get_memory = (_get_properties_t)get_proc(instance, "vkGetPhysicalDeviceMemoryProperties");
  uint32_t count = 0;
  if(enumerate(instance, &count, NULL) != VK_SUCCESS || !count) return list;
  void **const ids = g_new0(void *, count);
  const int32_t err = enumerate(instance, &count, ids);
  if(err != VK_SUCCESS && err != VK_INCOMPLETE) count = 0;

  for(uint32_t i = 0; i < count; i++)
  {
    _properties_t p = { 0 };
    get_properties(ids[i], &p);
    _memory_t m = { 0 };
    get_memory(ids[i], &m);
    uint64_t memory = 0;
    for(uint32_t k = 0; k < m.heap_count; k++)
      if(m.heaps[k].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT) memory = MAX(memory, m.heaps[k].size);
    const gboolean discrete = p.type == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU;
    dt_halide_devices_add(
      list, (dt_halide_device_t){ .name = g_strdup(p.name),
                                  .id = ids[i],
                                  .gpu = discrete || p.type == VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU,
                                  .translated = g_str_has_prefix(p.name, "Microsoft Direct3D12"),
                                  .discrete = discrete,
                                  .memory = memory });
  }
  g_free(ids);
  return list;
}

// device handles belong to one instance, so find the selected name in Halide's
static int32_t DT_HALIDE_API _enumerate_selected(void *instance, uint32_t *count, void **ids)
{
  GPtrArray *const list = _list(_get_proc, instance);
  const dt_halide_device_t *const device = dt_halide_devices_select(list, _selected);
  if(!device)
    *count = 0;
  else if(!ids)
    *count = 1;
  else if(*count)
  {
    ids[0] = device->id;
    *count = 1;
  }
  g_ptr_array_free(list, TRUE);
  return VK_SUCCESS;
}

static _function_t DT_HALIDE_API _get_proc_selected(void *instance, const char *name)
{
  return strcmp(name, "vkEnumeratePhysicalDevices") ? _get_proc(instance, name)
                                                    : (_function_t)_enumerate_selected;
}

static void *_symbol(void *library, const char *name)
{
  void *const symbol = _symbol_default(library, name);
  if(!symbol || strcmp(name, "vkGetInstanceProcAddr")) return symbol;
  _get_proc = (_get_proc_t)symbol;
  return (void *)_get_proc_selected;
}

GPtrArray *dt_halide_vulkan_devices(void)
{
  _get_proc_t get_proc = (_get_proc_t)halide_vulkan_get_symbol(NULL, "vkGetInstanceProcAddr");
  // bypass the hook to list every device once one is in use
  if(get_proc == _get_proc_selected) get_proc = _get_proc;
  const _create_instance_t create_instance = (_create_instance_t)halide_vulkan_get_symbol(NULL, "vkCreateInstance");
  const _instance_info_t info = { .type = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO };
  void *instance = NULL;
  if(!get_proc || !create_instance || create_instance(&info, NULL, &instance) != VK_SUCCESS)
    return dt_halide_devices_new();

  GPtrArray *const list = _list(get_proc, instance);
  ((_destroy_instance_t)get_proc(instance, "vkDestroyInstance"))(instance, NULL);
  return list;
}

void dt_halide_vulkan_use(const dt_halide_device_t *device)
{
  _selected = g_strdup(device->name);
  _symbol_default = halide_set_custom_get_library_symbol(_symbol);
}
// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on
