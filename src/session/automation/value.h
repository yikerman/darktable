/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include <cstdint>
#include <map>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

namespace dt::automation
{
struct value;
using list = std::vector<value>;
using record = std::map<std::string, value, std::less<>>;

// the only data that crosses a transport. JSON and Lua translate it
// losslessly, except that JSON has no representation for text outside UTF-8.
struct value : std::variant<std::nullptr_t, bool, std::int64_t, double,
                            std::string, list, record>
{
  using base = std::variant<std::nullptr_t, bool, std::int64_t, double,
                            std::string, list, record>;
  using base::base;
  value () = default;
  value (std::size_t n) : base (std::int64_t (n)) {}

  template <typename T>
  const T *
  as () const
  {
    return std::get_if<T> (static_cast<const base *> (this));
  }
  bool
  operator== (const value &other) const
  {
    return static_cast<const base &> (*this)
           == static_cast<const base &> (other);
  }
};

value parse_json (std::string_view text);
std::string write_json (const value &v);
}
