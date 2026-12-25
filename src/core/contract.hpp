/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include <cstdio>
#include <expected>
#include <optional>
#include <source_location>
#include <string_view>
#include <utility>

namespace dt
{
// a broken contract is a defect in the caller. nothing can handle it, so it
// ends the process with a message before it reads or saves anything wrong
[[noreturn]] inline void
broken_contract (std::string_view what,
                 std::source_location at = std::source_location::current ())
{
  std::fprintf (stderr, "%s:%u: broken contract: %.*s\n", at.file_name (),
                unsigned (at.line ()), int (what.size ()), what.data ());
  __builtin_trap ();
}

// what the caller owes a function. never for input from outside
constexpr void
pre (bool holds, std::source_location at = std::source_location::current ())
{
  if (!holds)
    broken_contract ("precondition", at);
}

// what a function owes its caller
constexpr void
post (bool holds, std::source_location at = std::source_location::current ())
{
  if (!holds)
    broken_contract ("postcondition", at);
}

// what a value keeps between calls
constexpr void
invariant (bool holds,
           std::source_location at = std::source_location::current ())
{
  if (!holds)
    broken_contract ("invariant", at);
}

// for a lookup that cannot miss where it is made
template <class T>
constexpr const T &
present (const T *found,
         std::source_location at = std::source_location::current ())
{
  if (!found)
    broken_contract ("a required value is missing", at);
  return *found;
}

template <class T>
constexpr T
present (std::optional<T> found,
         std::source_location at = std::source_location::current ())
{
  if (!found)
    broken_contract ("a required value is missing", at);
  return *std::move (found);
}

template <class T, class E>
constexpr T
present (std::expected<T, E> found,
         std::source_location at = std::source_location::current ())
{
  if (!found)
    broken_contract ("a required value is missing", at);
  return *std::move (found);
}
}
