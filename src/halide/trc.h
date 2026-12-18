/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "common/iop_profile.h"
#include "halide/kernels.h"

typedef struct dt_halide_trc_t
{
  dt_halide_buffer_t *lut[3];
} dt_halide_trc_t;

// curve sampling reads adjacent entries even for a linear channel.
// a negative first value identifies the shared two-entry identity
static inline dt_halide_trc_t dt_halide_bind_trc(GSList **bindings, const float *r,
                                                  const float *g, const float *b, int length)
{
  static const float linear[2] = { -1.f, -1.f };
  const float *values[] = { r, g, b };
  dt_halide_trc_t trc;
  for(int c = 0; c < 3; c++)
  {
    const float *v = values[c];
    if(v[0] < 0.f)
      trc.lut[c] = dt_halide_bind_table(bindings, linear, 2);
    else
    {
      for(int j = 0; j < c; j++)
        if(!memcmp(values[j], v, length * sizeof(float)))
        {
          v = values[j];
          break;
        }
      trc.lut[c] = dt_halide_bind_table(bindings, v, length);
    }
  }
  return trc;
}

static inline dt_halide_trc_t dt_halide_profile_trc(GSList **bindings,
                                                      const dt_iop_order_iccprofile_info_t *profile,
                                                      gboolean decode)
{
  float *const *const lut = decode ? profile->lut_in : profile->lut_out;
  return dt_halide_bind_trc(bindings, lut[0], lut[1], lut[2], profile->lutsize);
}

static inline const float *dt_halide_luma_weights(const dt_iop_order_iccprofile_info_t *profile)
{
  // dt_camera_rgb_luminance in common/colorspaces_inline_conversions.h
  static const float camera[] = { .2225045f, .7168786f, .0606169f };
  return profile ? profile->matrix_in[1] : camera;
}

#define DT_HALIDE_RGB(v) (v)[0], (v)[1], (v)[2]
#define DT_HALIDE_TRC(t, coeff) &(t).lut[0]->buffer, &(t).lut[1]->buffer, &(t).lut[2]->buffer, \
                                DT_HALIDE_MATRIX(coeff)

static inline gboolean dt_halide_matrix_profile(const dt_iop_order_iccprofile_info_t *profile)
{
  return profile && profile->type != DT_COLORSPACE_NONE
    && dt_is_valid_colormatrix(profile->matrix_in[0][0])
    && dt_is_valid_colormatrix(profile->matrix_out[0][0]);
}

static inline gboolean dt_halide_lab_pair(const dt_iop_colorspace_type_t from,
                                           const dt_iop_colorspace_type_t to)
{
  return (from == IOP_CS_RGB && to == IOP_CS_LAB) || (from == IOP_CS_LAB && to == IOP_CS_RGB);
}

static inline gboolean dt_halide_has_trc(float *const lut[3])
{
  return lut[0][0] >= 0.f || lut[1][0] >= 0.f || lut[2][0] >= 0.f;
}

static inline int dt_halide_lab_curves(const dt_halide_call_t *call,
                                       const dt_iop_order_iccprofile_info_t *profile,
                                       const gboolean to_lab)
{
  const dt_halide_backend_t *const backend = call->backend;
  const dt_colormatrix_t *const matrix = to_lab ? &profile->matrix_in_transposed
                                               : &profile->matrix_out_transposed;
  float *const *const lut = to_lab ? profile->lut_in : profile->lut_out;
  if(!dt_halide_has_trc(lut))
    return (to_lab ? backend->rgb_to_lab : backend->lab_to_rgb)(
      call->input, DT_HALIDE_MATRIX(*matrix), call->output);

  const float (*const coeff)[3] = to_lab ? profile->unbounded_coeffs_in : profile->unbounded_coeffs_out;
  GSList *local = NULL;
  const dt_halide_trc_t trc = dt_halide_profile_trc(call->profile_tables ? call->profile_tables : &local,
                                                    profile, to_lab);
  const int err = (to_lab ? backend->trc_to_lab : backend->lab_to_trc)(
    call->input, DT_HALIDE_MATRIX(*matrix), DT_HALIDE_TRC(trc, coeff), call->output);
  dt_halide_clear_tables(&local);
  return err;
}

static inline int dt_halide_lab(const dt_halide_call_t *call,
                                const dt_iop_order_iccprofile_info_t *profile,
                                const gboolean to_lab)
{
  const int hdr = dt_colorspaces_hdr_transfer(profile->type);
  if(!hdr) return dt_halide_lab_curves(call, profile, to_lab);
  return to_lab
    ? call->backend->hdr_to_lab(call->input, DT_HALIDE_MATRIX(profile->matrix_in_transposed), hdr, call->output)
    : call->backend->lab_to_hdr(call->input, DT_HALIDE_MATRIX(profile->matrix_out_transposed), hdr, call->output);
}

static inline int dt_halide_rgb(const dt_halide_call_t *call,
                                const dt_iop_order_iccprofile_info_t *from,
                                const dt_iop_order_iccprofile_info_t *to)
{
  dt_colormatrix_t matrix;
  dt_colormatrix_mul(matrix, from->matrix_in_transposed, to->matrix_out_transposed);
  const int src_hdr = dt_colorspaces_hdr_transfer(from->type);
  const int dst_hdr = dt_colorspaces_hdr_transfer(to->type);
  const gboolean decode = !src_hdr && dt_halide_has_trc(from->lut_in);
  const gboolean encode = !dst_hdr && dt_halide_has_trc(to->lut_out);
  if(!decode && !encode)
  {
    if(!src_hdr && !dst_hdr)
      return call->backend->primaries(call->input, DT_HALIDE_MATRIX(matrix), call->output);
    return call->backend->hdr_to_hdr(call->input, DT_HALIDE_MATRIX(matrix), src_hdr, dst_hdr, call->output);
  }

  dt_halide_trc_t input, output;
  GSList *local = NULL;
  GSList **const tables = call->profile_tables ? call->profile_tables : &local;
  if(decode) input = dt_halide_profile_trc(tables, from, TRUE);
  if(encode) output = dt_halide_profile_trc(tables, to, FALSE);
  int err;
  if(decode && encode)
    err = call->backend->trc_to_trc(call->input, DT_HALIDE_MATRIX(matrix),
                                    DT_HALIDE_TRC(input, from->unbounded_coeffs_in),
                                    DT_HALIDE_TRC(output, to->unbounded_coeffs_out), call->output);
  else if(decode)
    err = call->backend->trc_to_hdr(call->input, DT_HALIDE_MATRIX(matrix),
                                    DT_HALIDE_TRC(input, from->unbounded_coeffs_in), dst_hdr, call->output);
  else
    err = call->backend->hdr_to_trc(call->input, DT_HALIDE_MATRIX(matrix), src_hdr,
                                    DT_HALIDE_TRC(output, to->unbounded_coeffs_out), call->output);
  dt_halide_clear_tables(&local);
  return err;
}
// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on
