/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "dt_hl_exposure_cpu.h"
#include <HalideBuffer.h>

int
main ()
{
  using Halide::Runtime::Buffer;
  auto input = Buffer<float>::make_interleaved (1, 1, 4);
  auto output = Buffer<float>::make_interleaved (1, 1, 4);
  input.fill (0.75f);
  if (dt_hl_exposure_cpu (input, 0.25f, 2.0f, output))
    return 1;
  return output (0, 0, 0) == 1.0f ? 0 : 1;
}
