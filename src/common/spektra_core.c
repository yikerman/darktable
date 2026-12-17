/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    darktable is free software: you can redistribute it and/or modify
    it under the terms of the GNU General Public License as published by
    the Free Software Foundation, either version 3 of the License, or
    (at your option) any later version.

    darktable is distributed in the hope that it will be useful,
    but WITHOUT ANY WARRANTY; without even the implied warranty of
    MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
    GNU General Public License for more details.

    You should have received a copy of the GNU General Public License
    along with darktable.  If not, see <http://www.gnu.org/licenses/>.
*/

#include "common/darktable.h"
#include "spektra_core.h"

int sf_gauss_iir_passes(const float sigma,
                        float *const pass_sigma)
{
  if(!(sigma > SF_GAUSS_MAX_IIR_SIGMA))
  {
    *pass_sigma = sigma;
    return 1;
  }
  const float r = sigma / SF_GAUSS_MAX_IIR_SIGMA;
  const int n = (int)ceilf(r * r);
  *pass_sigma = sigma / sqrtf((float)n);
  return n;
}

/* Variance of the reference's Young-van Vliet filter at `sigma`, forward and
   backward sweep together, from the same coefficients dt_gaussian_yvv_coeffs()
   rounds to float, kept in double. For a causal B / (1 - b1 z - b2 z^2 - b3 z^3)
   with S = 1 - b1 - b2 - b3, P = b1 + 2 b2 + 3 b3 and Q = b1 + 4 b2 + 9 b3 the
   impulse response has variance P^2 / S^2 + Q / S; the backward sweep doubles
   it. Matches the measured response of the double-precision recursion to the
   second decimal (5 -> 5.56, 30 -> 32.28, 150 -> 137.88). */
