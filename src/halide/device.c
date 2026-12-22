/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "halide/device.h"
#include "common/darktable.h"

static void _free(gpointer data)
{
  dt_halide_device_t *const device = data;
  g_free(device->name);
  g_free(device);
}

static const dt_halide_device_t *_find(const GPtrArray *devices, const char *name)
{
  for(guint i = 0; i < devices->len; i++)
  {
    const dt_halide_device_t *const d = g_ptr_array_index(devices, i);
    if(!g_ascii_strcasecmp(d->name, name)) return d;
  }
  return NULL;
}

GPtrArray *dt_halide_devices_new(void)
{
  return g_ptr_array_new_with_free_func(_free);
}

void dt_halide_devices_add(GPtrArray *devices, dt_halide_device_t device)
{
  char *const name = device.name;
  device.name = g_strdup(name);
  for(int n = 2; _find(devices, device.name); n++)
  {
    g_free(device.name);
    device.name = g_strdup_printf("%s #%d", name, n);
  }
  g_free(name);
  dt_halide_device_t *const entry = g_new(dt_halide_device_t, 1);
  *entry = device;
  g_ptr_array_add(devices, entry);
}

// one GPU can be listed by several drivers, so rank the driver as well
static int _rank(const dt_halide_device_t *d)
{
  return (d->translated ? 0 : 4) + (d->discrete ? 2 : 0) + (d->generic ? 0 : 1);
}

const dt_halide_device_t *dt_halide_devices_select(const GPtrArray *devices, const char *name)
{
  const dt_halide_device_t *best = name && *name ? _find(devices, name) : NULL;
  if(best) return best;
  for(guint i = 0; i < devices->len; i++)
  {
    const dt_halide_device_t *const d = g_ptr_array_index(devices, i);
    if(!d->gpu) continue;
    const int gain = best ? _rank(d) - _rank(best) : 1;
    if(gain > 0 || (!gain && d->memory > best->memory)) best = d;
  }
  return best;
}

void dt_halide_devices_print(const GPtrArray *devices, const dt_halide_device_t *selected, const char *name)
{
  if(name && *name && !_find(devices, name))
    dt_print(DT_DEBUG_ALWAYS, "[halide] no device '%s', selecting automatically", name);
  for(guint i = 0; i < devices->len; i++)
  {
    const dt_halide_device_t *const d = g_ptr_array_index(devices, i);
    dt_print(DT_DEBUG_PIPE, "[halide] device '%s', %" G_GUINT64_FORMAT " MB%s", d->name, d->memory >> 20,
             d == selected ? ", selected" : "");
  }
}
// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on
