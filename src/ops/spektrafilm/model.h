/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once
#include "core/source.h"
#include "kernels/spektra_sim.h"
#include "ops/spektrafilm/settings.h"
#include "runtime/point.h"
#include <optional>
#include <vector>
namespace dt::ops::film
{
struct sf_spectral_lut
{
  std::array<float, 3> base;
  std::array<float, 3> inverse;
  std::vector<float> values, sx, sy, sz, low, high;
};

struct sf_sim_tables
{
  std::array<std::array<float, 3>, 3> m_in;
  float ev_scale;
  float raw_scale;
  int tc_n;
  std::vector<float> tc_lut;
  float le0, inv_le_step;
  std::vector<float> curves_norm, curves_before;
  std::array<std::array<float, 3>, 3> couplers_M;
  std::array<float, 3> film_dmax;
  int film_positive, film_bw, couplers_active;
  float coupler_diff_um, coupler_tail_um, coupler_tail_w;
  int couplers_donor_lm, couplers_recv_lm;
  std::array<float, 3> couplers_donor_K;
  std::array<float, 3> couplers_donor_Dref;
  std::array<float, 3> couplers_recv_Kr;
  std::array<float, 3> couplers_recv_cref;

  std::array<float, 3> grain_uniformity;
  std::array<float, 3> grain_dmin;
  int grain_n_sublayers;
  std::array<std::array<float, 3>, SF_GRAIN_MAX_SUBLAYERS> grain_layer_dmax;
  std::array<std::array<float, 3>, SF_GRAIN_MAX_SUBLAYERS> grain_layer_npart;
  std::array<std::array<float, 3>, SF_GRAIN_MAX_SUBLAYERS> grain_layer_dmin;
  std::vector<float> grain_layer_curve, grain_layer_curve_total;
  std::array<double, 3> halation_strength;
  double halation_first_sigma_um;
  std::array<double, 3> scatter_core_um;
  std::array<double, 3> scatter_tail_um;
  std::array<double, 3> scatter_tail_weight;

  int steps;
  sf_spectral_lut enlarger, scanner;
  float log10_print_exposure;
  std::vector<float> print_curves;
  int scan_bw_on;
  float scan_bw_m, scan_bw_q, glare_xyz[3];
  std::array<std::array<float, 3>, 3> m_out;
  std::array<std::array<float, 3>, 3> rgb_to_lms;
  std::array<std::array<float, 3>, 3> lms_to_rgb;
  std::array<std::array<float, 3>, 3> oklab_m2;
  std::array<std::array<float, 3>, 3> oklab_m2inv;
  std::vector<float> cmax_table;
  int cmax_nl, cmax_nh;
};

std::optional<sf_sim_tables> prepare (const pinned_asset &asset,
                                      const spektrafilm_settings &settings,
                                      const working_matrices &working);
}
