/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include <cstdio>
#include <source_location>
#include <string>

namespace dt
{
// a broken contract is a defect in the caller. nothing can handle it, so it
// ends the process with a message before it reads or saves anything wrong
[[noreturn]] inline void
broken_contract (const std::string &what,
                 std::source_location at = std::source_location::current ())
{
  std::fprintf (stderr, "%s:%u: broken contract: %s\n", at.file_name (),
                unsigned (at.line ()), what.c_str ());
  __builtin_trap ();
}

// for a lookup that cannot miss where it is made
template <class T>
const T &
present (const T *found,
         std::source_location at = std::source_location::current ())
{
  if (!found)
    broken_contract ("a required value is missing", at);
  return *found;
}
}
