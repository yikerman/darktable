# Color Harmonizer — Business Logic & Implementation Guide

The `colorharmonizer` IOP resolves the palette and working profile in C.
A [Halide generator](../../../src/halide/colorharmonizer.cc#L17-L29) defines
the pixel arithmetic for both CPU and GPU.

---

## Table of Contents

1. [Overview](#1-overview)
2. [Color Spaces & Why UCS JCH](#2-color-spaces--why-ucs-jch)
3. [Harmony Geometry](#3-harmony-geometry)
4. [RYB ↔ UCS Hue Conversion](#4-ryb--ucs-hue-conversion)
5. [Node Precomputation (`commit_params`)](#5-node-precomputation-commit_params)
6. [Gaussian-Weighted Hue Shift](#6-gaussian-weighted-hue-shift)
7. [Neutral Color Protection](#7-neutral-color-protection)
8. [Per-Node Saturation Control](#8-per-node-saturation-control)
9. [Halide Processing](#9-halide-processing)
10. [Spatial Smoothing](#10-spatial-smoothing)
11. [Auto-Detection Algorithm](#11-auto-detection-algorithm)
12. [File & Line Reference](#12-file--line-reference)

---

## 1. Overview

The Color Harmonizer shifts pixel hues toward a set of "harmony nodes" —
canonical hue positions defined by classic color theory (complementary, triadic,
etc.). The correction is:

- **Perceptual**: operates in darktable UCS JCH, a uniform color space where
  equal angular steps correspond to equal perceived hue differences.
- **Smooth**: uses Gaussian weighting so pixels near a node are strongly
  attracted, pixels between nodes are gently nudged, and pixels far from all
  nodes are barely touched.
- **Chroma-aware**: desaturated (near-gray) pixels are protected from hue
  shifts via a tunable neutral-protection curve.

---

## 2. Color Spaces & Why UCS JCH

### The problem with operating in RGB or HSL

Hue in RGB-derived spaces (HSL, HSV) is non-uniform: a 30° rotation near
orange produces a much larger perceived change than 30° near blue. Shifting
hues in these spaces would produce uneven, artifact-prone corrections.

### darktable UCS JCH

The module converts every pixel to darktable's **Uniform Color Space** JCH
model:

| Component | Meaning | Range |
|-----------|---------|-------|
| **J** | Lightness (perceptual) | 0 → ~1 |
| **C** | Chroma (colorfulness) | 0 → ~2 |
| **H** | Hue angle (radians) | −π → +π |

In this space, equal angular distances produce roughly equal perceived hue
differences, making Gaussian weighting behave predictably.

### Working RGB and JCH

[`_resolve_gamut()`](../../../src/iop/colorharmonizer.c#L198-L206) combines the
working profile matrices with CAT16 adaptation between D50 and D65. It also
resolves the profile's UCS gamut table. [`process_halide()`](../../../src/iop/colorharmonizer.c#L208-L229)
supplies both matrices, the table and the reference white lightness
`Y_to_dt_UCS_L_star(1.f)` to the selected operation.

The [generator](../../../src/halide/colorharmonizer.cc#L73-L95) clamps negative
input RGB values to zero and multiplies by `to_xyz` to obtain D65 XYZ.
The [shared UCS conversions](../../../src/halide/ucs.h#L34-L81) take XYZ to
JCH and back. After correction, `from_xyz` returns the result to working RGB.
Alpha comes directly from the input.

### Normalized hue

Node positions use turns. The generator converts the UCS angle to turns for
the correction and wraps the result before converting back to radians.

```
hue   = (H + π) / (2π)
angle = (shifted − floor(shifted)) × 2π − π
```

---

## 3. Harmony Geometry

### The geometry table

All predefined rules are defined in a single authoritative table in
`color_harmony.h:83`, shared with the vectorscope overlay:

```c
static const struct { int n; float offsets[4]; } table[] = {
  [MONOCHROMATIC]           = { 1, {  0/12  } },
  [ANALOGOUS]               = { 3, { -1/12,  0/12, +1/12 } },
  [ANALOGOUS_COMPLEMENTARY] = { 4, { -1/12,  0/12, +1/12, +6/12 } },
  [COMPLEMENTARY]           = { 2, {  0/12, +6/12 } },
  [SPLIT_COMPLEMENTARY]     = { 3, {  0/12, +5/12, +7/12 } },
  [DYAD]                    = { 2, { -1/12, +1/12 } },
  [TRIAD]                   = { 3, {  0/12, +4/12, +8/12 } },
  [TETRAD]                  = { 4, { -1/12, +1/12, +5/12, +7/12 } },
  [SQUARE]                  = { 4, {  0/12, +3/12, +6/12, +9/12 } },
};
```

Each offset is a fraction of a full turn. 1/12 = 30° in the RYB color wheel
(the same 12-sector wheel used in traditional color theory). The anchor
rotation is added and the result wrapped to [0, 1).

**Why a single table?** Keeping the geometry in one place guarantees that the
guide lines drawn on the vectorscope exactly match the node positions used for
processing. A dual definition would risk subtle angular mismatches.

### Custom mode

When `rule == CUSTOM`, the user provides up to 4 arbitrary hue positions
directly in UCS space. These bypass the geometry table entirely — the
`custom_hue[]` array is used as-is.

---

## 4. RYB ↔ UCS Hue Conversion

### The problem

The harmony geometry is defined in **RYB** (Red-Yellow-Blue) hue space — the
traditional artist's color wheel. But processing happens in **UCS** hue space.
These two spaces have a nonlinear relationship: RYB stretches the warm hues
(yellow through red) and compresses the cool hues (blue through green) relative
to UCS.

### The Gossett piecewise-linear model

The RYB mapping is based on the Gossett paint-mixing model. Six control points
map evenly-spaced RGB hue knots to RYB hue values:

```c
// color_ryb.h:37-41
static const float dt_color_ryb_x_vtx[7] = { 0, 1/6, 2/6, 3/6, 4/6, 5/6, 1 };  // RGB hue
static const float dt_color_ryb_y_vtx[7] = { 0, 1/3, 0.472, 0.611, 0.715, 5/6, 1 };  // RYB hue
```

The path from UCS hue to RYB hue is indirect:

```
UCS hue → gamut-clipped sRGB → linearize → RGB HSV hue → piecewise-linear → RYB hue
```

This chain involves transcendentals (gamma, trig) and is too expensive to run
per-pixel. The solution is a **pair of lookup tables**.

### Precomputed LUTs

Built once in `init_global()` via `_build_hue_luts()`:

```c
// colorharmonizer.c:299-316 (simplified)
// Forward: UCS → RYB (720 entries = 0.5° resolution)
for(int i = 0; i < 720; i++)
  s_ucs_to_ryb_lut[i] = _ucs_hue_to_ryb_hue(i / 720.0f);

// Inverse: RYB → UCS (nearest-neighbor search of the forward table)
for(int j = 0; j < 720; j++) {
  float target = j / 720.0f;
  // find the forward-table entry closest to target
  s_ryb_to_ucs_lut[j] = best_matching_ucs;
}
```

**Why nearest-neighbor for the inverse?** The forward map (UCS→RYB) is
monotonic but non-analytic (it goes through sRGB gamma and HSV extraction).
Inverting it analytically is impractical. The brute-force O(n²) scan is cheap
since it runs exactly once at application startup (720 × 720 = ~518k
comparisons, sub-millisecond on any modern CPU). The resulting table accuracy
(0.5° max error) is more than sufficient for positioning harmony nodes.

### O(1) lookup with linear interpolation

```c
// colorharmonizer.c:277-283
static inline float _ucs_to_ryb_fast(float ucs) {
  const float pos = ucs * 720;
  const int   i0  = (int)pos % 720;
  const int   i1  = (i0 + 1) % 720;
  return _hue_lerp(s_ucs_to_ryb_lut[i0], s_ucs_to_ryb_lut[i1], pos - (int)pos);
}
```

`_hue_lerp` handles circular wraparound (e.g. interpolating between 0.95 and
0.05 across the 0/1 boundary):

```c
static inline float _hue_lerp(float a, float b, float t) {
  if(b - a >  0.5f) b -= 1.0f;
  else if(a - b >  0.5f) a -= 1.0f;
  float r = a + t * (b - a);
  if(r < 0.0f) r += 1.0f;
  return r;
}
```

---

## 5. Node Precomputation (`commit_params`)

[`commit_params()`](../../../src/iop/colorharmonizer.c#L178-L196) stores the
active node count, UCS hues and saturation multipliers in the piece. It also
computes the Gaussian falloff, neutral cutoff and smoothing factor.

For predefined rules, [`get_harmony_nodes()`](../../../src/iop/colorharmonizer.c#L153-L176)
rounds the UCS anchor's RYB rotation to integer degrees, looks up the
vectorscope geometry and converts each resulting RYB angle back to UCS.

**Why convert twice (UCS → RYB → UCS)?** The geometry table defines angular
relationships in RYB space (30° analogous, 180° complementary, etc.) because
that matches the traditional artist's color wheel used in the vectorscope
overlay. The user's anchor hue is stored in UCS, so we must convert to RYB to
apply the geometry offsets, then back to UCS for processing. This round-trip
ensures the processing nodes are exactly aligned with the vectorscope guide
lines.

---

## 6. Gaussian-Weighted Hue Shift

For a pixel of hue `h`, [`corrections()`](../../../src/halide/colorharmonizer.cc#L31-L56)
considers both paths around the circle to each active node. For a node at
`nᵢ`, take the signed displacement `d = nᵢ − h` wrapped to [−0.5, 0.5).
The other path is `d + 1` if `d < 0`, otherwise `d − 1`.

Let `m` be the shortest absolute distance over the active nodes. For each
path `d`, the linear factor `a` blends near ties and the Gaussian controls
how strongly that path attracts the hue.

```
σ         = pull_width × 0.5 / num_nodes
a(d)      = max(1 − (|d| − m) / 0.01, 0)
w(d)      = a(d) × exp(−d² / (2σ²))
hue_shift = Σ(w(d) × d) / Σa(d)
```

The shortest path has `a = 1`. Paths at least 0.01 turns longer contribute
nothing. Dividing by the sum of the linear factors preserves Gaussian
falloff even when only one path contributes. At the midpoint between two
isolated nodes the opposite shifts cancel. The two paths to a single node
also cancel at its antipode, avoiding a jump in hue there.

---

## 7. Neutral Color Protection

Desaturated colors (grays, muted tones, skin highlights) should not be hue-
shifted — they have no meaningful hue, and shifting them introduces color casts
on near-neutral surfaces.

### Math

```
cutoff = neutral_protection³ × 0.03
chroma_weight = chroma / (chroma + cutoff + ε)
```

This is a **smooth hyperbolic ramp** from 0 (fully protected) to 1 (fully
corrected):

| `neutral_protection` | `cutoff` | Effect |
|---|---|---|
| 0.0 | 0 | Zero chroma still gives zero weight |
| 0.5 | 0.00375 | Pastels partially protected |
| 1.0 | 0.03 | Only vivid colors corrected |

The **cubic mapping** (`t³ × 0.03`) distributes the slider's perceptual
response evenly across its range. A linear mapping would concentrate most of
the visible change in the first 20% of slider travel.

### Why `ε = 1e-5`?

Prevents division by zero when `chroma = 0` and `cutoff = 0` (i.e.,
`neutral_protection = 0`). Without it, 0/0 would produce NaN.

The [generator](../../../src/halide/colorharmonizer.cc#L81-L86) applies
neutral protection to both corrections after any spatial smoothing.
Pull strength scales only the hue shift. Here `C` is the original chroma.

```
shifted = hue + hue_shift × pull_strength × chroma_weight
chroma  = max(C × (1 + sat_delta × chroma_weight), 0)
```

---

## 8. Per-Node Saturation Control

Each harmony node has an independent saturation multiplier (`node_saturation[i]`,
range 0–2, default 1.0).

The saturation correction uses the [same path weights](#6-gaussian-weighted-hue-shift)
as the hue shift. For each path, `i` is its destination node.

```
sat_delta = Σ(w(d) × (node_saturation[i] − 1)) / Σa(d)
```

At a tie, opposing hue shifts can cancel while the saturation corrections
still add. Setting every multiplier to 1 makes `sat_delta` zero everywhere.

The [gamut limit](../../../src/halide/colorharmonizer.cc#L88-L94) can still
reduce chroma when the hue changes. At the original lightness, let `B(H)`
be the working profile's chroma boundary at hue `H`.

```
limit = B(angle) × max(1, C / max(B(H), FLT_MIN))
C_out = min(chroma, limit)
```

An in-gamut color stays within the new boundary. An input already outside
the gamut can retain up to its original relative excess.

---

## 9. Halide Processing

The [Halide build](../../pixelpipe_architecture.md#halide-kernels) compiles
[both variants](../../../src/halide/operations.cmake#L36) ahead of time
for the CPU and the platform GPU.
[`process_halide()`](../../../src/iop/colorharmonizer.c#L208-L229) calls one
variant on the selected target.

| Smoothing | Operation | Input required |
|---|---|---|
| Off | `colorharmonizer` | One input pixel per output pixel. Halide inlines the correction map. |
| On | `colorharmonizer_smooth` | The full frame at the requested scale. Halide computes and blurs the two-channel correction map before applying it. |

Both variants use the [RGBA schedule](../../../src/halide/pointwise.h#L21-L37)
for output. It vectorizes within rows and runs rows in parallel on CPU,
or schedules 16 × 16 tiles on GPU.

---

## 10. Spatial Smoothing

The [smoothed variant](../../../src/halide/colorharmonizer.cc#L55-L70)
blurs the signed hue shifts and saturation deltas to soften transitions
across harmony zones. Blurring absolute hue would give the wrong result
near the wrap point. For example, 0.95 and 0.05 turns average to 0.50
arithmetically, half a turn away from their circular midpoint.

The [recursive Gaussian](../../../src/halide/gaussian.h#L33-L81) scans
each axis in both directions. Starting a scan at a viewport edge would
change the result. This is why [`commit_params()`](../../../src/iop/colorharmonizer.c#L185-L195)
requests [the full input domain](../../../src/develop/pixelpipe_hb.c#L1413-L1426)
whenever smoothing is enabled.

```
scale = piece->processed_roi_in.scale / piece->iscale
sigma = smoothing × max(1, pull_width) × max(1.5, 8 × scale)
```

The first two factors are fixed at commit. The callback uses the planned
input scale to [compute the Gaussian coefficients](../../../src/iop/colorharmonizer.c#L213-L218).

---

## 11. Auto-Detection Algorithm

### Goal

Find the predefined harmony rule and anchor hue that already best explain the
image's existing color distribution — i.e., the combination requiring the least
correction.

### Input: Chroma-weighted hue histogram

The [auto-detect button](../../../src/iop/colorharmonizer.c#L990-L995) requests a
preview measurement. On the host, [`_measure_harmony()`](../../../src/iop/colorharmonizer.c#L916-L937)
converts the module input to UCS JCH and adds the chroma of each pixel with
`C > 0.01` to one of 360 hue bins, one per degree.

### Scoring: `_score_harmony()`

For a candidate (rule, anchor_hue):
1. Compute harmony nodes
2. For each histogram bin with energy:
   - Find the maximum Gaussian weight across all nodes (using the same sigma
     formula as the main algorithm with `pull_width = 1.0`)
   - Accumulate `covered += histogram[bin] × max_weight`
3. Return `covered / total` — fraction of chromatic energy within attraction
   zones

### Grid search

```c
for each rule in [monochromatic, ..., square]:    // 9 rules
  for each anchor in [0°, 1°, ..., 359°]:         // 360 steps
    score = _score_harmony(smoothed_histogram, rule, anchor)
    track best
```

After 9 × 360 = 3,240 evaluations, [`_apply_harmony()`](../../../src/iop/colorharmonizer.c#L973-L988)
sets the best rule and anchor and records the edit in history.

### Histogram smoothing

Before scoring, the histogram is smoothed with 3 passes of a circular 3-tap
box filter to suppress noise from individual pixels:

```c
for(int pass = 0; pass < 3; pass++)
  for(int b = 0; b < 360; b++)
    tmp[b] = (smooth[b-1] + smooth[b] + smooth[b+1]) / 3;
```

Three passes of a 3-tap box filter approximate a Gaussian with σ ≈ 1.2 bins
(~1.2°). This prevents a single bright pixel from biasing the detection.

---

## 12. File & Line Reference

| Component | Source |
|---|---|
| Parameters and piece data | [colorharmonizer.c](../../../src/iop/colorharmonizer.c#L71-L92) |
| Harmony geometry table | [color_harmony.h](../../../src/common/color_harmony.h#L77-L103) |
| RYB control points | [color_ryb.h](../../../src/common/color_ryb.h#L37-L41) |
| Hue interpolation and lookup tables | [colorharmonizer.c](../../../src/iop/colorharmonizer.c#L266-L321) |
| Node positions and committed settings | [colorharmonizer.c](../../../src/iop/colorharmonizer.c#L153-L196) |
| Profile binding and kernel selection | [colorharmonizer.c](../../../src/iop/colorharmonizer.c#L198-L229) |
| Correction map and smoothing | [colorharmonizer.cc](../../../src/halide/colorharmonizer.cc#L31-L71) |
| Color conversion, correction and gamut limit | [colorharmonizer.cc](../../../src/halide/colorharmonizer.cc#L73-L95) |
| Harmony score | [colorharmonizer.c](../../../src/iop/colorharmonizer.c#L873-L908) |
| Preview measurement and application | [colorharmonizer.c](../../../src/iop/colorharmonizer.c#L916-L995) |
