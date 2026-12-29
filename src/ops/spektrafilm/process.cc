/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "kernels/spektra_compress.h"
#include "kernels/spektra_convolve.h"
#include "kernels/spektra_develop.h"
#include "kernels/spektra_expand.h"
#include "kernels/spektra_expose.h"
#include "kernels/spektra_finish.h"
#include "kernels/spektra_glare.h"
#include "kernels/spektra_grain.h"
#include "kernels/spektra_inhibitor.h"
#include "kernels/spektra_lightness.h"
#include "kernels/spektra_mix.h"
#include "kernels/spektra_particle.h"
#include "kernels/spektra_position.h"
#include "kernels/spektra_print.h"
#include "kernels/spektra_recover.h"
#include "kernels/spektra_recursive.h"
#include "kernels/spektra_reduce.h"
#include "kernels/spektra_scan.h"
#include "kernels/spektra_spectral.h"
#include "ops/spektrafilm/pack.h"

#include "ops/spektrafilm/model.h"
#include "runtime/operation.h"
#include <cmath>
#include <cstring>
namespace dt::ops
{
namespace film
{
namespace
{
constexpr auto SF_GRAIN_REF_UM = 10.0f;
constexpr auto SF_GAUSS_MIN_SIGMA = 0.3f;
constexpr auto SF_GAUSS_MAX_RADIUS = 512;
constexpr auto SF_GAUSS_EXACT_MAX_SIGMA = 3.0f;
constexpr auto SF_GAUSS_MAX_IIR_SIGMA = 150.0f;

// the recursive filter loses precision at wide radii. Decimate on
// blocks anchored to image coordinates and compensate their variance
constexpr auto SF_WIDE_BLUR_MIN_SIGMA = 16.0f;
constexpr auto SF_WIDE_BLUR_LOW_SIGMA = 8.0f;

constexpr auto SF_WIDE_BLUR_EFFECT_SIGMA = 100.0f;
constexpr auto SF_BOOST_SPAN_EV = 4.0f;

struct sf_boost_plan
{
  float raw_x0, xmax, inv_max;
  float a, scale;
  float ext, slope;
};
constexpr auto SF_DIFFUSION_MAX_BANK = 11;
struct sf_diffusion_plan
{
  int n;
  std::array<float, SF_DIFFUSION_MAX_BANK> sigma_um;
  std::array<float, SF_DIFFUSION_MAX_BANK> wr;
  std::array<float, SF_DIFFUSION_MAX_BANK> wg;
  std::array<float, SF_DIFFUSION_MAX_BANK> wb;
  float p_s;
};
int
sf_gauss_iir_passes (const float sigma, float *const pass_sigma)
{
  if (!(sigma > SF_GAUSS_MAX_IIR_SIGMA))
    {
      *pass_sigma = sigma;
      return 1;
    }
  const float r = sigma / SF_GAUSS_MAX_IIR_SIGMA;
  const int n = int (ceilf (r * r));
  *pass_sigma = sigma / sqrtf (float (n));
  return n;
}

static double
_yvv_ref_variance (const double s)
{
  const double q = (s >= 2.5) ? (0.98711 * s - 0.96330)
                              : (3.97156 - 4.14554 * sqrt (1.0 - 0.26891 * s));
  const double q2 = q * q, q3 = q2 * q;
  const double b0 = 1.57825 + 2.44413 * q + 1.4281 * q2 + 0.422205 * q3;
  const double b1 = (2.44413 * q + 2.85619 * q2 + 1.26661 * q3) / b0;
  const double b2 = -(1.4281 * q2 + 1.26661 * q3) / b0;
  const double b3 = 0.422205 * q3 / b0;
  const double S = 1.0 - b1 - b2 - b3;
  const double P = b1 + 2.0 * b2 + 3.0 * b3;
  const double Q = b1 + 4.0 * b2 + 9.0 * b3;
  return 2.0 * (P * P / (S * S) + Q / S);
}

void
sf_wide_blur_plan (const float sigma, const int w, const int h,
                   const int roi_x, const int roi_y, int *const k,
                   float *const sigma_low, int *const lw, int *const lh,
                   int *const ox, int *const oy)
{
  const int kk = int (sigma / SF_WIDE_BLUR_LOW_SIGMA);

  float pass_sigma = sigma;
  const int passes = sf_gauss_iir_passes (sigma, &pass_sigma);
  const double target
      = double (passes) * _yvv_ref_variance (double (pass_sigma));
  const double var
      = target - (double (kk) * kk - 1.0) / 12.0 - double (kk) * kk / 6.0;
  *k = kk;
  *sigma_low = float (sqrt (var) / kk);

  *ox = ((roi_x % kk) + kk) % kk;
  *oy = ((roi_y % kk) + kk) % kk;
  *lw = (*ox + w - 1) / kk + 1;
  *lh = (*oy + h - 1) / kk + 1;
}

int
sf_boost_build_plan (const float boost_ev, const float boost_range,
                     const float protect_ev, sf_boost_plan *plan)
{
  if (boost_ev <= 0.0f)
    return 0;

  const double midgray = 0.184;
  const double rng = fmin (fmax (double (boost_range), 0.0), 1.0);
  const double prot = fmax (double (protect_ev), 0.0);
  const double raw_x0 = midgray * exp2 (prot);
  const double maxv = midgray * exp2 (prot + SF_BOOST_SPAN_EV);
  const double a = pow (28.0, 1.0 - rng);
  const double dxm = 1.0 - raw_x0 / maxv;
  const double e_m = exp (a * dxm);
  const double denom = e_m - a * dxm - 1.0;
  if (denom <= 0.0)
    return 0;
  const double gain = exp2 (double (boost_ev)) - 1.0;
  const double k = gain / denom;
  plan->raw_x0 = float (raw_x0);
  plan->xmax = float (maxv);
  plan->inv_max = float (1.0 / maxv);
  plan->a = float (a);
  plan->scale = float (k * maxv);
  plan->ext = float (gain * maxv);
  plan->slope = float (k * a * (e_m - 1.0));
  return 1;
}

constexpr auto SF_DIFFUSION_MAX_COMP = 4;

struct sf_diff_group
{
  double lambda_um;
  double spread;
  int n;
  double alpha;
};

struct sf_diff_family
{
  sf_diff_group core, halo, bloom;
  double w_c, w_h, w_b;
  double total_gain;
  double halo_warmth_base;
};

static const sf_diff_family SF_FAMILY_GLIMMERGLASS = { { 10.0, 1.5, 2, 0.0 },
                                                       { 50.0, 2.0, 3, 0.0 },
                                                       { 260.0, 2.5, 4, 3.2 },
                                                       0.60,
                                                       0.30,
                                                       0.10,
                                                       0.65,
                                                       0.0 };

static const sf_diff_family SF_FAMILY_BPM = { { 16.0, 1.5, 2, 0.0 },
                                              { 95.0, 2.0, 3, 0.0 },
                                              { 380.0, 2.5, 4, 3.5 },
                                              0.40,
                                              0.47,
                                              0.13,
                                              0.75,
                                              0.65 };

static const sf_diff_family SF_FAMILY_PRO_MIST = { { 14.0, 1.5, 2, 0.0 },
                                                   { 150.0, 2.0, 3, 0.0 },
                                                   { 650.0, 2.5, 4, 2.9 },
                                                   0.28,
                                                   0.42,
                                                   0.30,
                                                   1.05,
                                                   0.40 };
static const sf_diff_family SF_FAMILY_CINEBLOOM = { { 20.0, 1.5, 2, 0.0 },
                                                    { 200.0, 2.0, 3, 0.0 },
                                                    { 1000.0, 2.5, 4, 2.5 },
                                                    0.22,
                                                    0.30,
                                                    0.48,
                                                    1.00,
                                                    0.85 };

static constexpr std::array<const sf_diff_family *, 4> SF_DIFF_FAMILIES
    = { &SF_FAMILY_BPM, &SF_FAMILY_GLIMMERGLASS, &SF_FAMILY_PRO_MIST,
        &SF_FAMILY_CINEBLOOM };

static const std::array<double, 5> SF_DIFF_BREAKS
    = { 0.125, 0.25, 0.5, 1.0, 2.0 };
static const std::array<double, 5> SF_DIFF_FRAC
    = { 0.10, 0.20, 0.35, 0.55, 0.75 };
static const std::array<double, 3> SF_HALO_WARMTH_AXIS = { 1.30, 0.15, -1.45 };

static double
sf_diff_strength_to_ps (double strength, const sf_diff_family *fam)
{
  if (strength <= 0.0)
    return 0.0;
  const double ls = log2 (fmax (strength, 1e-6));
  double base;

  if (ls <= log2 (SF_DIFF_BREAKS[0]))
    base = SF_DIFF_FRAC[0] * strength / SF_DIFF_BREAKS[0];
  else if (ls >= log2 (SF_DIFF_BREAKS[4]))
    base = SF_DIFF_FRAC[4];
  else
    {
      base = SF_DIFF_FRAC[4];
      for (int i = 0; i < 4; i++)
        {
          const double lo = log2 (SF_DIFF_BREAKS[i]),
                       hi = log2 (SF_DIFF_BREAKS[i + 1]);
          if (ls >= lo && ls <= hi)
            {
              const double t = (ls - lo) / (hi - lo);
              base = SF_DIFF_FRAC[i]
                     + t * (SF_DIFF_FRAC[i + 1] - SF_DIFF_FRAC[i]);
              break;
            }
        }
    }
  return fmin (fmax (base * fam->total_gain, 0.0), 0.99);
}

static int
sf_diff_expand (const sf_diff_group *g, const char is_bloom,
                std::array<double, SF_DIFFUSION_MAX_COMP> &lam,
                std::array<double, SF_DIFFUSION_MAX_COMP> &wgt)
{
  int n = g->n < 1
              ? 1
              : (g->n > SF_DIFFUSION_MAX_COMP ? SF_DIFFUSION_MAX_COMP : g->n);
  if (n == 1 || g->spread <= 1.0)
    {
      lam[0] = g->lambda_um;
      wgt[0] = 1.0;
      return 1;
    }
  const double llo = log (g->lambda_um / g->spread),
               lhi = log (g->lambda_um * g->spread);
  double wsum = 0.0;
  for (int k = 0; k < n; k++)
    {
      lam[k] = exp (llo + (lhi - llo) * k / (n - 1));
      wgt[k] = is_bloom ? pow (lam[k], 2.0 - g->alpha) : 1.0;
      wsum += wgt[k];
    }
  for (int k = 0; k < n; k++)
    wgt[k] /= wsum;
  return n;
}

static void
sf_diff_halo_warmth (
    std::span<const double> wgt, int n, double warmth,
    std::array<std::array<double, SF_DIFFUSION_MAX_COMP>, 3> &out)
{
  if (n < 2)
    {
      for (int c = 0; c < 3; c++)
        for (int k = 0; k < n; k++)
          out[c][k] = wgt[k];
      return;
    }
  warmth = fmin (fmax (warmth, -1.5), 1.5);
  std::array<double, SF_DIFFUSION_MAX_COMP> g;
  double gmean = 0.0;
  double tt = 0.0;
  for (int k = 0; k < n; k++)
    {
      g[k] = -1.0 + 2.0 * k / (n - 1);
      gmean += wgt[k] * g[k];
      tt += wgt[k];
    }
  gmean /= tt;
  for (int k = 0; k < n; k++)
    g[k] -= gmean;
  for (int c = 0; c < 3; c++)
    {
      double s = 0.0, raw[SF_DIFFUSION_MAX_COMP];
      for (int k = 0; k < n; k++)
        {
          raw[k] = wgt[k] * (1.0 + warmth * SF_HALO_WARMTH_AXIS[c] * g[k]);
          if (raw[k] < 0.0)
            raw[k] = 0.0;
          s += raw[k];
        }
      for (int k = 0; k < n; k++)
        out[c][k] = (s > 0.0) ? raw[k] * (tt / s) : wgt[k];
    }
}

int
sf_diffusion_build_plan (int family, float strength, float halo_warmth,
                         sf_diffusion_plan *plan)
{
  plan->n = 0;
  plan->p_s = 0.0f;
  const int nfam
      = int (sizeof (SF_DIFF_FAMILIES) / sizeof (SF_DIFF_FAMILIES[0]));
  const sf_diff_family *fam
      = SF_DIFF_FAMILIES[(family >= 0 && family < nfam) ? family : 0];
  const double p_s = sf_diff_strength_to_ps (double (strength), fam);
  if (p_s <= 0.0)
    return 0;

  std::array<double, SF_DIFFUSION_MAX_COMP> clam;
  std::array<double, SF_DIFFUSION_MAX_COMP> cw;
  std::array<double, SF_DIFFUSION_MAX_COMP> hlam;
  std::array<double, SF_DIFFUSION_MAX_COMP> hw;
  std::array<double, SF_DIFFUSION_MAX_COMP> blam;
  std::array<double, SF_DIFFUSION_MAX_COMP> bw;
  const int nc = sf_diff_expand (&fam->core, 0, clam, cw);
  const int nh = sf_diff_expand (&fam->halo, 0, hlam, hw);
  const int nb = sf_diff_expand (&fam->bloom, 1, blam, bw);
  std::array<std::array<double, SF_DIFFUSION_MAX_COMP>, 3> hch;

  sf_diff_halo_warmth (hw, nh, fam->halo_warmth_base + double (halo_warmth),
                       hch);

  const double L2 = 1.7320508075688772;
  int idx = 0;
  for (int k = 0; k < nc; k++)
    {
      plan->sigma_um[idx] = float (clam[k] * L2);
      plan->wr[idx] = plan->wg[idx] = plan->wb[idx] = float (fam->w_c * cw[k]);
      idx++;
    }
  for (int k = 0; k < nh; k++)
    {
      plan->sigma_um[idx] = float (hlam[k] * L2);
      plan->wr[idx] = float (fam->w_h * hch[0][k]);
      plan->wg[idx] = float (fam->w_h * hch[1][k]);
      plan->wb[idx] = float (fam->w_h * hch[2][k]);
      idx++;
    }
  for (int k = 0; k < nb; k++)
    {
      plan->sigma_um[idx] = float (blam[k] * L2);
      plan->wr[idx] = plan->wg[idx] = plan->wb[idx] = float (fam->w_b * bw[k]);
      idx++;
    }
  plan->n = idx;
  plan->p_s = float (p_s);
  return 1;
}
void
dt_gaussian_yvv_coeffs (const float sigma, std::array<float, 4> &out)
{
  const double s = double (sigma);
  const double q = (s >= 2.5) ? (0.98711 * s - 0.96330)
                              : (3.97156 - 4.14554 * sqrt (1.0 - 0.26891 * s));
  const double q2 = q * q, q3 = q2 * q;
  const double b0 = 1.57825 + 2.44413 * q + 1.4281 * q2 + 0.422205 * q3;
  const double b1 = 2.44413 * q + 2.85619 * q2 + 1.26661 * q3;
  const double b2 = -(1.4281 * q2 + 1.26661 * q3);
  const double b3 = 0.422205 * q3;
  out[1] = float (b1 / b0);
  out[2] = float (b2 / b0);
  out[3] = float (b3 / b0);
  out[0] = float (1.0 - (b1 + b2 + b3) / b0);
}

int
dt_gaussian_kernel_1d (const float sigma, float *const kernel,
                       const int max_radius)
{
  int radius = int (3.0f * sigma + 0.5f);
  if (radius < 1)
    radius = 1;
  if (radius > max_radius)
    radius = max_radius;
  double sum = 0.0;
  const double inv2s2 = 1.0 / (2.0 * double (sigma) * double (sigma));
  for (int i = -radius; i <= radius; i++)
    {
      const double v = exp (-double (i * i) * inv2s2);
      kernel[i + radius] = float (v);
      sum += v;
    }
  const float invsum = float (1.0 / sum);
  for (int i = 0; i < 2 * radius + 1; i++)
    kernel[i] *= invsum;
  return radius;
}

constexpr auto SF_HALATION_FIRST_SIGMA_UM = 65.0f;
constexpr auto SF_SCATTER_CORE_CLAMP_UM = 2.2f;
constexpr auto SF_SCATTER_TAIL_CLAMP_UM = 9.7f;

constexpr auto SF_GLARE_ROUGHNESS = 0.7f;
constexpr auto SF_GLARE_BLUR_PX = 0.5f;
constexpr auto SF_GRAIN_BLUR_MIN = 0.05f;
constexpr auto SF_GRAIN_DYE_BLUR_UM = 2.0f;
static uint32_t
_grain_hash (uint32_t x)
{
  x ^= x >> 16;
  x *= 0x7feb352dU;
  x ^= x >> 15;
  x *= 0x846ca68bU;
  return x ^ (x >> 16);
}
constexpr auto SF_EXPTAIL_A0 = 0.1633;
constexpr auto SF_EXPTAIL_A1 = 0.6496;
constexpr auto SF_EXPTAIL_A2 = 0.1870;
constexpr auto SF_EXPTAIL_R0 = 0.5360;
constexpr auto SF_EXPTAIL_R1 = 1.5236;
constexpr auto SF_EXPTAIL_R2 = 2.7684;
using plane = std::shared_ptr<Halide::Runtime::Buffer<float>>;
static plane
allocate (device_chain &chain, pixel_rect bounds)
{
  auto result = chain.array<float> ({ 3, bounds.width, bounds.height });
  result->transpose (0, 1);
  result->transpose (1, 2);
  result->set_min (bounds.x, bounds.y, 0);
  return result;
}
static pixel_rect
transposed (pixel_rect b)
{
  return { b.y, b.x, b.height, b.width };
}
struct render
{
  device_chain &chain;
  const spektrafilm_settings *p;
  sf_sim_tables *tables;
  pixel_rect roi;
  float pixel_um, preview_scale;
  uint32_t salt;
  plane image = allocate (chain, roi), next = allocate (chain, roi),
        aux = allocate (chain, roi), term = allocate (chain, roi),
        sum = allocate (chain, roi),
        transpose = allocate (chain, transposed (roi));
  std::vector<plane> tables_held{};
  std::vector<std::vector<float>> weights_held{};
  plane
  bind (std::vector<float> &data)
  {
    return tables_held.emplace_back (
        std::make_shared<Halide::Runtime::Buffer<float>> (data.data (),
                                                          int (data.size ())));
  }
  void
  submit (const auto &kernel, const auto &...args)
  {
    chain.reuse (std::get<sizeof...(args) - 1> (std::tie (args...)));
    chain.submit (kernel, args...);
  }
  void
  advance ()
  {
    std::swap (image, next);
  }
  void
  convolve (plane input, plane tmp, plane output,
            const std::array<float, 3> &sigma)
  {
    std::array<std::array<float, 2 * SF_GAUSS_MAX_RADIUS + 1>, 3> kernel;
    std::array<int, 3> radius{};
    int width = 0;
    for (int c = 0; c < 3; ++c)
      {
        if (sigma[c] > 0.f)
          radius[c] = dt_gaussian_kernel_1d (sigma[c], kernel[c].data (),
                                             SF_GAUSS_MAX_RADIUS);
        else
          kernel[c][0] = 1.f;
        width = std::max (width, radius[c]);
      }
    std::array<float, 3 * (2 * SF_GAUSS_MAX_RADIUS + 1)> weights{};
    for (int c = 0; c < 3; ++c)
      for (int i = -radius[c]; i <= radius[c]; ++i)
        weights[3 * (width + i) + c] = kernel[c][radius[c] + i];

    auto taps = bind (weights_held.emplace_back (
        weights.begin (), weights.begin () + 3 * (2 * width + 1)));
    submit (kernels::spektra_convolve, input, taps, tmp);
    submit (kernels::spektra_convolve, tmp, taps, output);
  }
  void
  wide_blur (plane input, plane output, float sigma)
  {
    int block, ox, oy;
    float reduced;
    auto area = roi;
    sf_wide_blur_plan (sigma, roi.width, roi.height, roi.x, roi.y, &block,
                       &reduced, &area.width, &area.height, &ox, &oy);
    area.x = (roi.x - ox) / block;
    area.y = (roi.y - oy) / block;
    auto low = allocate (chain, area),
         tmp = allocate (chain, transposed (area));
    submit (kernels::spektra_reduce, input, block, low);
    convolve (low, tmp, low, std::array{ reduced, reduced, reduced });
    submit (kernels::spektra_expand, low, block, output);
  }
  enum class filter
  {
    dye,
    optics,
    scatter,
    bloom,
    inhibitor
  };
  void
  blur (plane input, plane output, const std::array<float, 3> &sigma,
        const filter mode)
  {
    if ((mode == filter::inhibitor && sigma[0] >= SF_WIDE_BLUR_MIN_SIGMA)
        || (mode == filter::bloom && sigma[0] >= SF_WIDE_BLUR_EFFECT_SIGMA))
      return wide_blur (input, output, sigma[0]);
    const float minimum = mode == filter::optics || mode == filter::inhibitor
                              ? SF_GAUSS_MIN_SIGMA
                              : 1e-6f;
    const bool exact = mode == filter::optics || mode == filter::dye;
    std::array<float, 3> direct{};
    std::array<std::array<float, 4>, 3> coeff{};
    std::array<int, 3> passes{};
    int rounds = 0;
    bool direct_blur = false;
    for (int c = 0; c < 3; ++c)
      if (sigma[c] >= minimum)
        {
          if (exact || sigma[c] < SF_GAUSS_EXACT_MAX_SIGMA)
            {
              direct[c] = sigma[c];
              direct_blur = true;
            }
          else
            {
              float per_pass;
              passes[c] = sf_gauss_iir_passes (sigma[c], &per_pass);
              dt_gaussian_yvv_coeffs (per_pass, coeff[c]);
              rounds = std::max (rounds, passes[c]);
            }
        }

    if (direct_blur)
      {
        convolve (input, transpose, output, direct);
        input = output;
      }
    for (int pass = 0; pass < rounds; ++pass)
      {
        std::array<float, 3> b;
        std::array<float, 3> b2;
        std::array<float, 3> b3;
        for (int c = 0; c < 3; ++c)
          {
            b[c] = pass < passes[c] ? coeff[c][0] : 1.f;
            b2[c] = coeff[c][2];
            b3[c] = coeff[c][3];
          }
        submit (kernels::spektra_recursive, input, b[0], b[1], b[2], b2[0],
                b2[1], b2[2], b3[0], b3[1], b3[2], transpose);
        submit (kernels::spektra_recursive, transpose, b[0], b[1], b[2], b2[0],
                b2[1], b2[2], b3[0], b3[1], b3[2], output);
        input = output;
      }
    if (input != output)
      submit (kernels::spektra_mix, input, input, 1.f, 1.f, 1.f, 0.f, 0.f, 0.f,
              output);
  }
  // each spatial mixture is a sharp contribution plus a weighted sum of
  // independent blurs of the same image
  struct sf_bank
  {
    int n;
    std::array<float, 3> sharp{};
    std::array<std::array<float, 3>, SF_DIFFUSION_MAX_BANK> sigma{};
    std::array<std::array<float, 3>, SF_DIFFUSION_MAX_BANK> weight{};
  };
  void
  apply_bank (plane input, plane output, const sf_bank *weights,
              const filter mode)
  {
    plane acc = input;
    const std::array<float, 3> unity = { 1.f, 1.f, 1.f };
    for (int i = 0; i < weights->n; ++i)
      {
        blur (input, term, weights->sigma[i], mode);

        const auto &scale = i ? unity : weights->sharp;
        plane dst = (weights->n - i) % 2 ? output : sum;
        submit (kernels::spektra_mix, acc, term, scale[0], scale[1], scale[2],
                weights->weight[i][0], weights->weight[i][1],
                weights->weight[i][2], dst);

        acc = dst;
      }
    return;
  }
  void
  diffusion (const sf_diffusion_plan *plan, const float scale)
  {
    sf_bank bank
        = { .n = plan->n,
            .sharp = { 1.f - plan->p_s, 1.f - plan->p_s, 1.f - plan->p_s } };
    for (int i = 0; i < plan->n; ++i)
      {
        const float sigma = float (plan->sigma_um[i] * double (scale)
                                   / fmax (pixel_um, 1e-3));
        for (int c = 0; c < 3; ++c)
          bank.sigma[i][c] = sigma;
        bank.weight[i][0] = plan->p_s * plan->wr[i];
        bank.weight[i][1] = plan->p_s * plan->wg[i];
        bank.weight[i][2] = plan->p_s * plan->wb[i];
      }
    apply_bank (image, next, &bank, filter::bloom);
    advance ();
  }
  static constexpr std::array tail_radius
      = { SF_EXPTAIL_R0, SF_EXPTAIL_R1, SF_EXPTAIL_R2 };
  static constexpr std::array tail_weight
      = { SF_EXPTAIL_A0, SF_EXPTAIL_A1, SF_EXPTAIL_A2 };
  void
  expose (const image_buffer &input)
  {
    auto *t = tables;

    sf_boost_plan boost{};
    sf_boost_build_plan (p->boost_ev, p->boost_range, p->protect_ev, &boost);
    auto tc = bind (t->tc_lut);
    submit (kernels::spektra_expose, input, tc, t->tc_n, t->m_in[0][0],
            t->m_in[0][1], t->m_in[0][2], t->m_in[1][0], t->m_in[1][1],
            t->m_in[1][2], t->m_in[2][0], t->m_in[2][1], t->m_in[2][2],
            t->ev_scale, boost.raw_x0, boost.xmax, boost.inv_max, boost.a,
            boost.scale, boost.ext, boost.slope, image);

    sf_diffusion_plan plan;
    if (p->diffusion_on && p->diffusion_scale > 0.f
        && sf_diffusion_build_plan (p->diffusion_filter_family,
                                    p->diffusion_strength, p->diffusion_warmth,
                                    &plan))
      diffusion (&plan, p->diffusion_scale);
    if (!p->halation_on)
      return;
    if (p->scatter_amount > 0.f)
      {
        const float amount = fminf (p->scatter_amount, 1.f);
        const double scale = fmax (p->scatter_scale, 1e-3) / pixel_um;
        sf_bank bank
            = { .n = 4,
                .sharp = { 1.f - amount, 1.f - amount, 1.f - amount } };
        for (int c = 0; c < 3; ++c)
          {
            const double core
                = fmin (t->scatter_core_um[c], SF_SCATTER_CORE_CLAMP_UM);
            const double tail
                = fmin (t->scatter_tail_um[c], SF_SCATTER_TAIL_CLAMP_UM);
            const float weight = float (t->scatter_tail_weight[c]);
            bank.sigma[0][c] = float (scale * core);
            bank.weight[0][c] = amount * (1.f - weight);
            for (int i = 0; i < 3; ++i)
              {
                bank.sigma[i + 1][c] = float (scale * tail * tail_radius[i]);
                bank.weight[i + 1][c]
                    = amount * weight * float (tail_weight[i]);
              }
          }
        apply_bank (image, next, &bank, filter::scatter);

        advance ();
      }
    if (p->halation_amount > 0.f)
      {
        const double sigma
            = fmin (t->halation_first_sigma_um, SF_HALATION_FIRST_SIGMA_UM)
              * fmax (p->halation_scale, 1e-3) / pixel_um;
        sf_bank bank = { .n = 3 };
        for (int c = 0; c < 3; ++c)
          {
            const float amount
                = float (t->halation_strength[c] * p->halation_amount);
            bank.sharp[c] = 1.f / (1.f + amount);
            for (int i = 0; i < 3; ++i)
              {
                bank.sigma[i][c] = float (sigma * sqrt (i + 1.));
                bank.weight[i][c]
                    = bank.sharp[c] * amount / (1.75f * (1 << i));
              }
          }
        apply_bank (image, next, &bank, filter::bloom);
        advance ();
      }
  }
  void
  develop ()
  {
    auto *t = tables;
    const bool active = t->couplers_active && p->couplers_amount > 0.f;

    plane correction = image;
    if (active)
      {
        auto curves = bind (t->curves_norm);
        submit (kernels::spektra_inhibitor, image, curves, t->raw_scale,
                t->le0, t->inv_le_step, t->couplers_donor_lm,
                t->couplers_donor_K[0], t->couplers_donor_K[1],
                t->couplers_donor_K[2], t->couplers_donor_Dref[0],
                t->couplers_donor_Dref[1], t->couplers_donor_Dref[2],
                t->film_positive, t->film_dmax[0], t->film_dmax[1],
                t->film_dmax[2], t->couplers_M[0][0], t->couplers_M[0][1],
                t->couplers_M[0][2], t->couplers_M[1][0], t->couplers_M[1][1],
                t->couplers_M[1][2], t->couplers_M[2][0], t->couplers_M[2][1],
                t->couplers_M[2][2], next);

        const float w = t->coupler_tail_w;
        const float pixel = fmaxf (pixel_um, 1e-3f);
        sf_bank bank = { .n = w > 0.f ? 4 : 1 };
        for (int c = 0; c < 3; ++c)
          {
            bank.sigma[0][c] = t->coupler_diff_um / pixel;
            bank.weight[0][c] = 1.f - w;
            for (int i = 0; i < 3; ++i)
              {
                bank.sigma[i + 1][c]
                    = float (tail_radius[i]) * (t->coupler_tail_um / pixel);
                bank.weight[i + 1][c] = w * float (tail_weight[i]);
              }
          }
        correction = aux;
        apply_bank (next, correction, &bank, filter::inhibitor);
      }
    auto film = bind (active ? t->curves_before : t->curves_norm);
    submit (kernels::spektra_develop, image, film, t->raw_scale, t->le0,
            t->inv_le_step, t->couplers_recv_lm, t->couplers_recv_Kr[0],
            t->couplers_recv_Kr[1], t->couplers_recv_Kr[2],
            t->couplers_recv_cref[0], t->couplers_recv_cref[1],
            t->couplers_recv_cref[2], correction, active, next);
    advance ();
  }
  void
  optics (const float softness, const float radius, const float amount,
          const float *floor_d)
  {
    const float sigma = softness * preview_scale;
    if (sigma >= SF_GAUSS_MIN_SIGMA)
      {
        blur (image, next, std::array{ sigma, sigma, sigma }, filter::optics);

        advance ();
      }
    if (radius <= 0.f || amount <= 0.f)
      return;
    blur (image, term,
          std::array{ radius * preview_scale, radius * preview_scale,
                      radius * preview_scale },
          filter::optics);

    if (floor_d)
      submit (kernels::spektra_recover, image, term, floor_d[0], floor_d[1],
              floor_d[2], amount, next);
    else
      submit (kernels::spektra_mix, image, term, 1.f + amount, 1.f + amount,
              1.f + amount, -amount, -amount, -amount, next);
    advance ();
  }
  void
  grain ()
  {
    auto *t = tables;

    if (!p->grain_on || p->grain_amount <= 0.f)
      return;
    const float scale
        = pixel_um * pixel_um / (SF_GRAIN_REF_UM * SF_GRAIN_REF_UM);
    auto total = bind (t->grain_layer_curve_total);
    submit (kernels::spektra_position, image, total, t->film_bw, aux);

    auto layers = bind (t->grain_layer_curve);
    plane acc = image;
    for (int i = 0; i < t->grain_n_sublayers; ++i)
      {
        std::array<float, 3> count;
        std::array<float, 3> sigma;
        for (int c = 0; c < 3; ++c)
          {
            count[c] = t->grain_layer_npart[i][c] * scale;
            const float density
                = t->grain_layer_dmax[i][c] / fmaxf (count[c], 1e-6f);
            sigma[c] = SF_GRAIN_DYE_BLUR_UM * p->grain_dye_cloud
                       * sqrtf (fmaxf (density, 0.f)) * preview_scale;
          }
        if (t->film_bw)
          sigma[0] = sigma[2] = sigma[1];
        submit (kernels::spektra_particle, aux, layers, i, t->film_bw, salt,
                t->grain_layer_dmin[i][0], t->grain_layer_dmin[i][1],
                t->grain_layer_dmin[i][2], t->grain_layer_dmax[i][0],
                t->grain_layer_dmax[i][1], t->grain_layer_dmax[i][2], count[0],
                count[1], count[2], t->grain_uniformity[0],
                t->grain_uniformity[1], t->grain_uniformity[2], next);
        // each layer has its own dye cloud. Only its blurred draw enters the
        // sum
        blur (next, next, sigma, filter::dye);
        plane dst = i % 2 ? term : sum;
        submit (kernels::spektra_mix, acc, next, i > 0, i > 0, i > 0, 1.f, 1.f,
                1.f, dst);
        acc = dst;
      }

    submit (kernels::spektra_grain, image, acc, t->film_bw, t->grain_dmin[0],
            t->grain_dmin[1], t->grain_dmin[2], p->grain_amount, next);

    advance ();
    return optics (
        p->grain_blur_base * fmaxf (p->grain_blur, SF_GRAIN_BLUR_MIN),
        p->grain_usm_sigma, p->grain_usm_amount, t->grain_dmin.data ());
  }
  void
  spectral (sf_spectral_lut *lut, const bool print, const bool linear)
  {
    const int n = tables->steps;

    auto values = bind (lut->values);
    auto sx = bind (lut->sx);
    auto sy = bind (lut->sy);
    auto sz = bind (lut->sz);
    auto low = bind (lut->low);
    auto high = bind (lut->high);
    submit (kernels::spektra_spectral, image, values, sx, sy, sz, low, high, n,
            lut->base[0], lut->base[1], lut->base[2], lut->inverse[0],
            lut->inverse[1], lut->inverse[2], tables->log10_print_exposure,
            print, linear, next);
    advance ();
  }
  void
  print_paper ()
  {
    auto *t = tables;

    if (p->scan_film)
      return;
    sf_diffusion_plan plan;
    const bool diffuse
        = p->print_diffusion_on && p->print_diffusion_scale > 0.f
          && sf_diffusion_build_plan (p->print_diffusion_filter_family,
                                      p->print_diffusion_strength,
                                      p->print_diffusion_warmth, &plan);
    // keep log exposure unless an optical filter needs linear light
    spectral (&t->enlarger, true, diffuse);
    if (diffuse)
      diffusion (&plan, p->print_diffusion_scale);

    auto curves = bind (t->print_curves);
    submit (kernels::spektra_print, image, curves, t->le0, t->inv_le_step,
            diffuse, next);
    advance ();
  }
  void
  scan ()
  {
    auto *t = tables;

    spectral (&t->scanner, false, true);

    const bool glare = !p->scan_film && p->glare_percent > 0.f;
    if (glare)
      {
        const float variance
            = logf (1.f + SF_GLARE_ROUGHNESS * SF_GLARE_ROUGHNESS);
        submit (kernels::spektra_glare, salt, p->glare_percent * .01f,
                sqrtf (variance), -.5f * variance, t->glare_xyz[0],
                t->glare_xyz[1], t->glare_xyz[2], aux);
        blur (aux, aux,
              std::array{ SF_GLARE_BLUR_PX * preview_scale,
                          SF_GLARE_BLUR_PX * preview_scale,
                          SF_GLARE_BLUR_PX * preview_scale },
              filter::dye);
      }
    submit (kernels::spektra_scan, image, glare ? aux : image,
            p->output_luminance_boost, t->scan_bw_on, t->scan_bw_m,
            t->scan_bw_q, glare, t->m_out[0][0], t->m_out[0][1],
            t->m_out[0][2], t->m_out[1][0], t->m_out[1][1], t->m_out[1][2],
            t->m_out[2][0], t->m_out[2][1], t->m_out[2][2], next);

    advance ();
    if (!t->cmax_table.empty ())
      {
        auto limit = bind (t->cmax_table);
        submit (kernels::spektra_compress, image, limit, t->cmax_nl,
                t->cmax_nh, t->rgb_to_lms[0][0], t->rgb_to_lms[0][1],
                t->rgb_to_lms[0][2], t->rgb_to_lms[1][0], t->rgb_to_lms[1][1],
                t->rgb_to_lms[1][2], t->rgb_to_lms[2][0], t->rgb_to_lms[2][1],
                t->rgb_to_lms[2][2], t->oklab_m2[0][0], t->oklab_m2[0][1],
                t->oklab_m2[0][2], t->oklab_m2[1][0], t->oklab_m2[1][1],
                t->oklab_m2[1][2], t->oklab_m2[2][0], t->oklab_m2[2][1],
                t->oklab_m2[2][2], t->oklab_m2inv[0][0], t->oklab_m2inv[0][1],
                t->oklab_m2inv[0][2], t->oklab_m2inv[1][0],
                t->oklab_m2inv[1][1], t->oklab_m2inv[1][2],
                t->oklab_m2inv[2][0], t->oklab_m2inv[2][1],
                t->oklab_m2inv[2][2], t->lms_to_rgb[0][0], t->lms_to_rgb[0][1],
                t->lms_to_rgb[0][2], t->lms_to_rgb[1][0], t->lms_to_rgb[1][1],
                t->lms_to_rgb[1][2], t->lms_to_rgb[2][0], t->lms_to_rgb[2][1],
                t->lms_to_rgb[2][2], next);

        advance ();
      }
    return optics (p->scan_blur, p->scan_usm_sigma, p->scan_usm_amount,
                   nullptr);
  }
};
}
}
float
film::match_white (const pinned_asset &asset, spektrafilm_settings p,
                   dt_colorspaces_color_profile_type_t working,
                   std::array<float, 3> rgb, bool scale)
{
  // the pre-compression picker measures uncompressed light, both omit spatial
  // effects
  p.halation_on = p.diffusion_on = p.print_diffusion_on = p.grain_on = false;
  p.scan_blur = p.scan_usm_amount = p.glare_percent = p.boost_ev = 0;
  if (!scale)
    p.gamut_compress = false;
  auto tables = prepare (asset, p, working_profile (working));
  if (!tables)
    throw std::invalid_argument ("film pack contains no papers");
  auto &t = *tables;
  const pixel_rect bounds{ 0, 0, 1, 1 };
  auto sample = image_buffer::allocate (
      bounds, { color_model::rgb, channel_role::alpha });
  for (int c = 0; c < 3; ++c)
    sample (0, 0, c) = rgb[c];
  sample (0, 0, 3) = 1.f;
  const auto lightness = [&] (float boost)
    {
      p.output_luminance_boost = boost;
      return on_host (
                 [&] (device_chain &chain)
                   {
                     render r{ chain, &p, &t, bounds, 1.f, 1.f, 0 };
                     r.expose (sample);
                     r.develop ();
                     r.print_paper ();
                     r.scan ();
                     auto out = chain.array<float> ({});
                     const auto &m = t.rgb_to_lms;
                     chain.submit (kernels::spektra_lightness, r.image,
                                   m[0][0], m[0][1], m[0][2], m[1][0], m[1][1],
                                   m[1][2], m[2][0], m[2][1], m[2][2],
                                   t.oklab_m2[0][0], t.oklab_m2[1][0],
                                   t.oklab_m2[2][0], out);
                     return out;
                   })
          ->data ()[0];
    };
  if (scale)
    {
      const float L = lightness (p.output_luminance_boost);
      if (!(L > 1e-6f))
        return 4.f;
      const float ratio = .995f / L;
      return std::clamp (ratio * ratio * ratio, .5f, 4.f);
    }
  float lo = .5f, hi = 4.f;
  for (int i = 0; i < 20; ++i)
    {
      const auto mid = std::sqrt (lo * hi);
      (lightness (mid) < .97f ? lo : hi) = mid;
    }
  return std::sqrt (lo * hi);
}
image_buffer
spektrafilm (device_chain &chain, const image_buffer &input,
             const spektrafilm_settings &p, const operation_context &context)
{
  if (!p.pack)
    return input;
  auto tables = film::prepare (context.assets->at (*p.pack), p,
                               working_profile (context.working));
  if (!tables)
    return input;
  auto bounds = input.bounds ();
  auto edge
      = std::max (context.frame.bounds.width, context.frame.bounds.height);
  uint32_t salt = 0;
  for (auto byte : context.source.bytes)
    salt = film::_grain_hash (salt ^ byte);
  film::render r{ chain,
                  &p,
                  &*tables,
                  bounds,
                  p.film_format_mm * 1000.f / edge,
                  float (std::min (input.grid ().scale, 1.0)),
                  salt };
  r.expose (input);
  r.develop ();
  r.grain ();
  r.print_paper ();
  r.scan ();
  return invoke_image (chain, bounds, input.format (), input.grid (),
                       kernels::spektra_finish, input, r.image,
                       p.output_scale);
}
}