static double _yvv_ref_variance(const double s)
{
  const double q = (s >= 2.5) ? (0.98711 * s - 0.96330) : (3.97156 - 4.14554 * sqrt(1.0 - 0.26891 * s));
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

int sf_wide_blur_plan(const float sigma,
                      const int w,
                      const int h,
                      const int roi_x,
                      const int roi_y,
                      int *const k,
                      float *const sigma_low,
                      int *const lw,
                      int *const lh,
                      int *const ox,
                      int *const oy)
{
  if(!(sigma >= SF_WIDE_BLUR_MIN_SIGMA) || w < 1 || h < 1) return 0;
  const int kk = (int)(sigma / SF_WIDE_BLUR_LOW_SIGMA);
  /* the width the recursive path delivers: n cascaded passes of pass_sigma,
     variances adding */
  float pass_sigma = sigma;
  const int passes = sf_gauss_iir_passes(sigma, &pass_sigma);
  const double target = (double)passes * _yvv_ref_variance((double)pass_sigma);
  const double var = target - ((double)kk * kk - 1.0) / 12.0 - (double)kk * kk / 6.0;
  *k = kk;
  *sigma_low = (float)(sqrt(var) / kk);
  /* offset of the buffer's first pixel inside its block: the grid sits on
     multiples of k in absolute coordinates */
  *ox = ((roi_x % kk) + kk) % kk;
  *oy = ((roi_y % kk) + kk) % kk;
  *lw = (*ox + w - 1) / kk + 1;
  *lh = (*oy + h - 1) / kk + 1;
  return 1;
}

/* Highlight boost (spektrafilm's pre-halation highlight reconstruction). On real
   film the brightest highlights are clipped before they can scatter; this bows the
   response upward above a threshold so blown highlights carry extra energy into the
   halation/scatter that follows. Ported from spektrafilm's boost_highlights:
     raw_x0 = midgray * 2^protect_ev            (threshold; below it, unchanged)
     a      = 28^(1 - boost_range)              (curve sharpness)
     k      = (2^boost_ev - 1) / (e^(a(1-x0)) - a(1-x0) - 1)   (normaliser)
     above x0:  y = x + k*max * (e^(a*dx) - a*dx - 1),  dx=(x-x0)/max
   max is midgray * 2^(protect_ev + SF_BOOST_SPAN_EV), and above it the curve
   continues along its tangent (see sf_boost_plan_t). */
int sf_boost_build_plan(const float boost_ev,
                        const float boost_range,
                        const float protect_ev,
                        sf_boost_plan_t *plan)
{
  if(boost_ev <= 0.0f) return 0;

  /* The reference normalises this curve by max(raw) over the whole frame, so its
     brightest pixel lands exactly boost_ev stops higher. That is a whole-image
     reduction, and this function only ever sees one ROI or one tile: the preview
     pipe's downscale averages specular highlights down, so it measured a lower
     peak and applied a different curve than the export, and a tiled export got a
     different curve in every tile (tiling_callback sets overlap and factor, so
     large images do get tiled).

     Anchor the ceiling to the exposure scale instead. raw_x0 is already defined
     as a number of stops above the film's calibrated middle grey, so defining
     the ceiling the same way makes the whole curve scene-referred and identical
     everywhere. Anchoring it to the film's own shoulder was the other candidate
     and is a trap: the log exposure at 95% of curve excursion ranges from 2.5
     (Velvia) to 272 (Vision3 250D) in raw units across the shipped stocks, which
     would leave the slider nearly inert on negatives and violent on slides.

     The reference's normalisation also bounds dx to 1 - x0, which a fixed
     ceiling does not: anything above xmax would follow the bare exponential,
     overflow float within a few stops and reach the recursive blurs as inf,
     where inf - inf turns whole rows and columns into NaN. Above xmax the curve
     therefore continues along its tangent. */
  const double midgray = 0.184;
  const double rng = fmin(fmax((double)boost_range, 0.0), 1.0);
  const double prot = fmax((double)protect_ev, 0.0);
  const double raw_x0 = midgray * exp2(prot);
  const double maxv = midgray * exp2(prot + SF_BOOST_SPAN_EV);
  const double a = pow(28.0, 1.0 - rng);
  const double dxm = 1.0 - raw_x0 / maxv;
  const double e_m = exp(a * dxm);
  const double denom = e_m - a * dxm - 1.0;
  if(denom <= 0.0) return 0;
  const double gain = exp2((double)boost_ev) - 1.0;
  const double k = gain / denom;
  plan->raw_x0 = (float)raw_x0;
  plan->xmax = (float)maxv;
  plan->inv_max = (float)(1.0 / maxv);
  plan->a = (float)a;
  plan->scale = (float)(k * maxv);
  plan->ext = (float)(gain * maxv);
  plan->slope = (float)(k * a * (e_m - 1.0));
  return 1;
}

/* ---------------- diffusion filter (Black Pro-Mist family) ----------------
 *
 * spektrafilm's diffusion filter is an energy-conserving scatter:
 *   E_out = (1 - p_s) * E_in + p_s * (K_s * E_in)
 * where the per-channel PSF K_s is a sum of radial exponentials grouped into
 * core / halo / bloom. Each exponential exp(-r/lambda)/(2*pi*lambda^2) has
 * per-axis sigma lambda*sqrt(3); we approximate each as a Gaussian of that sigma so
 * the whole PSF becomes a weighted bank of Gaussian blurs summed per channel. The strength->p_s
 * table, geometric lambda progressions, group weights and warmth
 * redistribution are ported exactly from spektrafilm; only
 * the exponential->Gaussian per-component shape is an approximation (a soft
 * diffusion halo is dominated by scale, not tail shape). */

#define SF_DIFFUSION_MAX_COMP 4

typedef struct sf_diff_group_t
{
  double lambda_um;
  double spread;
  int n;
  double alpha; /* bloom only; <=0 = uniform weights */
} sf_diff_group_t;

typedef struct sf_diff_family_t
{
  sf_diff_group_t core, halo, bloom;
  double w_c, w_h, w_b;
  double total_gain; /* family scatter gain in strength->p_s */
  double halo_warmth_base; /* per-family halo warmth bias, added to the
                               user's own warmth slider before redistribution
                               (spektrafilm's DIFFUSION_FILTER_SHAPES
                               halo_warmth_base) */
} sf_diff_family_t;

/* All four families spektrafilm ships, values ported exactly from
   model/diffusion.py's _DIFFUSION_FILTER_SHAPES / _DIFFUSION_FAMILY_TOTAL_GAIN. */
static const sf_diff_family_t SF_FAMILY_GLIMMERGLASS = {
  { 10.0, 1.5, 2, 0.0 }, { 50.0, 2.0, 3, 0.0 }, { 260.0, 2.5, 4, 3.2 },
  0.60, 0.30, 0.10, 0.65, 0.0
};
/* Black Pro-Mist (the app default family). */
static const sf_diff_family_t SF_FAMILY_BPM = {
  { 16.0, 1.5, 2, 0.0 }, { 95.0, 2.0, 3, 0.0 }, { 380.0, 2.5, 4, 3.5 },
  0.40, 0.47, 0.13, 0.75, 0.65
};
/* Classic Pro-Mist. */
static const sf_diff_family_t SF_FAMILY_PRO_MIST = {
  { 14.0, 1.5, 2, 0.0 }, { 150.0, 2.0, 3, 0.0 }, { 650.0, 2.5, 4, 2.9 },
  0.28, 0.42, 0.30, 1.05, 0.40
};
static const sf_diff_family_t SF_FAMILY_CINEBLOOM = {
  { 20.0, 1.5, 2, 0.0 }, { 200.0, 2.0, 3, 0.0 }, { 1000.0, 2.5, 4, 2.5 },
  0.22, 0.30, 0.48, 1.00, 0.85
};
/* Index order must match dt_iop_spektrafilm_diffusion_family_t in spektrafilm.c. */
static const sf_diff_family_t *const SF_DIFF_FAMILIES[4] = {
  &SF_FAMILY_BPM, &SF_FAMILY_GLIMMERGLASS, &SF_FAMILY_PRO_MIST, &SF_FAMILY_CINEBLOOM
};

static const double SF_DIFF_BREAKS[5] = { 0.125, 0.25, 0.5, 1.0, 2.0 };
static const double SF_DIFF_FRAC[5] = { 0.10, 0.20, 0.35, 0.55, 0.75 };
static const double SF_HALO_WARMTH_AXIS[3] = { 1.30, 0.15, -1.45 };

/* strength -> deflected fraction p_s (log2-interpolated table * family gain) */
static double sf_diff_strength_to_ps(double strength,
                                     const sf_diff_family_t *fam)
{
  if(strength <= 0.0) return 0.0;
  const double ls = log2(fmax(strength, 1e-6));
  double base;
  /* Below the first tabulated stop there is nothing to interpolate towards, so
     ramp linearly in strength down to zero instead of holding the table's first
     value. Holding it makes every strength under 1/8 deflect the same tenth of
     the light, and makes the filter jump from off to that tenth the moment the
     value leaves zero -- most visible at large spatial scales, where the tenth
     is spread widest. The ramp meets the table exactly at 1/8, so every
     tabulated stop is unchanged. */
  if(ls <= log2(SF_DIFF_BREAKS[0]))
    base = SF_DIFF_FRAC[0] * strength / SF_DIFF_BREAKS[0];
  else if(ls >= log2(SF_DIFF_BREAKS[4])) base = SF_DIFF_FRAC[4];
  else
  {
    base = SF_DIFF_FRAC[4];
    for(int i = 0; i < 4; i++)
    {
      const double lo = log2(SF_DIFF_BREAKS[i]), hi = log2(SF_DIFF_BREAKS[i + 1]);
      if(ls >= lo && ls <= hi)
      {
        const double t = (ls - lo) / (hi - lo);
        base = SF_DIFF_FRAC[i] + t * (SF_DIFF_FRAC[i + 1] - SF_DIFF_FRAC[i]);
        break;
      }
    }
  }
  return fmin(fmax(base * fam->total_gain, 0.0), 0.99);
}

/* expand a group into (lambda_um[], weight[]) summing to 1; returns count */
static int sf_diff_expand(const sf_diff_group_t *g,
                          const char is_bloom,
                          double lam[SF_DIFFUSION_MAX_COMP],
                          double wgt[SF_DIFFUSION_MAX_COMP])
{
  int n = g->n < 1 ? 1 : (g->n > SF_DIFFUSION_MAX_COMP ? SF_DIFFUSION_MAX_COMP : g->n);
  if(n == 1 || g->spread <= 1.0)
  {
    lam[0] = g->lambda_um;
    wgt[0] = 1.0;
    return 1;
  }
  const double llo = log(g->lambda_um / g->spread), lhi = log(g->lambda_um * g->spread);
  double wsum = 0.0;
  for(int k = 0; k < n; k++)
  {
    lam[k] = exp(llo + (lhi - llo) * k / (n - 1));
    wgt[k] = is_bloom ? pow(lam[k], 2.0 - g->alpha) : 1.0;
    wsum += wgt[k];
  }
  for(int k = 0; k < n; k++) wgt[k] /= wsum;
  return n;
}

/* per-channel halo weights after energy-conserving warmth redistribution */
static void sf_diff_halo_warmth(const double *wgt,
                                int n,
                                double warmth,
                                double out[3][SF_DIFFUSION_MAX_COMP])
{
  if(n < 2)
  {
    for(int c = 0; c < 3; c++)
      for(int k = 0; k < n; k++) out[c][k] = wgt[k];
    return;
  }
  warmth = fmin(fmax(warmth, -1.5), 1.5);
  double g[SF_DIFFUSION_MAX_COMP], gmean = 0.0, tt = 0.0;
  for(int k = 0; k < n; k++)
  {
    g[k] = -1.0 + 2.0 * k / (n - 1);
    gmean += wgt[k] * g[k];
    tt += wgt[k];
  }
  gmean /= tt; /* weighted mean, to re-centre */
  for(int k = 0; k < n; k++) g[k] -= gmean;
  for(int c = 0; c < 3; c++)
  {
    double s = 0.0, raw[SF_DIFFUSION_MAX_COMP];
    for(int k = 0; k < n; k++)
    {
      raw[k] = wgt[k] * (1.0 + warmth * SF_HALO_WARMTH_AXIS[c] * g[k]);
      if(raw[k] < 0.0) raw[k] = 0.0;
      s += raw[k];
    }
    for(int k = 0; k < n; k++) out[c][k] = (s > 0.0) ? raw[k] * (tt / s) : wgt[k];
  }
}

/* Build the shared Gaussian bank (used by both CPU and GPU). */
int sf_diffusion_build_plan(int family,
                            float strength,
                            float halo_warmth,
                            sf_diffusion_plan_t *plan)
{
  plan->n = 0;
  plan->p_s = 0.0f;
  const int nfam = (int)(sizeof(SF_DIFF_FAMILIES) / sizeof(SF_DIFF_FAMILIES[0]));
  const sf_diff_family_t *fam = SF_DIFF_FAMILIES[(family >= 0 && family < nfam) ? family : 0];
  const double p_s = sf_diff_strength_to_ps((double)strength, fam);
  if(p_s <= 0.0) return 0;

  double clam[SF_DIFFUSION_MAX_COMP], cw[SF_DIFFUSION_MAX_COMP];
  double hlam[SF_DIFFUSION_MAX_COMP], hw[SF_DIFFUSION_MAX_COMP];
  double blam[SF_DIFFUSION_MAX_COMP], bw[SF_DIFFUSION_MAX_COMP];
  const int nc = sf_diff_expand(&fam->core, 0, clam, cw);
  const int nh = sf_diff_expand(&fam->halo, 0, hlam, hw);
  const int nb = sf_diff_expand(&fam->bloom, 1, blam, bw);
  double hch[3][SF_DIFFUSION_MAX_COMP];
  /* effective_warmth = family base + user knob, matching
     diffusion_filter_radial_profile()'s own "cfg base + halo_warmth". */
  sf_diff_halo_warmth(hw, nh, fam->halo_warmth_base + (double)halo_warmth, hch);

  /* Moment-matched Gaussian surrogate for one 2D isotropic exponential
     exp(-r/lambda) / (2*pi*lambda^2). That kernel has E[r^2] = 6*lambda^2, and a
     2D Gaussian of per-axis sigma has E[r^2] = 2*sigma^2, so the second moments
     match at sigma = lambda*sqrt(3). (The reference's own exponential surrogate
     agrees: the SF_EXPTAIL_* mixture satisfies sum_k a_k * r_k^2 = 2.988 ~ 3.) */
  const double L2 = 1.7320508075688772; /* sqrt(3) */
  int idx = 0;
  for(int k = 0; k < nc; k++) /* core: channel-independent */
  {
    plan->sigma_um[idx] = (float)(clam[k] * L2);
    plan->wr[idx] = plan->wg[idx] = plan->wb[idx] = (float)(fam->w_c * cw[k]);
    idx++;
  }
  for(int k = 0; k < nh; k++) /* halo: per channel (warmth) */
  {
    plan->sigma_um[idx] = (float)(hlam[k] * L2);
    plan->wr[idx] = (float)(fam->w_h * hch[0][k]);
    plan->wg[idx] = (float)(fam->w_h * hch[1][k]);
    plan->wb[idx] = (float)(fam->w_h * hch[2][k]);
    idx++;
  }
  for(int k = 0; k < nb; k++) /* bloom: channel-independent */
  {
    plan->sigma_um[idx] = (float)(blam[k] * L2);
    plan->wr[idx] = plan->wg[idx] = plan->wb[idx] = (float)(fam->w_b * bw[k]);
    idx++;
  }
  plan->n = idx;
  plan->p_s = (float)p_s;
  return 1;
}
// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on
