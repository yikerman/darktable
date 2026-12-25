/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "pointwise.h"

namespace
{
using namespace Halide;

void
_schedule (const Target &target, auto &output, Var x, Var y)
{
  if (target.has_gpu_feature ())
    {
      Var xi, yi;
      output.gpu_tile (x, y, xi, yi, 16, 16, TailStrategy::GuardWithIf);
    }
  else
    output.parallel (y);
}

// composite straight working RGB on paper before separation. after the
// return from CMYK the extra lane has no defined value and must be replaced.
class PrintPaper : public Generator<PrintPaper>
{
public:
  Input<Buffer<float, 3>> input{ "input" };
  Input<int> composite{ "composite" };
  Output<Buffer<float, 3>> output{ "output" };

  void
  generate ()
  {
    Var x, y, c;
    const Expr opacity = clamp (input (x, y, 3), 0.f, 1.f);
    const Expr sample = input (x, y, c);
    const Expr paper
        = select (opacity == 0.f, 1.f, lerp (1.f, sample, opacity));
    output (x, y, c) = select (c == 3, 1.f, composite != 0, paper, sample);
    dt::schedule_rgba (get_target (), input, output, x, y, c);
  }
};

// a PDF image and its soft mask are separate streams, in network byte order
template <typename T> class PdfSamples : public Generator<PdfSamples<T>>
{
public:
  GeneratorInput<Buffer<T, 3>> input{ "input" };
  GeneratorInput<int> first{ "first" }, swap{ "swap" };
  GeneratorOutput<Buffer<T, 3>> output{ "output" };

  void
  generate ()
  {
    Var x, y, c;
    const Expr sample = input (input.dim (0).min () + x,
                               input.dim (1).min () + y, first + c);
    if constexpr (sizeof (T) == 2)
      output (x, y, c)
          = select (swap != 0, (sample << 8) | (sample >> 8), sample);
    else
      output (x, y, c) = sample;
    dt::interleaved_rgba (input);
    output.dim (0).set_stride (output.dim (2).extent ());
    output.dim (2).set_min (0).set_stride (1);
    output.reorder (c, x, y);
    _schedule (this->get_target (), output, x, y);
  }
};

// OpenJPEG owns each component as a separate plane of 32-bit integers
template <typename T> class Component : public Generator<Component<T>>
{
public:
  GeneratorInput<Buffer<T, 3>> input{ "input" };
  GeneratorInput<int> channel{ "channel" };
  GeneratorOutput<Buffer<int32_t, 2>> output{ "output" };

  void
  generate ()
  {
    Var x, y;
    output (x, y) = cast<int32_t> (
        input (input.dim (0).min () + x, input.dim (1).min () + y, channel));
    dt::interleaved_rgba (input);
    _schedule (this->get_target (), output, x, y);
  }
};
}
HALIDE_REGISTER_GENERATOR (PrintPaper, dt_print_paper)
HALIDE_REGISTER_GENERATOR (PdfSamples<uint8_t>, dt_pdf_u8)
HALIDE_REGISTER_GENERATOR (PdfSamples<uint16_t>, dt_pdf_u16)
HALIDE_REGISTER_GENERATOR (Component<uint8_t>, dt_jp2_u8)
HALIDE_REGISTER_GENERATOR (Component<uint16_t>, dt_jp2_u16)
