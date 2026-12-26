/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include <algorithm>
#include <charconv>
#include <cmath>
#include <string>
#include <string_view>

namespace dt::bauhaus
{
// common/calculator.c:225-314 treats powers as left associative and
// gives unary minus higher precedence
inline double
calculate (double x, std::string text)
{
  std::erase (text, ' ');
  std::ranges::replace (text, ',', '.');
  if (text == "++")
    return x + 1;
  if (text == "--")
    return x - 1;
  std::string_view rest = text;
  auto take = [&] (char token)
    {
      if (!rest.starts_with (token))
        return false;
      rest.remove_prefix (1);
      return true;
    };
  auto parse = [&] (this auto &self, int level) -> double
    {
      constexpr std::string_view operators[] = { "+-", "*/%:", "^" };
      if (level == 3)
        {
          if (take ('-'))
            return -self (3);
          if (take ('+'))
            return self (3);
          if (take ('x') || take ('X'))
            return x;
          if (take ('('))
            {
              const double v = self (0);
              return take (')') ? v : NAN;
            }
          double v;
          const auto result
              = std::from_chars (rest.data (), rest.data () + rest.size (), v,
                                 std::chars_format::fixed);
          if (result.ec != std::errc{})
            return NAN;
          rest.remove_prefix (result.ptr - rest.data ());
          return v;
        }
      double v = self (level + 1);
      while (!rest.empty () && operators[level].contains (rest.front ()))
        {
          const auto op = rest.front ();
          rest.remove_prefix (1);
          const double r = self (level + 1);
          switch (op)
            {
            case '+':
              v += r;
              break;
            case '-':
              v -= r;
              break;
            case '*':
              v *= r;
              break;
            case '/':
              v /= r;
              break;
            case '%':
              v = std::fmod (v, r);
              break;
            case ':':
              v = std::max (v, r) / std::min (v, r);
              break;
            case '^':
              v = std::pow (v, r);
              break;
            }
        }
      return v;
    };
  const double value = parse (0);
  return rest.empty () ? value : NAN;
}
}
