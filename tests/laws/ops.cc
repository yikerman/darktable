/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

// the laws of one registered operation, whose name comes first

#include "tests/laws/op_laws.hpp"

using namespace dt;

int
main (int argc, char **argv)
{
  const auto *spec = argc > 1 ? find_operation (argv[1]) : nullptr;
  if (!spec)
    {
      std::fputs ("the first argument is the name of an operation\n", stderr);
      return 2;
    }
  const auto run = laws::parse_effort ({ argv + 2, argv + argc });
  if (!run)
    return 2;
  const auto *said = laws::statement_for (spec->name);
  const auto found
      = laws::check_operation (*spec, said ? *said : laws::statement{}, *run);
  if (!found)
    return 0;
  std::fprintf (stderr,
                "%s breaks the law '%s'\n  %s\n"
                "  repeat: test_LAWS_OPS %s%s --cases 1 --seed %llu\n",
                spec->name, found->law.c_str (), found->what.c_str (),
                spec->name, laws::argument (run->device),
                (unsigned long long)found->seed);
  return 1;
}
