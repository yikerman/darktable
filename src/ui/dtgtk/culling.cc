/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ui/dtgtk/culling.hpp"

#include <algorithm>
#include <cmath>
#include <numeric>

namespace dt
{
void
tile_view::move (double dx, double dy, int width, int height)
{
  const double mx = width * (zoom - 1) / 2, my = height * (zoom - 1) / 2;
  x = std::clamp (x + dx, -mx, mx);
  y = std::clamp (y + dy, -my, my);
}

void
tile_view::scale (double change, double u, double v, int width, int height,
                  double maximum)
{
  const double old = zoom;
  zoom = std::clamp (zoom + change, 1., std::max (1., maximum));
  move ((x - u * width) * (zoom / old - 1),
        (y - v * height) * (zoom / old - 1), width, height);
}

browse_page
comparison_page (const browse_session &browse, board_view view)
{
  const auto count = std::min (browse.size (), std::size_t (view.size));
  const auto active = browse.anchor ();
  if (view.layout == board_layout::dynamic && browse.selection ().empty ())
    return browse.page (0, 0);
  if (view.restricted && !browse.selection ().empty ())
    {
      auto page = browse.page (0, browse.size ());
      std::erase_if (page.rows, [&] (const browse_row &row)
                       { return !browse.selection ().contains (row.id); });
      if (page.rows.size () > count)
        {
          const auto start
              = std::ranges::find (page.rows, active, &browse_row::id);
          if (start != page.rows.end ())
            page.rows.erase (
                page.rows.begin (),
                std::min (start, page.rows.end () - std::ptrdiff_t (count)));
          page.rows.resize (count);
        }
      page.offset = *browse.position (page.rows.front ().id);
      return page;
    }
  return browse.page (
      active ? std::min (*browse.position (*active), browse.size () - count)
             : 0,
      count);
}

std::vector<tile_placement>
pack_comparison (std::span<const double> aspects, int width, int height)
{
  // a row of equal-height images has aspect ratio equal to the sum
  // of its members' ratios. Maximize the common height in reading order
  const int count = aspects.size ();
  const auto ratio = [&] (int start, int columns)
    {
      const auto row
          = aspects.subspan (start, std::min (count - start, columns));
      return std::accumulate (row.begin (), row.end (), 0.);
    };
  int columns = 1;
  double best = 0;
  for (int n = 1; n <= count; ++n)
    {
      double h = double (height) / ((count + n - 1) / n);
      for (int first = 0; first < count; first += n)
        h = std::min (h, width / ratio (first, n));
      if (h > best)
        {
          columns = n;
          best = h;
        }
    }
  std::vector<tile_placement> result;
  double y = .5 * (height - best * ((count + columns - 1) / columns));
  for (int first = 0; first < count; first += columns)
    {
      double x = .5 * (width - best * ratio (first, columns));
      for (int i = first; i < std::min (first + columns, count); ++i)
        {
          const double next = x + best * aspects[i];
          result.push_back (
              { int (std::round (x)), int (std::round (y)),
                std::max (1, int (std::round (next) - std::round (x))),
                std::max (1, int (std::round (y + best) - std::round (y))) });
          x = next;
        }
      y += best;
    }
  return result;
}
}
