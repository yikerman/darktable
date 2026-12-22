/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include <glib.h>

G_BEGIN_DECLS

struct dt_iop_roi_t;
struct dt_iop_buffer_dsc_t;
typedef struct dt_halide_backend_t dt_halide_backend_t;
typedef struct dt_halide_buffer_t dt_halide_buffer_t;
typedef struct dt_halide_call_t dt_halide_call_t;

// small generated arrays follow the ordered arguments of one operation
typedef struct dt_halide_arguments_t
{
  GPtrArray *values;
  guint used;
} dt_halide_arguments_t;

const dt_halide_backend_t *dt_halide_backend(const char *name);
/** choose the backend and its device at startup, or the CPU if it is unavailable */
const dt_halide_backend_t *dt_halide_init(const char *name);
/** the devices `gpu_device' can name for a backend, NULL if it offers no choice */
GPtrArray *dt_halide_device_names(const char *backend);
gboolean dt_halide_render_begin(const dt_halide_backend_t *backend, gboolean exporting);
void dt_halide_render_end(gboolean exported);
void dt_halide_release_unused(void);
void dt_halide_cleanup(void);
const char *dt_halide_name(const dt_halide_backend_t *backend);
gboolean dt_halide_on_device(const dt_halide_backend_t *backend);
void dt_halide_bind_channels(dt_halide_buffer_t *image, const struct dt_iop_roi_t *roi,
                             void *host, int channels);
void dt_halide_bind(dt_halide_buffer_t *image, const struct dt_iop_roi_t *roi, void *host);
void dt_halide_bind_image(dt_halide_buffer_t *image, const struct dt_iop_roi_t *roi, void *host,
                          const struct dt_iop_buffer_dsc_t *format);
dt_halide_buffer_t *dt_halide_wrap(const struct dt_iop_roi_t *roi, void *host,
                                   const struct dt_iop_buffer_dsc_t *format);
dt_halide_buffer_t *dt_halide_table(const float *values, int length);
// an owner can lend immutable tables until it clears its bindings
dt_halide_buffer_t *dt_halide_bind_table(GSList **bindings, const float *values, int length);
void dt_halide_clear_tables(GSList **bindings);
dt_halide_buffer_t *dt_halide_coefficients(const dt_halide_call_t *call, const float *values, int length);
// discard the device copy of an immutable host input
void dt_halide_release_device(dt_halide_buffer_t *input);
dt_halide_buffer_t *dt_halide_alloc_image(const dt_halide_backend_t *backend, const struct dt_iop_roi_t *roi,
                                         const struct dt_iop_buffer_dsc_t *format);
dt_halide_buffer_t *dt_halide_alloc_channels(const dt_halide_backend_t *backend,
                                             const struct dt_iop_roi_t *roi, int channels);
dt_halide_buffer_t *dt_halide_alloc(const dt_halide_backend_t *backend, const struct dt_iop_roi_t *roi);
// share an immutable heap buffer between consumers on the same worker
dt_halide_buffer_t *dt_halide_ref(dt_halide_buffer_t *image);
// borrow the host representation of a completed image, materializing it once
void *dt_halide_host(dt_halide_buffer_t *image);
int dt_halide_download(const dt_halide_buffer_t *image, void *host);
/** share a completed, host-readable image that owns its pixels */
GBytes *dt_halide_publish(dt_halide_buffer_t *image);
void dt_halide_free(dt_halide_buffer_t *image);

G_END_DECLS
// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on
