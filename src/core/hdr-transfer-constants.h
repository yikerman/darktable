/*
 * Copyright (C) 2026 darktable developers.
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#pragma once

#define DT_HDR_NONE 0
#define DT_HDR_PQ 1
#define DT_HDR_HLG_REC2020 2
#define DT_HDR_HLG_P3 3

/* BT.2408 reference white; BT.2100 nominal HLG display, zero black. */
#define DT_HDR_REFERENCE_WHITE_NITS 203.0f
#define DT_HDR_PQ_PEAK_NITS 10000.0f
#define DT_HDR_HLG_PEAK_NITS 1000.0f
/* the PQ peak a target renders for when it names none */
#define DT_HDR_DEFAULT_PEAK_NITS 1000.0f
/* ST 2084, exact in binary32 */
#define DT_HDR_PQ_M1 0.1593017578125f /* 2610 / 16384 */
#define DT_HDR_PQ_M2 78.84375f        /* 2523 / 32 */
#define DT_HDR_PQ_C1 0.8359375f       /* 3424 / 4096 */
#define DT_HDR_PQ_C2 18.8515625f      /* 2413 / 128 */
#define DT_HDR_PQ_C3 18.6875f         /* 2392 / 128 */
#define DT_HDR_HLG_A 0.17883277f
#define DT_HDR_HLG_B 0.28466892f
#define DT_HDR_HLG_C 0.55991073f

// hex literals keep a single binary32 rounding for host and generator code
// the HLG system gamma is 1.2 for a nominal 1000 nit display
#define DT_HDR_PQ_INV_M1 0x1.91c0d6p+2f /* 1 / M1 = 16384 / 2610 */
#define DT_HDR_PQ_INV_M2 0x1.9f9b58p-7f /* 1 / M2 = 32 / 2523 */
#define DT_HDR_PQ_1_MINUS_C1                                                  \
  0x1.5p-3f                          /* 1 - C1 = C2 - C3 = 21 / 128, exact    \
                                      */
#define DT_HDR_PQ_C3_C1 0x1.f3e4p+3f /* C3 C1 = 31993 / 2048, exact */
#define DT_HDR_PQ_C2_MINUS_C3_C1                                              \
  0x1.9d7p+1f /* C2 - C3 C1 = 6615 / 2048, exact */
#define DT_HDR_PQ_PEAK_SCALE                                                  \
  0x1.8a16b4p+5f /* PQ peak / reference white = 10000 / 203 */
#define DT_HDR_PQ_WHITE_SCALE                                                 \
  0x1.4c986p-6f /* reference white / PQ peak = 203 / 10000 */
#define DT_HDR_HLG_SCENE_KNEE                                                 \
  0x1.555556p-4f /* 1 / 12, scene light of signal 0.5 */
#define DT_HDR_HLG_PEAK_SCALE                                                 \
  0x1.3b455cp+2f /* HLG peak / reference white = 1000 / 203 */
#define DT_HDR_HLG_GAMMA_M1 0x1.99999ap-3f /* gamma - 1 = 1 / 5 */
#define DT_HDR_HLG_INV_GAMMA_M1                                               \
  (-0x1.555556p-3f) /* 1 / gamma - 1 = -1 / 6                                 \
                     */
#define DT_HDR_HLG_SCENE_WHITE                                                \
  0x1.0f26fep-2f /* (203 / 1000)^(1 / gamma) = 0.203^(5 / 6) */

/* 1 / C1^M2 as a float pair; C1^M2 = 7.31e-7 is the signal of PQ black */
#define DT_HDR_PQ_BLACK_SCALE 1368071.625f
#define DT_HDR_PQ_BLACK_SCALE_LO -0.040281184f
/* below this signal, 7.1e-7 nits, the decode works relative to black */
#define DT_HDR_PQ_DARK_SIGNAL 1e-4f
