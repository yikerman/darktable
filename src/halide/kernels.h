/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "halide/runtime.h"
#include "halide/dt_halide_generated.h"
#include <HalideRuntime.h>

// buffer.dim borrows shape, so pass a bound image by address
struct dt_halide_buffer_t
{
  halide_buffer_t buffer;
  halide_dimension_t shape[3];
  float *storage; // owned host samples, NULL for borrowed views
  unsigned refs; // shared only within one pipe's worker
};

struct dt_halide_backend_t
{
  const char *name;
  const struct halide_device_interface_t *(*device)(void);
#define DT_KERNEL_FIELD(op, target) __typeof__(&dt_hl_##op##_##target) op;
  DT_HALIDE_KERNELS(DT_KERNEL_FIELD, cpu)
#undef DT_KERNEL_FIELD
};

struct dt_halide_call_t
{
  const dt_halide_backend_t *backend;
  struct halide_buffer_t *input, *output;
  struct halide_buffer_t *readout; // optional observation of an intermediate on the input grid
  dt_halide_arguments_t *arguments;
};

// a reduction into caller-owned storage has no more device readers
static inline int dt_halide_readback(int status, halide_buffer_t *result)
{
  if(!status) status = halide_copy_to_host(NULL, result);
  const int released = halide_device_free(NULL, result);
  return status ? status : released;
}

static inline void dt_halide_pack_xtrans(uint32_t words[3], const uint8_t pattern[6][6])
{
  for(int i = 0; i < 3; i++)
  {
    words[i] = 0;
    for(int k = 0; k < 12; k++)
      words[i] |= (uint32_t)pattern[2*i + k/6][k%6] << (2*k);
  }
}

// scalar arguments keep small transposed matrices out of device allocations
#define DT_HALIDE_MATRIX(m) (m)[0][0], (m)[0][1], (m)[0][2], (m)[1][0], (m)[1][1], (m)[1][2], \
                            (m)[2][0], (m)[2][1], (m)[2][2]
// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on
