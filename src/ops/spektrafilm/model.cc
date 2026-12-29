/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ops/spektrafilm/model.h"
#include "ops/spektrafilm/json.h"
#include "ops/spektrafilm/pack.h"
#include <algorithm>
#include <cmath>
#include <cstring>
#include <stdexcept>

// spectral film model by Andrea Volpato, adapted from spektrafilm 0.3.x
namespace dt::ops::film
{
namespace
{
using std::isfinite;
constexpr int SF_NWL = 81;
constexpr float SF_GRAIN_REF_UM = 10;
constexpr double SF_LOG_EPS = 1e-10;
constexpr auto SF_TC_KNEE_T = 0.0;
constexpr auto SF_TC_KNEE_L = 1.0;
constexpr auto SF_TC_KNEE_P = 6.0;
constexpr auto SF_CMAX_NL = 64;
constexpr auto SF_CMAX_NH = 720;
constexpr auto SF_CMAX_NBISECT = 18;
constexpr auto SF_MIDGRAY = 0.184;
constexpr auto SF_HANATOS_MAX_CORRECTION_STOPS = 2.0;
constexpr auto SF_SURFACE_NCOEF = 15;
constexpr auto SF_HALATION_STRENGTH_DEFAULT_R = 0.05;
constexpr auto SF_HALATION_STRENGTH_DEFAULT_G = 0.015;
constexpr auto SF_HALATION_STRENGTH_DEFAULT_B = 0.0;
constexpr auto SF_HALATION_SIGMA_DEFAULT_UM = 65.0;
constexpr auto SF_SCATTER_CORE_DEFAULT_R = 2.2;
constexpr auto SF_SCATTER_CORE_DEFAULT_G = 2.0;
constexpr auto SF_SCATTER_CORE_DEFAULT_B = 1.6;
constexpr auto SF_SCATTER_TAIL_DEFAULT_R = 9.3;
constexpr auto SF_SCATTER_TAIL_DEFAULT_G = 9.7;
constexpr auto SF_SCATTER_TAIL_DEFAULT_B = 9.1;
constexpr auto SF_SCATTER_TAILW_DEFAULT_R = 0.78;
constexpr auto SF_SCATTER_TAILW_DEFAULT_G = 0.65;
constexpr auto SF_SCATTER_TAILW_DEFAULT_B = 0.67;
static void
mat3_mul (std::array<double, 9> &out, const std::array<double, 9> &a,
          const std::array<double, 9> &b)
{
  std::array<double, 9> r;
  for (int i = 0; i < 3; i++)
    for (int j = 0; j < 3; j++)
      r[3 * i + j] = a[3 * i + 0] * b[0 + j] + a[3 * i + 1] * b[3 + j]
                     + a[3 * i + 2] * b[6 + j];
  out = r;
}

static void
mat3_mulv (std::array<double, 3> &out, const std::array<double, 9> &m,
           const std::array<double, 3> &v)
{
  double r0 = m[0] * v[0] + m[1] * v[1] + m[2] * v[2];
  double r1 = m[3] * v[0] + m[4] * v[1] + m[5] * v[2];
  double r2 = m[6] * v[0] + m[7] * v[1] + m[8] * v[2];
  out[0] = r0;
  out[1] = r1;
  out[2] = r2;
}

static int
mat3_inv (std::array<double, 9> &out, const std::array<double, 9> &m)
{
  const double a = m[0], b = m[1], c = m[2];
  const double d = m[3], e = m[4], f = m[5];
  const double g = m[6], h = m[7], i = m[8];
  const double A = e * i - f * h, B = -(d * i - f * g), C = d * h - e * g;
  const double det = a * A + b * B + c * C;
  if (fabs (det) < 1e-15)
    return 0;
  const double inv = 1.0 / det;
  out[0] = A * inv;
  out[1] = -(b * i - c * h) * inv;
  out[2] = (b * f - c * e) * inv;
  out[3] = B * inv;
  out[4] = (a * i - c * g) * inv;
  out[5] = -(a * f - c * d) * inv;
  out[6] = C * inv;
  out[7] = -(a * h - b * g) * inv;
  out[8] = (a * e - b * d) * inv;
  return 1;
}

static void
xy_to_XYZ (std::array<double, 3> &out, const std::array<double, 2> &xy)
{
  const double y = fmax (xy[1], 1e-10);
  out[0] = xy[0] / y;
  out[1] = 1.0;
  out[2] = (1.0 - xy[0] - xy[1]) / y;
}

static void
cat_matrix (std::array<double, 9> &out, const std::array<double, 9> &cone_m,
            const std::array<double, 2> &src_xy,
            const std::array<double, 2> &dst_xy)
{
  std::array<double, 3> src_XYZ, dst_XYZ, cs, cd;
  std::array<double, 9> minv, d{};
  xy_to_XYZ (src_XYZ, src_xy);
  xy_to_XYZ (dst_XYZ, dst_xy);
  mat3_mulv (cs, cone_m, src_XYZ);
  mat3_mulv (cd, cone_m, dst_XYZ);
  d[0] = cd[0] / cs[0];
  d[4] = cd[1] / cs[1];
  d[8] = cd[2] / cs[2];
  mat3_inv (minv, cone_m);
  std::array<double, 9> tmp;
  mat3_mul (tmp, d, cone_m);
  mat3_mul (out, minv, tmp);
}

static const std::array<double, 9> SF_M_CAT16
    = { 0.401288, 0.650173,  -0.051461, -0.250268, 1.204414,
        0.045854, -0.002079, 0.048952,  0.953127 };

static const std::array<double, 9> SF_M_CAT02
    = { 0.7328, 0.4286, -0.1624, -0.7036, 1.6975,
        0.0061, 0.0030, 0.0136,  0.9834 };

static const std::array<double, 9> SF_M_BRADFORD
    = { 0.8951, 0.2664, -0.1614, -0.7502, 1.7135,
        0.0367, 0.0389, -0.0685, 1.0296 };
static const std::array<double, 2> SF_D65_WHITE_XY = { 0.3127, 0.3290 };

static const std::array<double, 9> SF_OKLAB_M1
    = { 0.8189330101, 0.3618667424, -0.1288597137, 0.0329845436, 0.9293118715,
        0.0361456387, 0.0482003018, 0.2643662691,  0.6338517070 };
static const std::array<double, 9> SF_OKLAB_M2
    = { 0.2104542553, 0.7936177850, -0.0040720468, 1.9779984951, -2.4285922050,
        0.4505937099, 0.0259040371, 0.7827717662,  -0.8086757660 };
static const std::array<double, 9> SF_M_SRGB_TO_XYZ = {
  0.4124, 0.3576, 0.1805, 0.2126, 0.7152, 0.0722, 0.0193, 0.1192, 0.9505
};
static const std::array<double, 2> SF_SRGB_WHITE_XY = { 0.3127, 0.3290 };
struct sf_sim_params
{

  double exposure_comp_ev;

  bool adaptation_bandwidth;
  bool adaptation_surface;

  bool couplers_active;
  double couplers_amount;
  std::array<double, 3> gamma_samelayer;
  std::array<double, 2> gamma_inter_r_gb;
  std::array<double, 2> gamma_inter_g_rb;
  std::array<double, 2> gamma_inter_b_rg;
  double inhibition_samelayer;
  double inhibition_interlayer;

  double coupler_diffusion_um;
  double coupler_tail_um;
  double coupler_tail_weight;

  std::array<double, 3> grain_density_min;

  double grain_rms_scale;
  double grain_uniformity_scale;
  double grain_particle_scale;

  double grain_density_min_scale;

  const char *enlarger_illuminant;
  double print_exposure;
  bool print_exposure_compensation;
  double c_filter_neutral, m_filter_neutral, y_filter_neutral;

  double y_filter_shift, m_filter_shift;
  double preflash_exposure;
  double preflash_y_shift, preflash_m_shift;

  bool morph_active;
  double morph_gamma, morph_gamma_fast, morph_gamma_slow;
  double morph_gamma_r, morph_gamma_g, morph_gamma_b;

  bool film_morph_active;
  double film_morph_gamma, film_morph_gamma_fast, film_morph_gamma_slow;
  double film_morph_developer_exhaustion;

  int lut_steps;

  bool scan_black_correction;
  bool scan_white_correction;
  double scan_black_level;
  double scan_white_level;

  std::array<double, 9> input_rgb_to_xyz;
  std::array<double, 2> input_white_xy;

  std::array<double, 9> output_rgb_to_xyz;
  std::array<double, 9> output_xyz_to_rgb;
  std::array<double, 2> output_white_xy;
};
struct sf_curves_model
{
  int n_layers;
  int sept;
  std::array<std::array<double, 8>, 3> centers;
  std::array<std::array<double, 8>, 3> amplitudes;
  std::array<std::array<double, 8>, 3> sigmas;
  std::array<std::array<double, 8>, 3> alphas;
};

struct sf_profile
{
  std::string stock, reference_illuminant, viewing_illuminant;
  bool positive, bw;

  std::array<std::array<double, 3>, SF_NWL> log_sensitivity;
  std::array<std::array<double, 3>, SF_NWL> channel_density;
  std::array<double, SF_NWL> base_density;
  std::array<double, SF_NLE> log_exposure;
  std::array<std::array<double, 3>, SF_NLE> density_curves;
  int window_n;
  std::array<double, 8> window_params;

  int surface_n;
  std::array<std::array<double, SF_SURFACE_NCOEF>, 3> surface_params;
  sf_curves_model curves_model;
};

struct sf_sim
{
  sf_sim_params p;
  int film_positive;
  int film_bw;
  int print_positive;

  std::array<double, 9> m_in;

  float ev_scale_f;
  double ev_scale;

  double raw_scale;
  float raw_scale_f;
  int tc_n;
  std::vector<double> tc_lut;

  float inv_le_step;
  float log10_print_exposure;
  std::array<float, 3> enl_inv_range;
  std::array<float, 3> scan_inv_range;

  double le0, le_step;
  std::array<std::array<double, 3>, SF_NLE> curves_norm;
  std::array<std::array<double, 3>, SF_NLE> curves_before;
  std::array<std::array<float, 3>, SF_NLE> curves_norm_f;
  std::array<std::array<float, 3>, SF_NLE> curves_before_f;

  std::array<std::array<std::array<double, 3>, SF_GRAIN_MAX_SUBLAYERS>, SF_NLE>
      film_curve_layers;
  bool film_morph_applied;
  std::array<std::array<double, 3>, 3> couplers_M;

  double coupler_diff_um, coupler_tail_um, coupler_tail_w;
  std::array<double, 3> couplers_donor_K;
  std::array<double, 3> couplers_donor_Dref;
  std::array<double, 3> couplers_recv_Kr;
  std::array<double, 3> couplers_recv_cref;
  int couplers_donor_lm, couplers_recv_lm;
  int couplers_active;
  std::array<double, 3> film_dmax;
  std::array<double, 3> film_dmin;

  std::array<double, 3> grain_rms;
  std::array<double, 3> grain_uniformity;

  int grain_n_sublayers;
  std::array<double, SF_GRAIN_MAX_SUBLAYERS> grain_particle_scale;

  std::array<std::array<double, 3>, SF_GRAIN_MAX_SUBLAYERS> grain_layer_dmax;
  std::array<std::array<double, 3>, SF_GRAIN_MAX_SUBLAYERS> grain_layer_npart;

  std::array<std::array<double, 3>, SF_GRAIN_MAX_SUBLAYERS> grain_layer_dmin;

  std::array<std::array<std::array<float, 3>, SF_GRAIN_MAX_SUBLAYERS>, SF_NLE>
      grain_layer_curve;
  std::array<std::array<float, 3>, SF_NLE> grain_layer_curve_total;

  std::array<double, 3> halation_strength;
  double halation_sigma_um;

  std::array<double, 3> scatter_core_um;
  std::array<double, 3> scatter_tail_um;
  std::array<double, 3> scatter_tail_weight;

  bool has_print;
  std::array<double, SF_NWL> illum_print;
  std::array<double, SF_NWL> illum_preflash;
  std::array<std::array<double, 3>, SF_NWL> print_sens;
  std::array<std::array<double, 3>, SF_NWL> film_chan_density;
  std::array<double, SF_NWL> film_base_density;
  double midgray_factor;
  std::array<double, 3> preflash_raw;

  std::array<double, 3> enl_lo;
  std::array<double, 3> enl_hi;

  std::array<std::array<double, 3>, SF_NLE> print_curves;
  std::array<std::array<float, 3>, SF_NLE> print_curves_f;

  std::array<std::array<double, 3>, SF_NWL> scan_chan_density;
  std::array<double, SF_NWL> scan_base_density;
  std::array<double, SF_NWL> illum_view;
  std::array<std::array<double, 3>, SF_NWL> cmfs;
  double xyz_norm;
  std::array<double, 3> illum_view_xyz;
  std::array<float, 3> glare_xyz_f;
  std::array<double, 3> scan_lo;
  std::array<double, 3> scan_hi;
  std::array<double, 9> m_out;

  int scan_bw_on;
  double scan_bw_m, scan_bw_q;

  int lut_steps;
  std::array<double, 9> out_rgb2xyz;
  std::array<double, 9> out_xyz2rgb;
  std::array<double, 9> oklab_m1inv;
  std::array<double, 9> oklab_m2inv;

