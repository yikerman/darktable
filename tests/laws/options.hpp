/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "ir/backend.h"

#include <charconv>
#include <cstdint>
#include <cstdio>
#include <optional>
#include <span>
#include <string_view>

namespace dt::laws
{
struct effort
{
  std::uint64_t seed = 1;
  int cases = 40;
  backend device = backend::cpu;
  bool measure = false; // only print the largest differences
};

// [opencl|vulkan] [--seed N] [--cases N] [--measure]. says what is wrong
inline std::optional<effort>
parse_effort (std::span<char *const> arguments, effort run = {})
{
  for (std::size_t i = 0; i < arguments.size (); ++i)
    {
      const std::string_view option = arguments[i];
      const auto number = [&] (auto &value)
        {
          if (++i == arguments.size ())
            return false;
          const std::string_view text = arguments[i];
          const auto end = text.data () + text.size ();
          const auto [stop, error]
              = std::from_chars (text.data (), end, value);
          return error == std::errc{} && stop == end;
        };
      if (option == "opencl")
        run.device = backend::opencl;
      else if (option == "vulkan")
        run.device = backend::vulkan;
      else if (option == "--measure")
        run.measure = true;
      else if (!(option == "--seed" && number (run.seed))
               && !(option == "--cases" && number (run.cases)))
        {
          std::fputs ("arguments: [opencl|vulkan] [--seed N] [--cases N] "
                      "[--measure]\n",
                      stderr);
          return {};
        }
    }
  return run;
}

inline const char *
argument (backend device)
{
  return device == backend::cpu      ? ""
         : device == backend::opencl ? " opencl"
                                     : " vulkan";
}
}
