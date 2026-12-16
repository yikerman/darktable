/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include <glib.h>

G_BEGIN_DECLS

struct dt_dev_pixelpipe_iop_t;
struct dt_iop_roi_t;
typedef struct dt_halide_backend_t dt_halide_backend_t;
typedef struct dt_halide_buffer_t dt_halide_buffer_t;
typedef struct dt_halide_call_t dt_halide_call_t;

const dt_halide_backend_t *dt_halide_backend(const char *name);
const char *dt_halide_name(const dt_halide_backend_t *backend);
gboolean dt_halide_on_device(const dt_halide_backend_t *backend);
void dt_halide_process_cpu(struct dt_dev_pixelpipe_iop_t *piece, const void *input, void *output,
                           const struct dt_iop_roi_t *in, const struct dt_iop_roi_t *out);

// inputs are borrowed. A host destination completes the transfer, otherwise
// the next consumer owns the returned device buffer
int dt_halide_run(const struct dt_dev_pixelpipe_iop_t *piece, dt_halide_buffer_t *resident,
                  const void *input, void *output, dt_halide_buffer_t **result);
int dt_halide_download(const dt_halide_buffer_t *image, void *host);
void dt_halide_free(dt_halide_buffer_t *image);

G_END_DECLS
// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on
