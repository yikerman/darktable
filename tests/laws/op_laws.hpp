/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "ir/edit_binding.h"
#include "tests/laws/options.hpp"

#include <optional>
#include <string>
#include <string_view>

// every registered operation keeps the laws below with any valid settings,
// so a new one has the test LAWS_NAME without a line of code. what a law
// cannot know stands in tests/unit/OP_NAME/laws.cc:
//
//   #include "tests/laws/op_laws.hpp"
//   namespace dt::laws
//   {
//   extern const statement NAME_laws{
//     .half_size = { .03f, "why it is that much" }
//   };
//   }
//
// test_LAWS_OPS NAME --measure --cases 1000 prints the largest differences
// and the seeds they come from. --cases 1 --seed N repeats one of them, and
// prints its settings with --measure
namespace dt::laws
{
struct bound
{
  float limit; // relative to 1, or to larger values
  const char *why;
};

// a reason stands for a law that the operation breaks on purpose. a reason
// that is not needed fails as well
struct statement
{
  // the result at half the size against the result reduced to it, for 95% of
  // the samples of a smooth picture
  bound half_size{ 1e-3f, "a curve bends between two samples" };
  // a window against the same window of the whole
  bound window{ 1e-6f, "the end of a row does not round like its middle" };
  // a device against the host
  bound device{ 4e-4f, "other rounding, and faster functions" };
  // when changing the input by one ulp moves a sample this far, measure
  // rounding across its channel instead of its immediate neighbors
  std::optional<bound> channel_drift{};
  // why a picture has another alpha than the operation got
  const char *alpha = nullptr;
  // why the default settings give the same for different light above white, or
  // below black
  const char *bright = nullptr, *negative = nullptr;
  // why each window needs the complete picture
  const char *everything = nullptr;
  // multiple output points may sample one source at a fold
  const char *folds = nullptr;
  bool (*offers_view) (const typed_settings &, const typed_settings &,
                       input_kind) = nullptr;
};

// what tests/unit/OP_NAME/laws.cc says, or null
const statement *statement_for (std::string_view name);

struct violation
{
  std::string law;
  std::uint64_t seed;
  std::string what; // the smallest settings found, and the sample
};

std::optional<violation> check_operation (const operation_spec &,
                                          const statement &, const effort &);
}
