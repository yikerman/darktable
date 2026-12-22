/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include <glib.h>

G_BEGIN_DECLS

// the graphics APIs use this convention on Windows
#ifdef _WIN32
#define DT_HALIDE_API __stdcall
#else
#define DT_HALIDE_API
#endif

typedef struct dt_halide_device_t
{
  char *name; // unique within its list
  void *platform, *id;
  gboolean gpu;        // only GPUs are selected automatically
  gboolean translated; // implemented on top of another graphics API
  gboolean discrete;
  gboolean generic;    // the vendor can have a driver of its own
  guint64 memory;
} dt_halide_device_t;

GPtrArray *dt_halide_devices_new(void);
/** take ownership of the device name and number repeated ones */
void dt_halide_devices_add(GPtrArray *devices, dt_halide_device_t device);
/** find a listed name, or the preferred GPU if name is empty or not listed.
 * returns NULL if there is no GPU */
const dt_halide_device_t *dt_halide_devices_select(const GPtrArray *devices, const char *name);
void dt_halide_devices_print(const GPtrArray *devices, const dt_halide_device_t *selected, const char *name);

// list the devices of one API
GPtrArray *dt_halide_opencl_devices(void);
GPtrArray *dt_halide_vulkan_devices(void);
// bind the device for the whole process, before its first render
void dt_halide_opencl_use(const dt_halide_device_t *device);
void dt_halide_vulkan_use(const dt_halide_device_t *device);
/** release the context after Halide has dropped its programs */
void dt_halide_opencl_cleanup(void);

G_END_DECLS
// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on
