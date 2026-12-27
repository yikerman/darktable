/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "core/curve.h"
#include "ir/operation_definition.hpp"

namespace dt
{
template <class T, class Access>
member_of<T>
curve_member (Access access, std::size_t minimum = 2)
{
  return { access,
           [] (const curve_points &points)
             {
               std::vector<float> saved;
               saved.reserve (2 * points.size ());
               for (auto p : points)
                 {
                   saved.push_back (float (p.x));
                   saved.push_back (float (p.y));
                 }
               return saved;
             },
           [minimum] (const std::vector<float> &saved, curve_points &points)
             {
               if (saved.size () % 2 || saved.size () > 2 * max_curve_points)
                 return false;
               points.clear ();
               for (std::size_t i = 0; i < saved.size (); i += 2)
                 points.push_back ({ saved[i], saved[i + 1] });
               return valid_curve_points (points, minimum);
             } };
}

inline std::vector<const char *>
interpolation_choices ()
{
  return { N_ ("cubic spline"), N_ ("centripetal spline"),
           N_ ("monotonic spline") };
}

inline std::vector<const char *>
preserve_color_choices ()
{
  return { N_ ("none"),        N_ ("luminance"), N_ ("max RGB"),
           N_ ("average RGB"), N_ ("sum RGB"),   N_ ("norm RGB"),
           N_ ("basic power") };
}
}