  std::vector<float> cmax;
};
static inline void
tri2quad (std::array<double, 2> &out, const std::array<double, 2> &tc)
{
  const double tx = tc[0], ty = tc[1];
  double y = ty / fmax (1.0 - tx, 1e-10);
  double x = (1.0 - tx) * (1.0 - tx);
  out[0] = std::clamp (x, 0.0, 1.0);
  out[1] = std::clamp (y, 0.0, 1.0);
}

static inline double
hanika_sigmoid (double z, double max_val)
{
  const double t = z / max_val;
  return z / sqrt (1.0 + t * t);
}

static double
poly2d_deg4 (const std::array<double, 2> &tc,
             const std::array<double, SF_SURFACE_NCOEF> &params,
             const std::array<double, 2> &center_tc)
{
  const double x = tc[0] - center_tc[0], y = tc[1] - center_tc[1];
  const double x2 = x * x, y2 = y * y, xy = x * y;
  const double x3 = x2 * x, y3 = y2 * y;
  return params[1] * x + params[2] * y + params[3] * x2 + params[4] * y2
         + params[5] * xy + params[6] * x3 + params[7] * y3
         + params[8] * (x2 * y) + params[9] * (x * y2) + params[10] * (x2 * x2)
         + params[11] * (y2 * y2) + params[12] * (x3 * y)
         + params[13] * (x2 * y2) + params[14] * (x * y3);
}

static inline void
quad2tri (std::array<double, 2> &out, const std::array<double, 2> &xy)
{
  const double sq = sqrt (xy[0]);
  out[0] = 1.0 - sq;
  out[1] = xy[1] * sq;
}

static inline double
reinhard_knee (double d, double threshold, double limit, double power)
{
  if (d <= threshold)
    return d;
  const double scale = limit - threshold;
  const double x = (d - threshold) / scale;
  const double y = x / pow (1.0 + pow (x, power), 1.0 / power);
  return threshold + scale * y;
}

static double
ray_polygon_distance (const std::array<double, 2> &origin,
                      const std::array<double, 2> &dir,
                      std::span<const std::array<double, 2>> poly,
                      int n_vertices)
{
  double t_min = INFINITY;
  for (int k = 0; k + 1 < n_vertices; k++)
    {
      const double ax = poly[k][0], ay = poly[k][1];
      const double ex = poly[k + 1][0] - ax, ey = poly[k + 1][1] - ay;
      const double denom = dir[0] * ey - dir[1] * ex;
      if (fabs (denom) <= 1e-12)
        continue;
      const double ox = origin[0] - ax, oy = origin[1] - ay;
      const double t = (-ox * ey + oy * ex) / denom;
      const double s = (-ox * dir[1] + oy * dir[0]) / denom;
      if (t > 1e-9 && s >= 0.0 && s <= 1.0 && t < t_min)
        t_min = t;
    }
  return t_min;
}

static void
compress_xy_radial (std::array<double, 2> &out,
                    const std::array<double, 2> &xy,
                    const std::array<double, 2> &white,
                    std::span<const std::array<double, 2>> locus, int locus_n)
{
  const double dx = xy[0] - white[0], dy = xy[1] - white[1];
  const double dist = sqrt (dx * dx + dy * dy);
  if (dist < 1e-9)
    {
      out[0] = xy[0];
      out[1] = xy[1];
      return;
    }
  const std::array<double, 2> dir = { dx / dist, dy / dist };
  const double boundary = ray_polygon_distance (white, dir, locus, locus_n);
  const double d_norm = dist / fmax (boundary, 1e-12);
  const double d_c
      = reinhard_knee (d_norm, SF_TC_KNEE_T, SF_TC_KNEE_L, SF_TC_KNEE_P);
  out[0] = white[0] + dir[0] * d_c * boundary;
  out[1] = white[1] + dir[1] * d_c * boundary;
}

static inline double
mitchell_weight (double t)
{
  const double B = 1.0 / 3.0, C = 1.0 / 3.0;
  const double x = fabs (t);
  if (x < 1.0)
    return (1.0 / 6.0)
           * ((12.0 - 9.0 * B - 6.0 * C) * x * x * x
              + (-18.0 + 12.0 * B + 6.0 * C) * x * x + (6.0 - 2.0 * B));
  else if (x < 2.0)
    return (1.0 / 6.0)
           * ((-B - 6.0 * C) * x * x * x + (6.0 * B + 30.0 * C) * x * x
              + (-12.0 * B - 48.0 * C) * x + (8.0 * B + 24.0 * C));
  return 0.0;
}

static inline int
safe_index (int idx, int L)
{
  if (idx < 0)
    return -idx;
  if (idx >= L)
    return 2 * (L - 1) - idx;
  return idx;
}

static inline void
cubic_base_fraction (double coord, int L, int *base, double *frac)
{
  // converting a NaN to an integer could index outside the table
  if (!(coord > 0.0))
    {
      *base = 0;
      *frac = 0.0;
      return;
    }
  if (coord >= double (L - 1))
    {
      *base = L - 2;
      *frac = 1.0;
      return;
    }
  *base = int (floor (coord));
  *frac = coord - *base;
}

static void
cubic_interp_2d (std::array<double, 3> &out, const double *lut, int L,
                 double x, double y)
{
  int xb, yb;
  double xf, yf;
  cubic_base_fraction (x, L, &xb, &xf);
  cubic_base_fraction (y, L, &yb, &yf);
  std::array<double, 4> wx;
  std::array<double, 4> wy;
  for (int i = 0; i < 4; i++)
    {
      wx[i] = mitchell_weight (xf + 1.0 - i);
      wy[i] = mitchell_weight (yf + 1.0 - i);
    }
  std::array<double, 3> acc{};
  double wsum = 0.0;
  for (int i = 0; i < 4; i++)
    {
      const int xi = safe_index (xb - 1 + i, L);
      for (int j = 0; j < 4; j++)
        {
          const int yj = safe_index (yb - 1 + j, L);
          const double w = wx[i] * wy[j];
          wsum += w;
          const double *px = lut + (size_t (xi) * L + yj) * 3;
          acc[0] += w * px[0];
          acc[1] += w * px[1];
          acc[2] += w * px[2];
        }
    }
  if (wsum != 0.0)
    for (int c = 0; c < 3; c++)
      acc[c] /= wsum;
  out[0] = acc[0];
  out[1] = acc[1];
  out[2] = acc[2];
}

// the archive can be unaligned. read each spectrum directly without a second
// copy of the table
struct table_data : table
{
  bytes data;
  table_data (const table &meta, bytes payload)
      : table (meta), data (payload.subspan (meta.offset))
  {
  }
  float
  operator[] (size_t i) const
  {
    float value;
    if (half)
      {
        uint16_t h;
        std::memcpy (&h, data.data () + 2 * i, 2);
        value = std::bit_cast<_Float16> (uint16_t (GUINT16_FROM_LE (h)));
      }
    else
      {
        uint32_t f;
        std::memcpy (&f, data.data () + 4 * i, 4);
        value = std::bit_cast<float> (uint32_t (GUINT32_FROM_LE (f)));
      }
    if (!std::isfinite (value))
      throw std::invalid_argument ("invalid spectral samples");
    return value;
  }
};
static void
cubic_interp_2d_nf (std::span<double> out, const table_data &lut, int L,
                    int nch, double x, double y)
{
  int xb, yb;
  double xf, yf;
  cubic_base_fraction (x, L, &xb, &xf);
  cubic_base_fraction (y, L, &yb, &yf);
  std::array<double, 4> wx;
  std::array<double, 4> wy;
  for (int i = 0; i < 4; i++)
    {
      wx[i] = mitchell_weight (xf + 1.0 - i);
      wy[i] = mitchell_weight (yf + 1.0 - i);
    }
  for (int c = 0; c < nch; c++)
    out[c] = 0.0;
  double wsum = 0.0;
  for (int i = 0; i < 4; i++)
    {
      const int xi = safe_index (xb - 1 + i, L);
      for (int j = 0; j < 4; j++)
        {
          const int yj = safe_index (yb - 1 + j, L);
          const double w = wx[i] * wy[j];
          wsum += w;
          const size_t px = (size_t (xi) * L + yj) * nch;
          for (int c = 0; c < nch; c++)
            out[c] += w * lut[px + c];
        }
    }
  if (wsum != 0.0)
    for (int c = 0; c < nch; c++)
      out[c] /= wsum;
}

static void
bilinear_2d_clamped (std::span<double, 3> out, const double *lut, int L,
                     double x, double y)
{
  if (!std::isfinite (x) || !std::isfinite (y))
    throw std::invalid_argument ("invalid spectral chromaticity");
  x = std::clamp (x, 0.0, double (L - 1));
  y = std::clamp (y, 0.0, double (L - 1));
  const int x0 = int (floor (x)), y0 = int (floor (y));
  const int x1 = std::min (x0 + 1, L - 1), y1 = std::min (y0 + 1, L - 1);
  const double tx = x - x0, ty = y - y0;
  for (int c = 0; c < 3; c++)
    {
      const double v00 = lut[(size_t (x0) * L + y0) * 3 + c];
      const double v01 = lut[(size_t (x0) * L + y1) * 3 + c];
      const double v10 = lut[(size_t (x1) * L + y0) * 3 + c];
      const double v11 = lut[(size_t (x1) * L + y1) * 3 + c];
      out[c] = (v00 * (1 - ty) + v01 * ty) * (1 - tx)
               + (v10 * (1 - ty) + v11 * ty) * tx;
    }
}

// reflecting preserves the gradient where saturated chromaticities reach the
// table edge
static void
fill_monotone_slopes_1d (std::span<const double> values,
                         std::span<double> slopes, int size)
{
  if (size == 1)
    {
      slopes[0] = 0.0;
      return;
    }
  std::array<double, 64> deltas{};
  for (int i = 0; i < size - 1; i++)
    deltas[i] = values[i + 1] - values[i];
  if (size == 2)
    {
      slopes[0] = slopes[1] = deltas[0];
      return;
    }
  double left = 0.5 * (3.0 * deltas[0] - deltas[1]);
  if (left * deltas[0] <= 0.0)
    left = 0.0;
  else if (deltas[0] * deltas[1] < 0.0 && fabs (left) > fabs (3.0 * deltas[0]))
    left = 3.0 * deltas[0];
  slopes[0] = left;
  for (int i = 1; i < size - 1; i++)
    {
      const double dp = deltas[i - 1], dn = deltas[i];
      slopes[i] = (dp == 0.0 || dn == 0.0 || dp * dn <= 0.0)
                      ? 0.0
                      : 2.0 * dp * dn / (dp + dn);
    }
  double right = 0.5 * (3.0 * deltas[size - 2] - deltas[size - 3]);
  if (right * deltas[size - 2] <= 0.0)
    right = 0.0;
  else if (deltas[size - 2] * deltas[size - 3] < 0.0
           && fabs (right) > fabs (3.0 * deltas[size - 2]))
    right = 3.0 * deltas[size - 2];
  slopes[size - 1] = right;
}

static void
pchip3d_prepare (const double *lut, int n, double *sx, double *sy, double *sz,
                 double *cmin, double *cmax)
{
  std::array<double, 64> line;
  std::array<double, 64> slopes;
  auto index = [n] (int i, int j, int k, int c)
    { return ((i * n + j) * n + k) * 3 + c; };
  for (int j = 0; j < n; j++)
    for (int k = 0; k < n; k++)
      for (int c = 0; c < 3; c++)
        {
          for (int i = 0; i < n; i++)
            line[i] = lut[index (i, j, k, c)];
          fill_monotone_slopes_1d (line, slopes, n);
          for (int i = 0; i < n; i++)
            sx[index (i, j, k, c)] = slopes[i];
        }
  for (int i = 0; i < n; i++)
    for (int k = 0; k < n; k++)
      for (int c = 0; c < 3; c++)
        {
          for (int j = 0; j < n; j++)
            line[j] = lut[index (i, j, k, c)];
          fill_monotone_slopes_1d (line, slopes, n);
          for (int j = 0; j < n; j++)
            sy[index (i, j, k, c)] = slopes[j];
        }
  for (int i = 0; i < n; i++)
    for (int j = 0; j < n; j++)
      for (int c = 0; c < 3; c++)
        {
          for (int k = 0; k < n; k++)
            line[k] = lut[index (i, j, k, c)];
          fill_monotone_slopes_1d (line, slopes, n);
          for (int k = 0; k < n; k++)
            sz[index (i, j, k, c)] = slopes[k];
        }
  const int m = n - 1;
  for (int i = 0; i < m; i++)
    for (int j = 0; j < m; j++)
      for (int k = 0; k < m; k++)
        for (int c = 0; c < 3; c++)
          {
            double mn = lut[index (i, j, k, c)], mx = mn;
            for (int di = 0; di < 2; di++)
              for (int dj = 0; dj < 2; dj++)
                for (int dk = 0; dk < 2; dk++)
                  {
                    const double s = lut[index (i + di, j + dj, k + dk, c)];
                    if (s < mn)
                      mn = s;
                    if (s > mx)
                      mx = s;
                  }
            const size_t idx = (((size_t (i)) * m + j) * m + k) * 3 + c;
            cmin[idx] = mn;
            cmax[idx] = mx;
          }
}
static double
interp_general (double x, std::span<const double> xp,
                std::span<const double> fp, int n)
{
  if (x <= xp[0])
    return fp[0];
  if (x >= xp[n - 1])
    return fp[n - 1];
  int lo = 0, hi = n - 1;
  while (hi - lo > 1)
    {
      const int mid = (lo + hi) >> 1;
      if (xp[mid] <= x)
        lo = mid;
      else
        hi = mid;
    }
  const double dx = xp[hi] - xp[lo];
  if (dx <= 0.0)
    return fp[hi];
  const double t = (x - xp[lo]) / dx;
  return fp[lo] + t * (fp[hi] - fp[lo]);
}

static inline double
interp_curve_uniform (double x, double le0, double le_step,
                      const std::array<std::array<double, 3>, SF_NLE> &curves,
                      int c)
{
  const double t = (x - le0) / le_step;
  if (!std::isfinite (t))
    throw std::invalid_argument ("invalid film response");
  if (t <= 0.0)
    return curves[0][c];
  if (t >= double (SF_NLE - 1))
    return curves[SF_NLE - 1][c];
  const int i = int (t);
  const double f = t - i;
  return curves[i][c] + f * (curves[i + 1][c] - curves[i][c]);
}

static inline double
norm_cdf (double z)
{
  return 0.5 * (1.0 + erf (z * M_SQRT1_2));
}

constexpr auto SF_SEPT_K = 5.8013;
static double
sept_cdf (double z, double alpha)
{
  double u = z / SF_SEPT_K + 0.5;
  u = u < 0.0 ? 0.0 : (u > 1.0 ? 1.0 : u);
  double v = u;
  if (alpha != 0.0)
    {
      const double t = 2.0 * u - 1.0;
      v = u + alpha * u * (1.0 - u) * t * t;
      v = v < 0.0 ? 0.0 : (v > 1.0 ? 1.0 : v);
    }
  const double v2 = v * v;
  return (v2 * v2) * (35.0 + v * (-84.0 + v * (70.0 - 20.0 * v)));
}

static double
layer_cdf (double z, int sept, double alpha)
{
  return sept ? sept_cdf (z, alpha) : norm_cdf (z);
}

static void
eval_cdfs_channel (std::span<double> out, std::span<const double> le, int nle,
                   std::span<const double> centers,
                   std::span<const double> amps,
                   std::span<const double> sigmas,
                   std::span<const double> alphas, int sept, int n_layers,
                   int positive)
{
  for (int i = 0; i < nle; i++)
    out[i] = 0.0;
  for (int l = 0; l < n_layers; l++)
    {
      const double alpha = alphas[l];
      for (int i = 0; i < nle; i++)
        {
          double z = (le[i] - centers[l]) / sigmas[l];
          if (positive)
            z = -z;
          out[i] += amps[l] * layer_cdf (z, sept, alpha);
        }
    }
}

constexpr auto SF_SIGMA_FLOOR = 0.05;
static void
_sf_build_grain_layers (
    sf_sim *s, const sf_profile *film,
    const std::array<double, 3> &density_min,
    const std::array<double, 3> &uniformity, const std::array<double, 3> &rms,
    const std::array<double, SF_GRAIN_MAX_SUBLAYERS> &particle_scale_in,
    int n_scale)
{
  const sf_curves_model *m = &film->curves_model;
  n_scale = std::min (n_scale, SF_GRAIN_MAX_SUBLAYERS);
  const int nl = (m->n_layers > 1 && n_scale > 1)
                     ? std::min (m->n_layers, SF_GRAIN_MAX_SUBLAYERS)
                     : 1;

  std::array<double, SF_GRAIN_MAX_SUBLAYERS> particle_scale{};
  for (int l = 0; l < std::min (n_scale, nl); l++)
    particle_scale[l] = particle_scale_in[l];
  if (nl > n_scale)
    {
      const double prev = particle_scale_in[n_scale - 2],
                   last = particle_scale_in[n_scale - 1];
      const double ratio = (prev > 0.0 && last > 0.0) ? last / prev : 0.5;
      for (int l = n_scale; l < nl; l++)
        particle_scale[l] = particle_scale[l - 1] * ratio;
    }
  s->grain_n_sublayers = nl;
  const float ref_um = SF_GRAIN_REF_UM;
  const double pix_ref = double (ref_um) * double (ref_um);
  const double A48 = 3.14159265358979 * 24.0 * 24.0;

  if (nl <= 1)
    {

      s->grain_particle_scale[0] = 1.0;
      for (int c = 0; c < 3; c++)
        {
          double mx = -1e300;
          for (int i = 0; i < SF_NLE; i++)
            {
              const double v = s->curves_norm[i][c];
              s->grain_layer_curve[i][0][c] = float (v);
              s->grain_layer_curve_total[i][c] = float (v);
              if (v > mx)
                mx = v;
            }
          s->grain_layer_dmin[0][c] = density_min[c];
          s->grain_layer_dmax[0][c] = mx + density_min[c];
          double peak = 0.0;
          for (int i = 0; i < SF_NLE; i++)
            {
              const double d_abs = s->curves_norm[i][c] + density_min[c];
              const double v
                  = d_abs
                    * (s->grain_layer_dmax[0][c] - uniformity[c] * d_abs);
              if (v > peak)
                peak = v;
            }
          const double sig = rms[c] / 1000.0;
          const double a_grain = sig * sig * A48 / fmax (peak, 1e-9);
          s->grain_layer_npart[0][c] = pix_ref / fmax (a_grain, 1e-9);
        }
      return;
    }

  const int positive = s->film_positive;
  std::array<std::array<std::array<double, 3>, SF_GRAIN_MAX_SUBLAYERS>, SF_NLE>
      layer_curve;
  std::array<std::array<double, 3>, SF_GRAIN_MAX_SUBLAYERS> layer_max_raw;
  if (s->film_morph_applied)
    {
      for (int c = 0; c < 3; c++)
        for (int l = 0; l < nl; l++)
          {
            double mx = -1e300;
            for (int i = 0; i < SF_NLE; i++)
              {
                const double v = s->film_curve_layers[i][l][c];
                layer_curve[i][l][c] = v;
                if (v > mx)
                  mx = v;
              }
            layer_max_raw[l][c] = mx;
          }
    }
  else
    {
      for (int c = 0; c < 3; c++)
        {
          std::array<double, 8> centers;
          std::array<double, 8> amps;
          std::array<double, 8> sigmas;
          std::array<double, 8> alphas;
          centers = m->centers[c];
          amps = m->amplitudes[c];
          sigmas = m->sigmas[c];
          alphas = m->alphas[c];
          for (int l = 0; l < nl; l++)
            {
              double mx = -1e300;
              for (int i = 0; i < SF_NLE; i++)
                {
                  double z = (film->log_exposure[i] - centers[l]) / sigmas[l];
                  if (positive)
                    z = -z;
                  const double v = amps[l] * layer_cdf (z, m->sept, alphas[l]);
                  layer_curve[i][l][c] = v;
                  if (v > mx)
                    mx = v;
                }
              layer_max_raw[l][c] = mx;
            }
        }
    }

  std::array<double, 3> density_max_total_raw;
  std::array<std::array<double, 3>, SF_GRAIN_MAX_SUBLAYERS>
      density_max_fractions;
  std::array<std::array<double, 3>, SF_GRAIN_MAX_SUBLAYERS> layer_dmin;
  std::array<std::array<double, 3>, SF_GRAIN_MAX_SUBLAYERS> layer_dmax;
  for (int c = 0; c < 3; c++)
    {
      double tot = 0.0;
      for (int l = 0; l < nl; l++)
        {

          if (!(layer_max_raw[l][c] > 0.0) || !isfinite (layer_max_raw[l][c]))
            layer_max_raw[l][c] = 0.0;
          tot += layer_max_raw[l][c];
        }
      density_max_total_raw[c] = fmax (tot, 1e-9);
      for (int l = 0; l < nl; l++)
        {
          density_max_fractions[l][c]
              = layer_max_raw[l][c] / density_max_total_raw[c];
          layer_dmin[l][c] = density_max_fractions[l][c] * density_min[c];
          layer_dmax[l][c] = layer_max_raw[l][c] + layer_dmin[l][c];
        }
    }

  std::array<double, 3> peak = { 0.0, 0.0, 0.0 };
  for (int c = 0; c < 3; c++)
    {
      for (int i = 0; i < SF_NLE; i++)
        {
          double sum_sl = 0.0;
          for (int l = 0; l < nl; l++)
            {
              const double d_abs = layer_curve[i][l][c] + layer_dmin[l][c];

              const double frac = fmax (density_max_fractions[l][c], 1e-9);
              const double weight = particle_scale[l] / frac;
              sum_sl += weight * d_abs
                        * (layer_dmax[l][c] - uniformity[c] * d_abs);
            }
          if (sum_sl > peak[c])
            peak[c] = sum_sl;
        }
      peak[c] = fmax (peak[c], 1e-9);
    }

  for (int c = 0; c < 3; c++)
    {
      const double sigma_in = rms[c] / 1000.0;
      const double a_coarsest = sigma_in * sigma_in * A48 / peak[c];
      for (int l = 0; l < nl; l++)
        {
          const double particle_area = a_coarsest * particle_scale[l];
          s->grain_layer_npart[l][c] = pix_ref * density_max_fractions[l][c]
                                       / fmax (particle_area, 1e-9);
          s->grain_layer_dmax[l][c] = layer_dmax[l][c];
          s->grain_layer_dmin[l][c] = layer_dmin[l][c];
          for (int i = 0; i < SF_NLE; i++)
            s->grain_layer_curve[i][l][c] = float (layer_curve[i][l][c]);
        }

      for (int i = 0; i < SF_NLE; i++)
        s->grain_layer_curve_total[i][c] = float (s->curves_norm[i][c]);
    }
  for (int l = nl; l < SF_GRAIN_MAX_SUBLAYERS; l++)
    s->grain_particle_scale[l] = 0.0;
  for (int l = 0; l < nl; l++)
    s->grain_particle_scale[l] = particle_scale[l];
}

static double
_sf_gumbel_matched_cdf (double z)
{
  const double location = -log (log (2.0));
  const double width = 0.5 * log (2.0) * sqrt (2.0 * M_PI);
  return exp (-exp (-(z / width + location)));
}

static double
_sf_layer_cdf_mixed (double z, int sept, double alpha, double gumbel_mix)
{
  double cdf = layer_cdf (z, sept, alpha);
  if (gumbel_mix > 0.0)
    cdf = (1.0 - gumbel_mix) * cdf + gumbel_mix * _sf_gumbel_matched_cdf (z);
  return cdf;
}

static double
_sf_channel_density_at (double x, std::span<const double> centers,
                        std::span<const double> amps,
                        std::span<const double> sigmas,
                        std::span<const double> alphas, int sept, int n_layers,
                        std::span<const double> gumbel_mix, int positive)
{
  double total = 0.0;
  for (int l = 0; l < n_layers; l++)
    {
      double z = (x - centers[l]) / sigmas[l];
      if (positive)
        z = -z;
      total += amps[l]
               * _sf_layer_cdf_mixed (z, sept, alphas[l],
                                      !gumbel_mix.empty () ? gumbel_mix[l]
                                                           : 0.0);
    }
  return total;
}

static double
_sf_developer_exhaustion_offset (std::span<const double> centers,
                                 std::span<const double> amps,
                                 std::span<const double> sigmas,
                                 std::span<const double> alphas, int sept,
                                 int n_layers, double gumbel_mix, int positive)
{
  if (gumbel_mix <= 0.0)
    return 0.0;

  const double target_d0 = _sf_channel_density_at (
      0.0, centers, amps, sigmas, alphas, sept, n_layers, {}, positive);
  std::array<double, SF_GRAIN_MAX_SUBLAYERS> gmix;
  for (int l = 0; l < n_layers; l++)
    gmix[l] = gumbel_mix;

  std::array<double, SF_GRAIN_MAX_SUBLAYERS> shifted{};
  double lo = -0.25, hi = 0.25;
  for (int l = 0; l < n_layers; l++)
    shifted[l] = centers[l] + lo;
  double r_lo = _sf_channel_density_at (0.0, shifted, amps, sigmas, alphas,
                                        sept, n_layers, gmix, positive)
                - target_d0;
  for (int l = 0; l < n_layers; l++)
    shifted[l] = centers[l] + hi;
  double r_hi = _sf_channel_density_at (0.0, shifted, amps, sigmas, alphas,
                                        sept, n_layers, gmix, positive)
                - target_d0;
  if (r_lo == 0.0)
    return lo;
  if (r_hi == 0.0)
    return hi;

  int bracketed = 0;
  for (int iter = 0; iter < 12; iter++)
    {
      if (r_lo * r_hi < 0.0)
        {
          bracketed = 1;
          break;
        }
      lo *= 2.0;
      hi *= 2.0;
      for (int l = 0; l < n_layers; l++)
        shifted[l] = centers[l] + lo;
      r_lo = _sf_channel_density_at (0.0, shifted, amps, sigmas, alphas, sept,
                                     n_layers, gmix, positive)
             - target_d0;
      for (int l = 0; l < n_layers; l++)
        shifted[l] = centers[l] + hi;
      r_hi = _sf_channel_density_at (0.0, shifted, amps, sigmas, alphas, sept,
                                     n_layers, gmix, positive)
             - target_d0;
      if (r_lo == 0.0)
        return lo;
      if (r_hi == 0.0)
        return hi;
    }
  if (!bracketed)
    return 0.0;

  double mid = 0.0;
  for (int iter = 0; iter < 60; iter++)
    {
      mid = 0.5 * (lo + hi);
      for (int l = 0; l < n_layers; l++)
        shifted[l] = centers[l] + mid;
      const double r_mid
          = _sf_channel_density_at (0.0, shifted, amps, sigmas, alphas, sept,
                                    n_layers, gmix, positive)
            - target_d0;
      if (r_mid == 0.0 || (hi - lo) < 1e-12)
        break;
      if ((r_lo < 0.0) == (r_mid < 0.0))
        {
          lo = mid;
          r_lo = r_mid;
        }
      else
        hi = mid;
    }
  return mid;
}

static void
_sf_morph_channel (const std::array<double, 8> &centers_in,
                   const std::array<double, 8> &sigmas_in,
                   const std::array<double, 8> &alphas_in, int sept, int nl,
                   int positive, double gamma, double gamma_fast,
                   double gamma_slow, double exhaustion,
                   const std::array<double, 8> &amps,
                   std::array<double, 8> &centers_out,
                   std::array<double, 8> &sigmas_out,
                   std::array<double, 8> &gumbel_mix_out)
{
  std::array<int, SF_GRAIN_MAX_SUBLAYERS> order{};
  for (int i = 0; i < nl; i++)
    order[i] = i;
  for (int i = 0; i < nl; i++)
    for (int j = i + 1; j < nl; j++)
      if (centers_in[order[j]] < centers_in[order[i]])
        {
          const int t = order[i];
          order[i] = order[j];
          order[j] = t;
        }
  const int i_fast = order[0], i_mid = order[nl / 2], i_slow = order[nl - 1];

  const double g_fast = gamma * gamma_fast;
  const double g_mid = gamma * gamma_slow;
  const double g_slow = g_mid;

  for (int i = 0; i < nl; i++)
    {
      centers_out[i] = centers_in[i];
      sigmas_out[i] = sigmas_in[i];
      gumbel_mix_out[i] = exhaustion;
    }
  sigmas_out[i_fast] = fmax (sigmas_in[i_fast] / g_fast, SF_SIGMA_FLOOR);
  centers_out[i_fast] = centers_in[i_fast] / g_fast;
  sigmas_out[i_mid] = fmax (sigmas_in[i_mid] / g_mid, SF_SIGMA_FLOOR);
  centers_out[i_mid] = centers_in[i_mid] / g_mid;
  sigmas_out[i_slow] = fmax (sigmas_in[i_slow] / g_slow, SF_SIGMA_FLOOR);
  centers_out[i_slow] = centers_in[i_slow] / g_slow;

  if (exhaustion > 0.0)
    {
      const double offset = _sf_developer_exhaustion_offset (
          centers_out, amps, sigmas_out, alphas_in, sept, nl, exhaustion,
          positive);
      for (int i = 0; i < nl; i++)
        centers_out[i] += offset;
    }
}

static void
build_film_curves (
    std::array<std::array<double, 3>, SF_NLE> &curves,
    std::array<std::array<std::array<double, 3>, SF_GRAIN_MAX_SUBLAYERS>,
               SF_NLE> &layers_out,
    const sf_profile *film, const sf_sim_params *p)
{
  const int positive = (film->positive);
  const sf_curves_model *m = &film->curves_model;
  const int nl = m->n_layers;

  for (int c = 0; c < 3; c++)
    {
      std::array<double, SF_GRAIN_MAX_SUBLAYERS> centers;
      std::array<double, SF_GRAIN_MAX_SUBLAYERS> amps;
      std::array<double, SF_GRAIN_MAX_SUBLAYERS> sigmas;
      std::array<double, SF_GRAIN_MAX_SUBLAYERS> alphas;
      centers = m->centers[c];
      amps = m->amplitudes[c];
      sigmas = m->sigmas[c];
      alphas = m->alphas[c];

      std::array<double, SF_GRAIN_MAX_SUBLAYERS> mcenters;
      std::array<double, SF_GRAIN_MAX_SUBLAYERS> msigmas;
      std::array<double, SF_GRAIN_MAX_SUBLAYERS> gmix;
      if (p->film_morph_active)
        _sf_morph_channel (centers, sigmas, alphas, m->sept, nl, positive,
                           p->film_morph_gamma, p->film_morph_gamma_fast,
                           p->film_morph_gamma_slow,
                           p->film_morph_developer_exhaustion, amps, mcenters,
                           msigmas, gmix);
      else
        {
          mcenters = centers;
          msigmas = sigmas;
          for (int i = 0; i < nl; i++)
            gmix[i] = 0.0;
        }

      for (int i = 0; i < SF_NLE; i++)
        {
          double total = 0.0;
          for (int l = 0; l < nl; l++)
            {
              double z = (film->log_exposure[i] - mcenters[l]) / msigmas[l];
              if (positive)
                z = -z;
              const double v
                  = amps[l]
                    * _sf_layer_cdf_mixed (z, m->sept, alphas[l], gmix[l]);
              layers_out[i][l][c] = v;
              total += v;
            }
          curves[i][c] = total;
        }
    }
}

static void
build_print_curves (std::array<std::array<double, 3>, SF_NLE> &curves,
                    const sf_profile *print, const sf_sim_params *p)
{
  const int positive = (print->positive);
  const sf_curves_model *m = &print->curves_model;
  const int nl = m->n_layers;

  if (nl <= 0)
    {
      curves = print->density_curves;
      return;
    }

  for (int c = 0; c < 3; c++)
    {
      std::array<double, 8> centers;
      std::array<double, 8> amps;
      std::array<double, 8> sigmas;
      std::array<double, 8> alphas;
      centers = m->centers[c];
      amps = m->amplitudes[c];
      sigmas = m->sigmas[c];
      alphas = m->alphas[c];

      if (p->morph_active && nl > 0)
        {

          std::array<int, 8> order;
          for (int i = 0; i < nl; i++)
            order[i] = i;
          for (int i = 0; i < nl; i++)
            for (int j = i + 1; j < nl; j++)
              if (centers[order[j]] < centers[order[i]])
                {
                  const int t = order[i];
                  order[i] = order[j];
                  order[j] = t;
                }
          const int i_fast = order[0], i_mid = order[nl / 2],
                    i_slow = order[nl - 1];
          const double gch = (c == 0)   ? p->morph_gamma_r
                             : (c == 1) ? p->morph_gamma_g
                                        : p->morph_gamma_b;
          const double g_fast = p->morph_gamma * gch * p->morph_gamma_fast;

          const double g_mid = p->morph_gamma * gch * p->morph_gamma_slow;
          const double g_slow = g_mid;
          sigmas[i_fast] = fmax (sigmas[i_fast] / g_fast, SF_SIGMA_FLOOR);
          centers[i_fast] = centers[i_fast] / g_fast;
          sigmas[i_mid] = fmax (sigmas[i_mid] / g_mid, SF_SIGMA_FLOOR);
          centers[i_mid] = centers[i_mid] / g_mid;
          sigmas[i_slow] = fmax (sigmas[i_slow] / g_slow, SF_SIGMA_FLOOR);
          centers[i_slow] = centers[i_slow] / g_slow;
        }

      std::array<double, SF_NLE> column;
      eval_cdfs_channel (column, print->log_exposure, SF_NLE, centers, amps,
                         sigmas, alphas, m->sept, nl, positive);
      for (int i = 0; i < SF_NLE; i++)
        curves[i][c] = column[i];
    }
}

static void
apply_dichroic_cc (std::span<double> out, const double *src,
                   const double *filters, const std::array<double, 3> &cc)
{
  std::array<double, 3> dim;
  for (int c = 0; c < 3; c++)
    dim[c] = 1.0 - pow (10.0, -cc[c] / 100.0);
  for (int l = 0; l < SF_NWL; l++)
    {
      double total = 1.0;
      for (int c = 0; c < 3; c++)
        total *= 1.0 - (1.0 - filters[l * 3 + c]) * dim[c];
      out[l] = src[l] * total;
    }
}

static void
cmy_to_print_lograw (const sf_sim *s, const std::array<double, 3> &cmy,
                     std::span<double, 3> out)
{
  std::array<double, 3> raw = { 0.0, 0.0, 0.0 };
  for (int l = 0; l < SF_NWL; l++)
    {
      double ds = s->film_base_density[l];
      for (int c = 0; c < 3; c++)
        ds += s->film_chan_density[l][c] * cmy[c];

      double light = s->illum_print[l] * pow (10.0, -ds);
      if (!isfinite (light))
        light = 0.0;
      for (int m = 0; m < 3; m++)
        raw[m] += light * s->print_sens[l][m];
    }
  for (int m = 0; m < 3; m++)
    {
      double r = raw[m] * s->midgray_factor + s->preflash_raw[m];
      out[m] = log10 (fmax (r, 0.0) + SF_LOG_EPS);
    }
}

static double
interp_ascending (double x, std::span<const double> curve,
                  std::span<const double> le, int n)
{
  if (x <= -curve[0])
    return le[0];
  if (x >= -curve[n - 1])
    return le[n - 1];
  for (int i = 0; i < n - 1; i++)
    {
      const double x0 = -curve[i], x1 = -curve[i + 1];
      if (x >= x0 && x <= x1)
        {
          const double t = (x1 > x0) ? (x - x0) / (x1 - x0) : 0.0;
          return le[i] + t * (le[i + 1] - le[i]);
        }
    }
  return le[n - 1];
}

static double
interp_finite (const double x, std::span<const double> xp,
               std::span<const double> fp, const int n)
{
  int first = -1, last = -1;
  for (int i = 0; i < n; i++)
    if (isfinite (xp[i]) && isfinite (fp[i]))
      {
        if (first < 0)
          first = i;
        last = i;
      }
  if (first < 0)
    return NAN;
  if (x <= xp[first])
    return fp[first];
  if (x >= xp[last])
    return fp[last];
  int prev = first;
  for (int i = first + 1; i <= last; i++)
    {
      if (!isfinite (xp[i]) || !isfinite (fp[i]))
        continue;
      if (x <= xp[i])
        {
          const double t
              = (xp[i] > xp[prev]) ? (x - xp[prev]) / (xp[i] - xp[prev]) : 0.0;
          return fp[prev] + t * (fp[i] - fp[prev]);
        }
      prev = i;
    }
  return fp[last];
}

static void
cmy_to_log_xyz (const sf_sim *s, const std::array<double, 3> &cmy,
                std::span<double, 3> out)
{
  std::array<double, 3> xyz = { 0.0, 0.0, 0.0 };
  for (int l = 0; l < SF_NWL; l++)
    {
      double ds = s->scan_base_density[l];
      for (int c = 0; c < 3; c++)
        ds += s->scan_chan_density[l][c] * cmy[c];
      double light = s->illum_view[l] * pow (10.0, -ds);
      if (!isfinite (light))
        light = 0.0;
      for (int m = 0; m < 3; m++)
        xyz[m] += light * s->cmfs[l][m];
    }
  for (int m = 0; m < 3; m++)
    out[m] = log10 (fmax (xyz[m] / s->xyz_norm, 0.0) + SF_LOG_EPS);
}
static inline void
oklab_to_xyz (const sf_sim *s, const std::array<double, 3> &lab,
              std::array<double, 3> &xyz)
{
  std::array<double, 3> lms;
  mat3_mulv (lms, s->oklab_m2inv, lab);
  for (int i = 0; i < 3; i++)
    lms[i] = lms[i] * lms[i] * lms[i];
  mat3_mulv (xyz, s->oklab_m1inv, lms);
}

constexpr auto SF_CMAX_L_LO = 0.02;
constexpr auto SF_CMAX_L_HI = 1.0;
static void
build_cmax_table (sf_sim *s)
{
  s->cmax.resize (SF_CMAX_NL * SF_CMAX_NH);
  for (int i = 0; i < SF_CMAX_NL; i++)
    {
      const double L
          = SF_CMAX_L_LO
            + (SF_CMAX_L_HI - SF_CMAX_L_LO) * i / double (SF_CMAX_NL - 1);
      for (int j = 0; j < SF_CMAX_NH; j++)
        {
          const double h = -M_PI + 2.0 * M_PI * j / double (SF_CMAX_NH);
          const double ch = cos (h), sh = sin (h);
          double lo = 0.0, hi = 0.5;
          for (int b = 0; b < SF_CMAX_NBISECT; b++)
            {
              const double mid = 0.5 * (lo + hi);
              const std::array<double, 3> lab = { L, mid * ch, mid * sh };
              std::array<double, 3> xyz;
              std::array<double, 3> rgb;
              oklab_to_xyz (s, lab, xyz);
              mat3_mulv (rgb, s->out_xyz2rgb, xyz);
              const int in_gamut = rgb[0] >= -1e-6 && rgb[0] <= 1.0 + 1e-6
                                   && rgb[1] >= -1e-6 && rgb[1] <= 1.0 + 1e-6
                                   && rgb[2] >= -1e-6 && rgb[2] <= 1.0 + 1e-6;
              if (in_gamut)
                lo = mid;
              else
                hi = mid;
            }
          s->cmax[size_t (i) * SF_CMAX_NH + j] = float (lo);
        }
    }
}
static double
_srgb_to_linear (const double v)
{
  if (v <= 0.04045)
    return v / 12.92;
  return pow ((v + 0.055) / 1.055, 2.4);
}

static void
illuminant_xy_from_spd (std::array<double, 2> &out, const double *spd,
                        const std::array<std::array<double, 3>, SF_NWL> &cmfs)
{
  std::array<double, 3> xyz = { 0.0, 0.0, 0.0 };
  for (int l = 0; l < SF_NWL; l++)
    for (int c = 0; c < 3; c++)
      xyz[c] += spd[l] * cmfs[l][c];
  const double sum = xyz[0] + xyz[1] + xyz[2];
  out[0] = xyz[0] / sum;
  out[1] = xyz[1] / sum;
}

static void
expose_pixel (const std::array<double, 9> &m_in, const double *tc_lut,
              int tc_n, const std::array<double, 3> &rgb,
              std::array<double, 3> &raw)
{
  std::array<double, 3> xyz;
  mat3_mulv (xyz, m_in, rgb);
  const double b = xyz[0] + xyz[1] + xyz[2];
  const std::array<double, 2> xy
      = { xyz[0] / fmax (b, 1e-10), xyz[1] / fmax (b, 1e-10) };
  std::array<double, 2> tc;
  tri2quad (tc, xy);
  const double scale = double (tc_n - 1);
  cubic_interp_2d (raw, tc_lut, tc_n, tc[0] * scale, tc[1] * scale);
  const double bb = isfinite (b) ? b : 0.0;
  for (int c = 0; c < 3; c++)
    raw[c] *= bb;
}

static void
midgray_density_spectral (
    const sf_sim *s, const sf_profile *film,
    const std::array<std::array<double, 3>, SF_NLE> &film_curves,
    const std::array<double, 2> &film_ref_xy, double gray,
    std::array<double, SF_NWL> &ds)
{
  std::array<double, 9> m_srgb, cat;
  cat_matrix (cat, SF_M_CAT16, SF_SRGB_WHITE_XY, film_ref_xy);
  mat3_mul (m_srgb, cat, SF_M_SRGB_TO_XYZ);

  const std::array<double, 3> rgb = { gray, gray, gray };
  std::array<double, 3> raw;
  expose_pixel (m_srgb, s->tc_lut.data (), s->tc_n, rgb, raw);

  std::array<double, 3> cmy;
  for (int c = 0; c < 3; c++)
    {
      const double lograw = log10 (raw[c] + SF_LOG_EPS);

      cmy[c]
          = interp_curve_uniform (lograw, s->le0, s->le_step, film_curves, c);
    }
  for (int l = 0; l < SF_NWL; l++)
    {
      ds[l] = film->base_density[l];
      for (int c = 0; c < 3; c++)
        ds[l] += film->channel_density[l][c] * cmy[c];
    }
}

static double
exposure_factor (const sf_sim *s, const std::array<double, SF_NWL> &ds)
{
  std::array<double, 3> raw = { 0.0, 0.0, 0.0 };
  for (int l = 0; l < SF_NWL; l++)
    {
      double light = s->illum_print[l] * pow (10.0, -ds[l]);
      if (!isfinite (light))
        light = 0.0;
      for (int m = 0; m < 3; m++)
        raw[m] += light * s->print_sens[l][m];
    }
  double log_sum = 0.0;
  for (int m = 0; m < 3; m++)
    log_sum += log (fmax (raw[m], 1e-10));
  return 1.0 / exp (log_sum / 3.0);
}

static sf_spectral_lut
cube (const sf_sim *s, auto fn, std::span<const double> lo,
      std::span<const double> hi)
{
  const auto steps = s->lut_steps;
  const size_t n3 = size_t (steps) * steps * steps * 3;
  const size_t m3 = size_t (steps - 1) * (steps - 1) * (steps - 1) * 3;
  std::vector<double> lut (n3), sx (n3), sy (n3), sz (n3), low (m3), high (m3);
  for (int i = 0; i < steps; i++)
    for (int j = 0; j < steps; j++)
      for (int k = 0; k < steps; k++)
        {
          const std::array<double, 3> cmy
              = { lo[0] + (hi[0] - lo[0]) * i / double (steps - 1),
                  lo[1] + (hi[1] - lo[1]) * j / double (steps - 1),
                  lo[2] + (hi[2] - lo[2]) * k / double (steps - 1) };
          fn (s, cmy,
              std::span<double, 3> (
                  lut.data () + (((size_t (i)) * steps + j) * steps + k) * 3,
                  3));
        }

  pchip3d_prepare (lut.data (), steps, sx.data (), sy.data (), sz.data (),
                   low.data (), high.data ());
  return { .base = {},
           .inverse = {},
           .values = { lut.begin (), lut.end () },
           .sx = { sx.begin (), sx.end () },
           .sy = { sy.begin (), sy.end () },
           .sz = { sz.begin (), sz.end () },
           .low = { low.begin (), low.end () },
           .high = { high.begin (), high.end () } };
}
static sf_sim_params
parameters (const spektrafilm_settings *p, const working_matrices &working)
{
  sf_sim_params sp{};
  const std::array<double, 3> gs = { 0.341, 0.324, 0.273 };
  const std::array<double, 2> gr = { 0.355, 0.305 };
  const std::array<double, 2> gg = { 0.154, 0.358 };
  const std::array<double, 2> gb = { 0.171, 0.225 };
  sp.gamma_samelayer = gs;
  sp.gamma_inter_r_gb = gr;
  sp.gamma_inter_g_rb = gg;
  sp.gamma_inter_b_rg = gb;
  sp.grain_density_min[0] = sp.grain_density_min[1] = sp.grain_density_min[2]
      = 0.03;
  sp.enlarger_illuminant = "TH-KG3";
  sp.morph_gamma = sp.morph_gamma_fast = sp.morph_gamma_slow = 1.0;
  sp.morph_gamma_r = sp.morph_gamma_g = sp.morph_gamma_b = 1.0;

  sp.exposure_comp_ev = p->exposure_ev - p->push_pull_stops;
  sp.print_exposure = powf (2.0f, p->print_exposure_ev);
  sp.print_exposure_compensation = p->print_auto_exposure;

  sp.m_filter_shift = p->filter_m;
  sp.y_filter_shift = p->filter_y;
  sp.couplers_active = (p->couplers_amount > 0.0f);
  sp.couplers_amount = p->couplers_amount;
  sp.grain_rms_scale = p->grain_granularity;
  sp.grain_uniformity_scale = p->grain_uniformity;
  sp.grain_particle_scale = p->grain_sublayer_scale;
  sp.grain_density_min_scale = p->grain_density_min;
  sp.coupler_diffusion_um = p->couplers_diffusion_um;
  sp.coupler_tail_um = p->couplers_tail_um;
  sp.coupler_tail_weight = p->couplers_tail_weight;
  sp.inhibition_samelayer = p->couplers_inhibition_same;
  sp.inhibition_interlayer = p->couplers_inhibition_inter;
  sp.preflash_exposure = p->preflash_exposure;
  sp.preflash_m_shift = p->preflash_m_shift;
  sp.preflash_y_shift = p->preflash_y_shift;
  sp.scan_black_correction = p->scan_black_correction;
  sp.scan_white_correction = p->scan_white_correction;
  sp.scan_black_level = p->scan_black_level;
  sp.scan_white_level = p->scan_white_level;
  sp.adaptation_bandwidth = p->adaptation_bandwidth;
  sp.adaptation_surface = p->adaptation_surface;
  sp.lut_steps = 33;
  if (p->print_contrast != 1.0f || p->print_gamma_r != 1.0f
      || p->print_gamma_g != 1.0f || p->print_gamma_b != 1.0f)
    {
      sp.morph_active = true;
      sp.morph_gamma = p->print_contrast;
      sp.morph_gamma_r = p->print_gamma_r;
      sp.morph_gamma_g = p->print_gamma_g;
      sp.morph_gamma_b = p->print_gamma_b;
    }
  if (p->film_gamma_factor != 1.0f || p->film_gamma_factor_fast != 1.0f
      || p->film_gamma_factor_slow != 1.0f
      || p->film_developer_exhaustion != 0.0f || p->push_pull_stops != 0.0f)
    {
      sp.film_morph_active = true;
      sp.film_morph_gamma
          = p->film_gamma_factor * powf (1.15f, p->push_pull_stops);
      sp.film_morph_gamma_fast = p->film_gamma_factor_fast;
      sp.film_morph_gamma_slow = p->film_gamma_factor_slow;
      sp.film_morph_developer_exhaustion = p->film_developer_exhaustion;
    }

  static const std::array<double, 2> d50_xy = { 0.3457, 0.3585 };

  for (int i = 0; i < 9; ++i)
    {
      int j = i % 3 * 3 + i / 3;
      sp.input_rgb_to_xyz[i] = sp.output_rgb_to_xyz[i] = working.to_xyz[j];
      sp.output_xyz_to_rgb[i] = working.from_xyz[j];
    }
  for (int i = 0; i < 2; ++i)
    sp.input_white_xy[i] = sp.output_white_xy[i] = d50_xy[i];
  return sp;
}
static sf_profile
read_profile (bytes data, const stock &info, float time)
{
  document doc (data);
  const auto root = doc.root (), d = root["data"];
  sf_profile p{};
  p.stock = info.id;
  p.positive = info.positive;
  p.bw = info.bw;
  p.reference_illuminant = root["info"]["reference_illuminant"].text ();
  p.viewing_illuminant = root["info"]["viewing_illuminant"].text ();
  const bool family = info.times.size () > 1;
  unsigned row = 0;
  if (family)
    {
      auto closest = std::ranges::min_element (
          info.times, {}, [time] (float v) { return std::abs (v - time); });
      row = time <= 0 ? (info.times.size () - 1) / 2
                      : closest - info.times.begin ();
    }
  std::array<double, SF_NWL> waves;
  d["wavelengths"].read (waves);
  for (int l = 0; l < SF_NWL; ++l)
    {
      d["log_sensitivity"].at (l).read (p.log_sensitivity[l]);
      d["channel_density"].at (l).read (p.channel_density[l]);
      const auto bd = d["base_density"].at (l);
      p.base_density[l] = bd.size () ? bd.at (row).number () : bd.number ();
    }
  d["log_exposure"].read (p.log_exposure);
  if (!std::ranges::is_sorted (p.log_exposure)
      || !(p.log_exposure[0] < p.log_exposure[SF_NLE - 1])
      || !std::ranges::all_of (p.log_exposure,
                               [] (double v) { return std::isfinite (v); }))
    throw std::invalid_argument ("invalid film exposure grid");
  for (int i = 0; i < SF_NLE; ++i)
    {
      const auto curve = d["density_curves"].at (i);
      if (family)
        std::ranges::fill (p.density_curves[i], curve.at (row).number ());
      else
        curve.read (p.density_curves[i]);
    }
  const auto window = d["hanatos2025_adaptation_window_params"];
  if (window.size () == 4)
    {
      p.window_n = 4;
      window.read (std::span (p.window_params).first (4));
    }
  const auto surface = d["hanatos2025_adaptation_surface_params"];
  if (surface.size () == 3 && surface.at (0).size () == SF_SURFACE_NCOEF)
    {
      p.surface_n = SF_SURFACE_NCOEF;
      for (int c = 0; c < 3; ++c)
        surface.at (c).read (p.surface_params[c]);
    }
  auto &m = p.curves_model;
  const auto model = d["density_curves_model"], centers = model["centers"];
  if (!centers.size ())
    return p;
  const int count = centers.at (0).size ();
  if (count == 0 || count > SF_GRAIN_MAX_SUBLAYERS)
    throw std::invalid_argument ("unsupported emulsion layer count");
  m.n_layers = count;
  m.sept = model["model_type"].text () == "sept_norm_cdfs";
  for (int c = 0; c < 3; ++c)
    {
      const unsigned k = !info.bw ? c
                         : family ? std::min (row, centers.size () - 1)
                                  : (centers.size () - 1) / 2;
      centers.at (k).read (std::span (m.centers[c]).first (count));
      model["amplitudes"].at (k).read (
          std::span (m.amplitudes[c]).first (count));
      model["sigmas"].at (k).read (std::span (m.sigmas[c]).first (count));
      if (model["alphas"].size ())
        model["alphas"].at (k).read (std::span (m.alphas[c]).first (count));
      std::array<double, SF_NLE> column;
      eval_cdfs_channel (column, p.log_exposure, SF_NLE, m.centers[c],
                         m.amplitudes[c], m.sigmas[c], m.alphas[c], m.sept,
                         count, p.positive);
      for (int i = 0; i < SF_NLE; ++i)
        p.density_curves[i][c] = column[i];
    }
  return p;
}
struct spectral_data
{
  json root;
  std::array<double, SF_NWL> wavelengths;
  std::array<std::array<double, 3>, SF_NWL> cmfs;
  std::vector<std::array<double, 2>> locus;
  std::array<double, SF_NWL * 3> filters{};
  std::map<std::string, std::array<double, SF_NWL>> lights;
  const double *
  illuminant (const std::string &id) const
  {
    return lights.at (id).data ();
  }
  explicit spectral_data (json meta) : root (meta)
  {
    root["wavelengths"].read (wavelengths);
    for (int i = 0; i < SF_NWL; ++i)
      root["cmfs"].at (i).read (cmfs[i]);
    const auto points = root["spectral_locus_xy"];
    if (points.size () < 4)
      throw std::invalid_argument ("missing spectral locus");
    for (unsigned i = 0; i < points.size (); ++i)
      points.at (i).read (locus.emplace_back ());
  }
  // an authored direct scan can keep a pack with no usable print data
  std::optional<sf_profile>
  paper (const file_map &files, const stock *paper, float time)
  {
    if (!paper)
      return {};
    try
      {
        auto profile = read_profile (files.at (paper->path), *paper, time);
        light (profile.viewing_illuminant);
        light ("TH-KG3");
        for (int i = 0; i < SF_NWL; ++i)
          root["dichroic_filters"]["custom"].at (i).read (
              std::span (filters).subspan (i * 3, 3));
        return profile;
      }
    catch (const std::invalid_argument &)
      {
        return {};
      }
  }
  void
  light (const std::string &id)
  {
    root["illuminants"][id].read (lights[id]);
    if (!std::ranges::any_of (lights[id], [] (double v) { return v > 0; }))
      throw std::invalid_argument ("invalid illuminant");
  }
};
static void
develop (sf_sim *s, const sf_profile *film, const sf_profile *print,
         const spectral_data *pack, const table_data *table)
{
  sf_sim_params *p = &s->p;
  s->film_positive = (film->positive);
  s->film_bw = (film->bw);
  s->print_positive = (print && print->positive);
  s->has_print = print != nullptr;
  s->lut_steps = p->lut_steps;
  s->cmfs = pack->cmfs;

  const auto defaults = pack->root["film_render_defaults"][film->stock],
             couplers = defaults["dir_couplers"], halo = defaults["halation"],
             grain = defaults["grain"];
  couplers["gamma_samelayer_rgb"].read_if (p->gamma_samelayer);
  couplers["gamma_interlayer_r_to_gb"].read_if (p->gamma_inter_r_gb);
  couplers["gamma_interlayer_g_to_rb"].read_if (p->gamma_inter_g_rb);
  couplers["gamma_interlayer_b_to_rg"].read_if (p->gamma_inter_b_rg);
  {
    s->halation_strength[0] = SF_HALATION_STRENGTH_DEFAULT_R;
    s->halation_strength[1] = SF_HALATION_STRENGTH_DEFAULT_G;
    s->halation_strength[2] = SF_HALATION_STRENGTH_DEFAULT_B;
    std::array<double, 3> sigma3
        = { SF_HALATION_SIGMA_DEFAULT_UM, SF_HALATION_SIGMA_DEFAULT_UM,
            SF_HALATION_SIGMA_DEFAULT_UM };
    const std::array<double, 3> core_d
        = { SF_SCATTER_CORE_DEFAULT_R, SF_SCATTER_CORE_DEFAULT_G,
            SF_SCATTER_CORE_DEFAULT_B };
    const std::array<double, 3> tail_d
        = { SF_SCATTER_TAIL_DEFAULT_R, SF_SCATTER_TAIL_DEFAULT_G,
            SF_SCATTER_TAIL_DEFAULT_B };
    const std::array<double, 3> tw_d
        = { SF_SCATTER_TAILW_DEFAULT_R, SF_SCATTER_TAILW_DEFAULT_G,
            SF_SCATTER_TAILW_DEFAULT_B };
    s->scatter_core_um = core_d;
    s->scatter_tail_um = tail_d;
    s->scatter_tail_weight = tw_d;

    halo["strength"].read_if (s->halation_strength);
    halo["first_sigma_um"].read_if (sigma3);
    halo["scatter_core_um"].read_if (s->scatter_core_um);
    halo["scatter_tail_um"].read_if (s->scatter_tail_um);
    halo["scatter_tail_weight"].read_if (s->scatter_tail_weight);
    s->halation_sigma_um = sigma3[0];
  }

  if (print)
    {
      std::array<double, 3> cmy = { 0.0, 50.0, 50.0 };
      pack->root["neutral_print_filters"][print->stock][p->enlarger_illuminant]
                [film->stock]
                    .read_if (cmy);
      p->c_filter_neutral = cmy[0];
      p->m_filter_neutral = cmy[1];
      p->y_filter_neutral = cmy[2];
    }

  const auto illu_ref = pack->illuminant (film->reference_illuminant);
  std::array<double, 2> film_ref_xy;
  illuminant_xy_from_spd (film_ref_xy, illu_ref, pack->cmfs);
  const bool reflectance = table->reflectance;

  std::array<double, 2> proj_xy = { film_ref_xy[0], film_ref_xy[1] };
  if (reflectance)
    {

      const auto illu_scene = pack->illuminant (table->scene_illuminant);
      illuminant_xy_from_spd (proj_xy, illu_scene, pack->cmfs);
    }
  {
    std::array<double, 9> cat;
    cat_matrix (cat, SF_M_CAT16, p->input_white_xy, proj_xy);
    mat3_mul (s->m_in, cat, p->input_rgb_to_xyz);
  }
  s->ev_scale = pow (2.0, p->exposure_comp_ev);
  s->raw_scale = 1.0;

  const int n = table->tc_n;
  s->tc_n = n;

  s->tc_lut.resize (size_t (n) * n * 3);
  {
    std::array<std::array<double, 3>, SF_NWL> sens_w;
    for (int l = 0; l < SF_NWL; l++)
      for (int m = 0; m < 3; m++)
        {
          const double v = pow (10.0, film->log_sensitivity[l][m]);
          sens_w[l][m] = isfinite (v) ? v : 0.0;
        }

    if (!reflectance && p->adaptation_bandwidth && film->window_n == 4)
      {
        const double c_uv = film->window_params[0],
                     s_uv = film->window_params[1];
        const double c_ir = film->window_params[2],
                     s_ir = film->window_params[3];
        std::array<double, SF_NWL> w;
        for (int l = 0; l < SF_NWL; l++)
          {
            const double wl = pack->wavelengths[l];
            const double e_uv
                = 0.5 * (1.0 + erf ((wl - c_uv) / (s_uv * M_SQRT2)));
            const double e_ir
                = 0.5 * (1.0 - erf ((wl - c_ir) / (s_ir * M_SQRT2)));
            w[l] = e_uv * e_ir;
          }
        for (int m = 0; m < 3; m++)
          {
            double num = 0.0, den = 0.0;
            for (int l = 0; l < SF_NWL; l++)
              {
                num += sens_w[l][m] * illu_ref[l] * w[l];
                den += sens_w[l][m] * illu_ref[l];
              }
            const double norm = num / den;
            for (int l = 0; l < SF_NWL; l++)
              sens_w[l][m] *= w[l] / norm;
          }
      }

    for (int i = 0; i < n; i++)
      for (int j = 0; j < n; j++)
        {
          const size_t spec = (size_t (i) * n + j) * SF_NWL;
          std::array<double, 3> acc = { 0.0, 0.0, 0.0 };
          for (int l = 0; l < SF_NWL; l++)
            {

              const double sample = (*table)[spec + l];
              const double sp = reflectance ? sample * illu_ref[l] : sample;
              for (int m = 0; m < 3; m++)
                acc[m] += sp * sens_w[l][m];
            }
          double *dst = s->tc_lut.data () + (size_t (i) * n + j) * 3;
          dst[0] = acc[0];
          dst[1] = acc[1];
          dst[2] = acc[2];
        }

    if (reflectance)
      {
        std::array<double, 2> tc_white;
        std::array<double, SF_NWL> neutral;
        tri2quad (tc_white, proj_xy);
        const double scale = double (n - 1);
        cubic_interp_2d_nf (neutral, *table, n, SF_NWL, tc_white[0] * scale,
                            tc_white[1] * scale);
        std::array<double, 3> raw_neutral = { 0.0, 0.0, 0.0 };
        for (int l = 0; l < SF_NWL; l++)
          for (int m = 0; m < 3; m++)
            raw_neutral[m] += neutral[l] * illu_ref[l] * sens_w[l][m];
        for (int m = 0; m < 3; m++)
          if (!(raw_neutral[m] > 0.0) || !isfinite (raw_neutral[m]))
            {

              throw std::invalid_argument (
                  "spectral table has no response at its white point");
            }

        for (int i = 0; i < n; i++)
          for (int j = 0; j < n; j++)
            {
              double *dst = s->tc_lut.data () + (size_t (i) * n + j) * 3;
              for (int m = 0; m < 3; m++)
                dst[m] *= proj_xy[1] / (raw_neutral[m] * SF_MIDGRAY);
            }
      }

    if (!reflectance && p->adaptation_surface
        && film->surface_n == SF_SURFACE_NCOEF)
      {
        std::array<double, 2> center_tc;
        tri2quad (center_tc, film_ref_xy);
        const double step = 1.0 / double (n - 1);

        for (int i = 0; i < n; i++)
          for (int j = 0; j < n; j++)
            {

              const std::array<double, 2> tc
                  = { double (i) * step, double (j) * step };
              double *dst = s->tc_lut.data () + (size_t (i) * n + j) * 3;
              for (int c = 0; c < 3; c++)
                {
                  const double raw
                      = poly2d_deg4 (tc, film->surface_params[c], center_tc);
                  const double stops
                      = hanika_sigmoid (raw, SF_HANATOS_MAX_CORRECTION_STOPS);
                  dst[c] *= exp2 (stops);
                }
            }
      }

    {

      const auto old = s->tc_lut;
      const double scale = double (n - 1);

      for (int i = 0; i < n; i++)
        for (int j = 0; j < n; j++)
          {
            const std::array<double, 2> tc = { i / scale, j / scale };
            std::array<double, 2> xy;
            std::array<double, 2> cxy;
            std::array<double, 2> ctc;
            quad2tri (xy, tc);

            compress_xy_radial (cxy, xy, proj_xy, pack->locus,
                                int (pack->locus.size ()));
            tri2quad (ctc, cxy);
            bilinear_2d_clamped (
                std::span<double, 3> (
                    s->tc_lut.data () + (size_t (i) * n + j) * 3, 3),
                old.data (), n, ctc[0] * scale, ctc[1] * scale);
          }
    }
  }

  s->le0 = film->log_exposure[0];
  s->le_step = (film->log_exposure[SF_NLE - 1] - film->log_exposure[0])
               / (SF_NLE - 1);
  s->inv_le_step = float (1.0 / s->le_step);

  std::array<std::array<double, 3>, SF_NLE> film_curves;
  if (p->film_morph_active && film->curves_model.n_layers > 0)
    {
      build_film_curves (film_curves, s->film_curve_layers, film, p);
      s->film_morph_applied = true;
    }
  else
    {
      film_curves = film->density_curves;
      s->film_morph_applied = false;
    }
  for (int c = 0; c < 3; c++)
    {
      double mn = INFINITY, mx = -INFINITY;
      for (int i = 0; i < SF_NLE; i++)
        {
          const double v = film_curves[i][c];
          if (v < mn)
            mn = v;
          if (v > mx)
            mx = v;
        }
      for (int i = 0; i < SF_NLE; i++)
        {
          const double v = film_curves[i][c] - mn;
          s->curves_norm[i][c] = v;
          s->curves_norm_f[i][c] = float (v);
        }
      s->film_dmax[c] = mx - mn;
      s->film_dmin[c] = mn;
    }

  {

    const std::array<double, 3> legacy_rms = { 6.0, 8.0, 10.0 };
    const std::array<double, 3> legacy_unif = { 0.97, 0.97, 0.97 };
    for (int c = 0; c < 3; c++)
      {
        s->grain_rms[c] = legacy_rms[c];
        s->grain_uniformity[c] = legacy_unif[c];
      }

    std::array<double, SF_GRAIN_MAX_SUBLAYERS> particle_scale
        = { 1.0, 0.5, 0.25, 0, 0, 0, 0, 0 };
    int n_scale = 3;
    grain["rms_granularity"].read_if (s->grain_rms);
    grain["uniformity"].read_if (s->grain_uniformity);
    grain["density_min"].read_if (p->grain_density_min);
    if (auto scales = grain["particle_scale_sublayers"]; scales.size ())
      {
        n_scale = std::min (int (scales.size ()), SF_GRAIN_MAX_SUBLAYERS);
        for (int i = 0; i < n_scale; ++i)
          particle_scale[i] = scales.at (i).number ();
      }

    for (int c = 0; c < 3; c++)
      s->grain_rms[c] *= p->grain_rms_scale;
    for (int c = 0; c < 3; c++)
      s->grain_uniformity[c]
          = fmin (s->grain_uniformity[c] * p->grain_uniformity_scale, 0.999);

    for (int c = 0; c < 3; c++)
      p->grain_density_min[c] *= p->grain_density_min_scale;

    for (int i = 1; i < n_scale; i++)
      particle_scale[i] *= p->grain_particle_scale;
    _sf_build_grain_layers (s, film, p->grain_density_min, s->grain_uniformity,
                            s->grain_rms, particle_scale, n_scale);
  }

  if (s->film_bw)
    {
      for (int c = 1; c < 3; c++)
        {
          s->grain_rms[c] = s->grain_rms[0];
          s->grain_uniformity[c] = s->grain_uniformity[0];
          s->halation_strength[c] = s->halation_strength[0];
          s->scatter_core_um[c] = s->scatter_core_um[0];
          s->scatter_tail_um[c] = s->scatter_tail_um[0];
          s->scatter_tail_weight[c] = s->scatter_tail_weight[0];
        }
    }

  s->couplers_active = p->couplers_active;
  {
    std::array<std::array<double, 3>, 3> M{};
    if (s->film_bw)
      {
        const double self_bw = p->gamma_samelayer[0] * p->inhibition_samelayer;
        M[0][0] = M[1][1] = M[2][2] = self_bw;
      }
    else
      {
        M[0][0] = p->gamma_samelayer[0] * p->inhibition_samelayer;
        M[1][1] = p->gamma_samelayer[1] * p->inhibition_samelayer;
        M[2][2] = p->gamma_samelayer[2] * p->inhibition_samelayer;
        M[0][1] = p->gamma_inter_r_gb[0] * p->inhibition_interlayer;
        M[0][2] = p->gamma_inter_r_gb[1] * p->inhibition_interlayer;
        M[1][0] = p->gamma_inter_g_rb[0] * p->inhibition_interlayer;
        M[1][2] = p->gamma_inter_g_rb[1] * p->inhibition_interlayer;
        M[2][0] = p->gamma_inter_b_rg[0] * p->inhibition_interlayer;
        M[2][1] = p->gamma_inter_b_rg[1] * p->inhibition_interlayer;
      }
    for (int i = 0; i < 3; i++)
      for (int j = 0; j < 3; j++)
        s->couplers_M[i][j] = M[i][j] * p->couplers_amount;

    for (int c = 0; c < 3; c++)
      {
        s->couplers_donor_K[c] = INFINITY;
        s->couplers_recv_Kr[c] = INFINITY;
        s->couplers_donor_Dref[c] = 0.5 * s->film_dmax[c];
        s->couplers_recv_cref[c] = 0.0;
      }
    s->couplers_donor_lm = 0;
    s->couplers_recv_lm = 0;
    s->coupler_diff_um = p->coupler_diffusion_um;
    s->coupler_tail_um = p->coupler_tail_um;
    s->coupler_tail_w = p->coupler_tail_weight;
    if (s->coupler_tail_w <= 0.0 || s->coupler_tail_um <= 0.0)
      {
        s->coupler_tail_um = 0.0;
        s->coupler_tail_w = 0.0;
      }
    std::array<double, 3> lm_donor = { NAN, NAN, NAN };
    std::array<double, 3> lm_recv = { NAN, NAN, NAN };
    couplers["langmuir_donor_k_rgb"].read_if (lm_donor);
    couplers["langmuir_receiver_k_rgb"].read_if (lm_recv);
    {

      const bool donor_ok = isfinite (lm_donor[0]) && isfinite (lm_donor[1])
                            && isfinite (lm_donor[2]);
      const bool recv_ok = isfinite (lm_recv[0]) && isfinite (lm_recv[1])
                           && isfinite (lm_recv[2]);
      if (s->film_positive && recv_ok)
        {
          s->couplers_recv_lm = 1;
          for (int m = 0; m < 3; m++)
            {
              double cref = 0.0;
              for (int k = 0; k < 3; k++)
                cref += s->couplers_donor_Dref[k] * M[k][m];
              s->couplers_recv_cref[m] = cref;
              const double Kr = lm_recv[m] * 2.0 * cref;

              s->couplers_recv_Kr[m] = Kr > 0.0 ? Kr : 1.0e30;
            }
        }
      else if (!s->film_positive && donor_ok)
        {
          s->couplers_donor_lm = 1;
          for (int c = 0; c < 3; c++)
            s->couplers_donor_K[c] = lm_donor[c] * s->film_dmax[c];
        }
    }
  }

  if (s->couplers_active)
    {

      {
        double lo = 0.0, hi = 1.0;
        for (int it = 0; it < 32; it++)
          {
            const double mid = 0.5 * (lo + hi);
            int ok = 1;
            for (int m = 0; m < 3 && ok; m++)
              {
                double prev = -INFINITY;
                for (int i = 0; i < SF_NLE && ok; i++)
                  {
                    double cac = 0.0;
                    for (int k = 0; k < 3; k++)
                      {
                        double silver
                            = s->film_positive
                                  ? s->film_dmax[k] - s->curves_norm[i][k]
                                  : s->curves_norm[i][k];
                        if (s->couplers_donor_lm)
                          silver = silver
                                   * (s->couplers_donor_K[k]
                                      + s->couplers_donor_Dref[k])
                                   / (s->couplers_donor_K[k] + silver);
                        cac += silver * s->couplers_M[k][m] * mid;
                      }
                    if (s->couplers_recv_lm)
                      cac = cac
                            * (s->couplers_recv_Kr[m]
                               + s->couplers_recv_cref[m])
                            / (s->couplers_recv_Kr[m] + cac);
                    const double v = film->log_exposure[i] - cac;
                    if (v <= prev)
                      ok = 0;
                    prev = v;
                  }
              }
            if (ok)
              lo = mid;
            else
              hi = mid;
          }
        if (lo < 0.999)
          {

            for (int i = 0; i < 3; i++)
              for (int j = 0; j < 3; j++)
                s->couplers_M[i][j] *= lo;
          }
      }

      std::array<std::array<double, 3>, SF_NLE> le_0;
      for (int i = 0; i < SF_NLE; i++)
        for (int m = 0; m < 3; m++)
          {
            double cac = 0.0;
            for (int k = 0; k < 3; k++)
              {
                double silver = s->film_positive
                                    ? s->film_dmax[k] - s->curves_norm[i][k]
                                    : s->curves_norm[i][k];
                if (s->couplers_donor_lm)
                  silver
                      = silver
                        * (s->couplers_donor_K[k] + s->couplers_donor_Dref[k])
                        / (s->couplers_donor_K[k] + silver);
                cac += silver * s->couplers_M[k][m];
              }
            if (s->couplers_recv_lm)
              cac = cac * (s->couplers_recv_Kr[m] + s->couplers_recv_cref[m])
                    / (s->couplers_recv_Kr[m] + cac);
            le_0[i][m] = film->log_exposure[i] - cac;
          }
      for (int c = 0; c < 3; c++)
        {
          std::array<double, SF_NLE> xp;
          std::array<double, SF_NLE> fp;
          for (int i = 0; i < SF_NLE; i++)
            {
              xp[i] = le_0[i][c];
              fp[i] = s->film_positive ? -s->curves_norm[i][c]
                                       : s->curves_norm[i][c];
            }
          for (int i = 0; i < SF_NLE; i++)
            {
              const double v
                  = interp_general (film->log_exposure[i], xp, fp, SF_NLE);
              s->curves_before[i][c] = s->film_positive ? -v : v;
              s->curves_before_f[i][c] = float (s->curves_before[i][c]);
            }
        }
    }
  else
    {
      s->curves_before = s->curves_norm;
      s->curves_before_f = s->curves_norm_f;
    }

  if (print)
    {

      for (int i = 0; i < SF_NLE; i++)
        if (fabs (print->log_exposure[i] - film->log_exposure[i]) > 1e-9)
          {

            throw std::invalid_argument (
                "film and print use different exposure grids");
          }
      const auto illu_src = pack->illuminant (p->enlarger_illuminant);
      const auto filters = pack->filters.data ();
      const std::array<double, 3> cc_print
          = { p->c_filter_neutral, p->m_filter_neutral + p->m_filter_shift,
              p->y_filter_neutral + p->y_filter_shift };
      const std::array<double, 3> cc_pre
          = { p->c_filter_neutral, p->m_filter_neutral + p->preflash_m_shift,
              p->y_filter_neutral + p->preflash_y_shift };
      apply_dichroic_cc (s->illum_print, illu_src, filters, cc_print);
      apply_dichroic_cc (s->illum_preflash, illu_src, filters, cc_pre);
      for (int l = 0; l < SF_NWL; l++)
        for (int m = 0; m < 3; m++)
          {
            const double v = pow (10.0, print->log_sensitivity[l][m]);
            s->print_sens[l][m] = isfinite (v) ? v : 0.0;
          }
      s->film_chan_density = film->channel_density;
      s->film_base_density = film->base_density;

      s->midgray_factor = 1.0;
      {
        std::array<double, SF_NWL> ds;
        const auto gray = p->print_exposure_compensation
                              ? SF_MIDGRAY * s->ev_scale
                              : SF_MIDGRAY;
        midgray_density_spectral (s, film, film_curves, film_ref_xy, gray, ds);
        s->midgray_factor = exposure_factor (s, ds);
      }

      s->preflash_raw[0] = s->preflash_raw[1] = s->preflash_raw[2] = 0.0;
      if (p->preflash_exposure > 0.0)
        for (int l = 0; l < SF_NWL; l++)
          {
            double light
                = s->illum_preflash[l] * pow (10.0, -film->base_density[l]);
            if (!isfinite (light))
              light = 0.0;
            for (int m = 0; m < 3; m++)
              s->preflash_raw[m]
                  += light * s->print_sens[l][m] * p->preflash_exposure;
          }

      for (int c = 0; c < 3; c++)
        {
          double mx = -INFINITY;
          for (int i = 0; i < SF_NLE; i++)
            if (film_curves[i][c] > mx)
              mx = film_curves[i][c];
          s->enl_lo[c] = -p->grain_density_min[c];
          s->enl_hi[c] = mx;
          s->enl_inv_range[c] = float (1.0 / (mx + p->grain_density_min[c]));
        }
      s->log10_print_exposure
          = float (log10 (fmax (p->print_exposure, 1e-10)));
      build_print_curves (s->print_curves, print, p);
      for (int i = 0; i < SF_NLE; i++)
        for (int c = 0; c < 3; c++)
          s->print_curves_f[i][c] = float (s->print_curves[i][c]);
    }

  {
    const sf_profile *sp = print ? print : film;
    s->scan_chan_density = sp->channel_density;
    s->scan_base_density = sp->base_density;

    const auto illu_view = pack->illuminant (sp->viewing_illuminant);
    std::ranges::copy_n (illu_view, SF_NWL, s->illum_view.begin ());
    s->xyz_norm = 0.0;
    for (int l = 0; l < SF_NWL; l++)
      s->xyz_norm += illu_view[l] * pack->cmfs[l][1];
    for (int c = 0; c < 3; c++)
      {
        s->illum_view_xyz[c] = 0.0;
        for (int l = 0; l < SF_NWL; l++)
          s->illum_view_xyz[c] += illu_view[l] * pack->cmfs[l][c];
        s->illum_view_xyz[c] /= s->xyz_norm;
        s->glare_xyz_f[c] = float (s->illum_view_xyz[c]);
      }

    if (print)
      for (int c = 0; c < 3; c++)
        {
          double mn = INFINITY, mx = -INFINITY;
          for (int i = 0; i < SF_NLE; i++)
            {
              const double v = print->density_curves[i][c];
              if (v < mn)
                mn = v;
              if (v > mx)
                mx = v;
            }
          s->scan_lo[c] = mn;
          s->scan_hi[c] = mx;
        }
    else
      for (int c = 0; c < 3; c++)
        {
          s->scan_lo[c] = -p->grain_density_min[c];
          s->scan_hi[c] = s->film_dmax[c];
        }

    if (!print)
      for (int c = 0; c < 3; c++)
        {
          double mx = -INFINITY;
          for (int i = 0; i < SF_NLE; i++)
            if (film_curves[i][c] > mx)
              mx = film_curves[i][c];
          s->scan_hi[c] = mx;
        }
    for (int c = 0; c < 3; c++)
      s->scan_inv_range[c] = float (1.0 / (s->scan_hi[c] - s->scan_lo[c]));

    std::array<double, 2> view_xy
        = { s->illum_view_xyz[0]
                / (s->illum_view_xyz[0] + s->illum_view_xyz[1]
                   + s->illum_view_xyz[2]),
            s->illum_view_xyz[1]
                / (s->illum_view_xyz[0] + s->illum_view_xyz[1]
                   + s->illum_view_xyz[2]) };
    std::array<double, 9> cat;
    cat_matrix (cat, SF_M_CAT02, view_xy, p->output_white_xy);
    mat3_mul (s->m_out, p->output_xyz_to_rgb, cat);
  }

  s->scan_bw_on = 0;
  s->scan_bw_m = 1.0;
  s->scan_bw_q = 0.0;

  if (print && !s->print_positive
      && (p->scan_black_correction || p->scan_white_correction))
    {
      double white_level = _srgb_to_linear (p->scan_white_level);
      double black_level = _srgb_to_linear (p->scan_black_level);

      std::array<double, 3> cmy_film_black;
      std::array<double, 3> cmy_film_white;
      for (int c = 0; c < 3; c++)
        {
          cmy_film_black[c] = -p->grain_density_min[c];
          double mx = -INFINITY;
          for (int i = 0; i < SF_NLE; i++)
            {
              const double v = film_curves[i][c];
              if (isfinite (v) && v > mx)
                mx = v;
            }
          cmy_film_white[c] = mx;
        }

      std::array<std::array<double, SF_NLE>, 3> paper_curve;
      for (int i = 0; i < SF_NLE; i++)
        for (int c = 0; c < 3; c++)
          paper_curve[c][i] = print->density_curves[i][c];

      double y_black = 0.0, y_white = 0.0;
      for (int end = 0; end < 2; end++)
        {
          const auto &cmy_film = end ? cmy_film_white : cmy_film_black;
          std::array<double, 3> lograw;
          std::array<double, 3> cmy_print;
          std::array<double, 3> lx;
          cmy_to_print_lograw (s, cmy_film, lograw);
          for (int c = 0; c < 3; c++)
            cmy_print[c] = interp_finite (lograw[c], print->log_exposure,
                                          paper_curve[c], SF_NLE);
          cmy_to_log_xyz (s, cmy_print, lx);
          if (end)
            y_white = pow (10.0, lx[1]);
          else
            y_black = pow (10.0, lx[1]);
        }

      if (fabs (y_white - y_black) > 1e-9)
        {
          if (!p->scan_white_correction)
            white_level = y_white;
          if (!p->scan_black_correction)
            black_level = y_black;
          s->scan_bw_m = (white_level - black_level) / (y_white - y_black);
          s->scan_bw_q = black_level - s->scan_bw_m * y_black;
          s->scan_bw_on = 1;

          const double midgray_corrected
              = (0.184 - s->scan_bw_q) / s->scan_bw_m;
          if (midgray_corrected > 0.0)
            {
              double dmin_av = 0.0;
              int nvalid = 0;
              for (int i = 0; i < SF_NWL; i++)
                if (isfinite (print->base_density[i]))
                  {
                    dmin_av += print->base_density[i];
                    nvalid++;
                  }
              dmin_av = nvalid ? dmin_av / nvalid : 0.0;
              std::array<double, SF_NLE> curve_av;
              for (int i = 0; i < SF_NLE; i++)
                {
                  double sum = 0.0;
                  int nc = 0;
                  for (int c = 0; c < 3; c++)
                    if (isfinite (print->density_curves[i][c]))
                      {
                        sum += print->density_curves[i][c];
                        nc++;
                      }
                  curve_av[i] = nc ? sum / nc : NAN;
                }
              const double le_mid_c
                  = interp_finite (-log10 (midgray_corrected) - dmin_av,
                                   curve_av, print->log_exposure, SF_NLE);
              const double le_mid
                  = interp_finite (-log10 (0.184) - dmin_av, curve_av,
                                   print->log_exposure, SF_NLE);
              if (isfinite (le_mid_c) && isfinite (le_mid))
                s->log10_print_exposure
                    = float (s->log10_print_exposure + (le_mid_c - le_mid));
            }
        }
    }

  if (!print && s->film_positive
      && (p->scan_black_correction || p->scan_white_correction))
    {

      double white_level = _srgb_to_linear (p->scan_white_level);
      double black_level = _srgb_to_linear (p->scan_black_level);
      std::array<double, 3> cmy_black;
      std::array<double, 3> cmy_white = { 0.0, 0.0, 0.0 };
      for (int c = 0; c < 3; c++)
        {
          double mx = -INFINITY;
          for (int i = 0; i < SF_NLE; i++)
            {
              const double v = film_curves[i][c];
              if (isfinite (v) && v > mx)
                mx = v;
            }
          cmy_black[c] = mx;
        }
      std::array<double, 3> lxb;
      std::array<double, 3> lxw;
      cmy_to_log_xyz (s, cmy_black, lxb);
      cmy_to_log_xyz (s, cmy_white, lxw);
      const double y_black = pow (10.0, lxb[1]), y_white = pow (10.0, lxw[1]);

      if (!p->scan_white_correction)
        white_level = y_white;
      if (!p->scan_black_correction)
        black_level = y_black;
      const double m
          = (white_level - black_level) / (y_white - y_black + 1e-10);
      const double q = black_level - m * y_black;
      s->scan_bw_on = 1;
      s->scan_bw_m = m;
      s->scan_bw_q = q;

      const double midgray_corrected = (0.184 - q) / m;
      if (midgray_corrected > 0.0)
        {
          const double density_midgray = -log10 (0.184);
          const double density_midgray_corrected = -log10 (midgray_corrected);
          double dmin_av = 0.0;
          int nvalid = 0;
          for (int i = 0; i < SF_NWL; i++)
            if (isfinite (film->base_density[i]))
              {
                dmin_av += film->base_density[i];
                nvalid++;
              }
          dmin_av = nvalid ? dmin_av / nvalid : 0.0;
          std::array<double, SF_NLE> curve_av;
          for (int i = 0; i < SF_NLE; i++)
            {
              double sum = 0.0;
              int nc = 0;
              for (int c = 0; c < 3; c++)
                if (isfinite (film_curves[i][c]))
                  {
                    sum += film_curves[i][c];
                    nc++;
                  }
              curve_av[i] = nc ? sum / nc : 0.0;
            }

          const double le_mid_c
              = -interp_ascending (-(density_midgray_corrected - dmin_av),
                                   curve_av, film->log_exposure, SF_NLE);
          const double le_mid
              = -interp_ascending (-(density_midgray - dmin_av), curve_av,
                                   film->log_exposure, SF_NLE);
          const double exposure_correction = pow (10.0, le_mid_c - le_mid);
          s->raw_scale = 1.0 / exposure_correction;
        }
    }

  s->ev_scale_f = float (s->ev_scale);
  s->raw_scale_f = float (s->raw_scale);
  {
    std::array<double, 9> cat;
    std::array<double, 9> cat_inv;
    cat_matrix (cat, SF_M_BRADFORD, p->output_white_xy, SF_D65_WHITE_XY);
    mat3_inv (cat_inv, cat);
    mat3_mul (s->out_rgb2xyz, cat, p->output_rgb_to_xyz);
    mat3_mul (s->out_xyz2rgb, p->output_xyz_to_rgb, cat_inv);
  }
  mat3_inv (s->oklab_m1inv, SF_OKLAB_M1);
  mat3_inv (s->oklab_m2inv, SF_OKLAB_M2);
}
static void
_export_matrix (std::array<std::array<float, 3>, 3> &dst,
                const std::array<double, 9> &src)
{
  for (int i = 0; i < 3; ++i)
    for (int j = 0; j < 3; ++j)
      dst[i][j] = float (src[3 * j + i]);
}

static sf_sim_tables
export_tables (const sf_sim *s)
{
  sf_sim_tables out{};
  auto g = &out;

  _export_matrix (g->m_in, s->m_in);
  _export_matrix (g->m_out, s->m_out);
  g->ev_scale = s->ev_scale_f;
  g->raw_scale = s->raw_scale_f;
  g->tc_n = s->tc_n;
  g->tc_lut.assign (s->tc_lut.begin (), s->tc_lut.end ());

  g->le0 = float (s->le0);
  g->inv_le_step = s->inv_le_step;
  g->curves_norm.resize (sizeof (s->curves_norm_f) / sizeof (float));
  memcpy (g->curves_norm.data (), &s->curves_norm_f,
          sizeof (s->curves_norm_f));
  g->curves_before.resize (sizeof (s->curves_before_f) / sizeof (float));
  memcpy (g->curves_before.data (), &s->curves_before_f,
          sizeof (s->curves_before_f));
  g->film_positive = s->film_positive;
  g->film_bw = s->film_bw;
  g->couplers_active = s->couplers_active;
  g->coupler_diff_um = float (s->coupler_diff_um);
  g->coupler_tail_um = float (s->coupler_tail_um);
  g->coupler_tail_w = float (s->coupler_tail_w);
  g->couplers_donor_lm = s->couplers_donor_lm;
  g->couplers_recv_lm = s->couplers_recv_lm;
  g->halation_first_sigma_um = s->halation_sigma_um;
  g->grain_n_sublayers = s->grain_n_sublayers;
  g->grain_layer_curve.resize (sizeof (s->grain_layer_curve) / sizeof (float));
  memcpy (g->grain_layer_curve.data (), &s->grain_layer_curve,
          sizeof (s->grain_layer_curve));
  g->grain_layer_curve_total.resize (sizeof (s->grain_layer_curve_total)
                                     / sizeof (float));
  memcpy (g->grain_layer_curve_total.data (), &s->grain_layer_curve_total,
          sizeof (s->grain_layer_curve_total));
  for (int c = 0; c < 3; ++c)
    {
      g->film_dmax[c] = float (s->film_dmax[c]);
      for (int j = 0; j < 3; ++j)
        g->couplers_M[c][j] = float (s->couplers_M[c][j]);
      g->couplers_donor_K[c]
          = s->couplers_donor_lm ? float (s->couplers_donor_K[c]) : 1.f;
      g->couplers_donor_Dref[c] = float (s->couplers_donor_Dref[c]);
      g->couplers_recv_Kr[c]
          = s->couplers_recv_lm ? float (s->couplers_recv_Kr[c]) : 1.f;
      g->couplers_recv_cref[c] = float (s->couplers_recv_cref[c]);
      g->halation_strength[c] = s->halation_strength[c];
      g->scatter_core_um[c] = s->scatter_core_um[c];
      g->scatter_tail_um[c] = s->scatter_tail_um[c];
      g->scatter_tail_weight[c] = s->scatter_tail_weight[c];
      g->grain_uniformity[c] = float (s->grain_uniformity[c]);
      double floor_d = 0.;
      for (int l = 0; l < s->grain_n_sublayers; ++l)
        {
          g->grain_layer_dmax[l][c] = float (s->grain_layer_dmax[l][c]);
          g->grain_layer_npart[l][c] = float (s->grain_layer_npart[l][c]);
          g->grain_layer_dmin[l][c] = float (s->grain_layer_dmin[l][c]);
          floor_d += s->grain_layer_dmin[l][c];
        }
      g->grain_dmin[c] = float (floor_d);
      g->glare_xyz[c] = s->glare_xyz_f[c];
    }

  g->steps = s->lut_steps;
  g->log10_print_exposure = s->log10_print_exposure;

  if (s->has_print)
    g->enlarger = cube (s, cmy_to_print_lograw, s->enl_lo, s->enl_hi);
  g->scanner = cube (s, cmy_to_log_xyz, s->scan_lo, s->scan_hi);
  g->print_curves.resize (sizeof (s->print_curves_f) / sizeof (float));
  memcpy (g->print_curves.data (), &s->print_curves_f,
          sizeof (s->print_curves_f));
  for (int c = 0; c < 3; ++c)
    {
      g->enlarger.base[c] = float (s->enl_lo[c]);
      g->enlarger.inverse[c] = s->enl_inv_range[c];
      g->scanner.base[c] = float (s->scan_lo[c]);
      g->scanner.inverse[c] = s->scan_inv_range[c];
    }
  g->scan_bw_on = s->scan_bw_on;
  g->scan_bw_m = float (s->scan_bw_m);
  g->scan_bw_q = float (s->scan_bw_q);
  std::array<double, 9> forward;
  std::array<double, 9> inverse;
  mat3_mul (forward, SF_OKLAB_M1, s->out_rgb2xyz);
  mat3_mul (inverse, s->out_xyz2rgb, s->oklab_m1inv);
  _export_matrix (g->rgb_to_lms, forward);
  _export_matrix (g->lms_to_rgb, inverse);
  _export_matrix (g->oklab_m2, SF_OKLAB_M2);
  _export_matrix (g->oklab_m2inv, s->oklab_m2inv);
  g->cmax_table = s->cmax;
  g->cmax_nl = SF_CMAX_NL;
  g->cmax_nh = SF_CMAX_NH;
  return out;
}
}
bool
can_print (const file_map &files, const inventory &index)
{
  document meta (files.at ("pack.json"));
  spectral_data pack (meta.root ());
  for (const auto &method : index.tables)
    if (method.reflectance)
      pack.light (method.scene_illuminant);
  for (const auto &stock : index.stocks)
    if (!stock.paper)
      {
        const auto film = read_profile (files.at (stock.path), stock, 0);
        pack.light (film.reference_illuminant);
        pack.light (film.viewing_illuminant);
      }
  return pack.paper (files, index.paper ({}), 0).has_value ();
}
std::optional<sf_sim_tables>
prepare (const pinned_asset &asset, const spektrafilm_settings &settings,
         const working_matrices &working)
{
  auto files = unpack (asset);
  const auto index = inspect (files);
  const auto &stock = index.negative (settings);
  const auto &method = index.method (settings);
  document meta (files.at ("pack.json"));
  spectral_data pack (meta.root ());
  auto negative
      = read_profile (files.at (stock.path), stock, settings.development_min);
  std::optional<sf_profile> print;
  pack.light (negative.reference_illuminant);
  if (method.reflectance)
    pack.light (method.scene_illuminant);
  if (settings.scan_film)
    pack.light (negative.viewing_illuminant);
  else
    {
      print = pack.paper (files, index.paper (settings),
                          settings.print_development_min);
      if (!print)
        return {};
    }
  sf_sim s{};
  s.p = parameters (&settings, working);
  const table_data lut (method, files.at (method.file));
  develop (&s, &negative, print ? &*print : nullptr, &pack, &lut);
  if (settings.gamut_compress)
    build_cmax_table (&s);
  return export_tables (&s);
}

}
