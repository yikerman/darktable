/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "core/decoded_image.h"
#include "ir/edit.h"

#include <algorithm>
#include <cmath>
#include <span>
#include <string>

// values for the laws, all of them decided by a seed or by the bytes of a
// fuzzer
namespace dt::laws
{
class dice
{
  std::uint64_t state = 0;
  std::span<const std::uint8_t> bytes{};
  bool seeded = true;

public:
  // sometimes gives numbers and choices that no edit may have
  bool wild = false;

  explicit dice (std::uint64_t seed) : state (seed) {}
  // zeros after the end, which every generator takes as a reason to stop
  explicit dice (std::span<const std::uint8_t> bytes, bool wild)
      : bytes (bytes), seeded (false), wild (wild)
  {
  }

  std::uint32_t next ();

  // from zero to n - 1
  int
  below (int n)
  {
    return int (std::uint64_t (next ()) * std::uint64_t (n) >> 32);
  }
  int
  from (int first, int last)
  {
    return first + below (last - first + 1);
  }
  bool
  one_in (int n)
  {
    return below (n) == n - 1;
  }
  double
  between (double low, double high)
  {
    return low + (high - low) * (next () * 0x1p-32);
  }
  float number (double low, double high);

  template <class T>
  T
  among (std::initializer_list<T> values)
  {
    return values.begin ()[below (int (values.size ()))];
  }
  // of an enum without gaps
  template <class E>
  E
  upto (E last)
  {
    return static_cast<E> (below (int (last) + 1));
  }
};

drawn_shape any_shape (dice &);
mask any_mask (dice &, instance_id producer, std::span<const mask_id> others);

// valid settings that the original has the facts for, whatever the operation
// is. it starts from the initial or default settings and keeps each change
// that the operation accepts. moderate ones stay in the soft range, and most
// of them near the initial ones
operation_values any_settings (dice &, const operation_spec &,
                               const input_facts &, bool moderate = false);
// the same with the last digits of its numbers changed, where that is valid
operation_values other_digits (dice &, const operation_values &);
// fields of a view
operation_fields any_fields (dice &, const parameter_spec &);

// what a decoder says about a picture of this size, or about a sensor whose
// active area has it
input_facts any_facts (dice &, input_kind, int width, int height);

std::string describe (const operation_fields &);
std::string describe (const operation_values &);
}
