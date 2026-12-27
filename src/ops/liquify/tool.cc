/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "tool.h"

#include <algorithm>

namespace dt::ops
{
using enum warp_segment;
using enum warp_joint;

warp_hit
warp_pick (const liquify_settings &p, const std::set<std::size_t> &selected,
           warp_point q, float reach)
{
  warp_hit hit;
  for (std::size_t i = 0; i < p.nodes.size (); ++i)
    {
      const auto &n = p.nodes[i];
      const auto test = [&] (warp_handle h, warp_point at, float t = 0)
        {
          if (const float d = std::abs (q - at); d <= reach)
            {
              reach = d;
              hit = { h, i, t };
            }
        };
      if (n.segment != start)
        {
          const auto &a = p.nodes[i - 1];
          if (n.segment == line)
            {
              const auto delta = n.point - a.point;
              if (std::norm (delta) > 0)
                {
                  const float t = ((q - a.point) / delta).real ();
                  if (t > .05f && t < .95f)
                    test (warp_handle::path, a.point + delta * t, t);
                }
            }
          else
            {
              for (int j = 5; j <= 95; ++j)
                test (warp_handle::path, curve_point (a.point, n, j * .01f),
                      j * .01f);
              if (a.joint != autosmooth)
                test (warp_handle::first, n.first);
              if (n.joint != autosmooth)
                test (warp_handle::second, n.second);
            }
        }
      test (warp_handle::radius, n.point + n.radius);
      if (selected.contains (i))
        {
          test (warp_handle::center, n.point + n.center * n.radius);
          test (warp_handle::feather, n.point + n.feather * n.radius);
        }
      test (warp_handle::strength, n.point + n.strength);
      test (warp_handle::knot, n.point);
    }
  return hit;
}

// solve for outgoing Bezier control points. a fixed tangent or a line
// separates two runs of automatic knots (iop/liquify.c:2427-2500)
void
smooth_warps (liquify_settings &p)
{
  struct row
  {
    float left = 0, diagonal = 1, right = 0;
    warp_point value{};
    bool keep = true;
  };
  auto &nodes = p.nodes;
  std::vector<row> rows (nodes.size ());
  for (std::size_t i = 1; i < nodes.size (); ++i)
    {
      const auto &a = nodes[i - 1], &b = nodes[i];
      if (b.segment != curve)
        continue;
      const bool first = a.segment != curve,
                 last
                 = i + 1 == nodes.size () || nodes[i + 1].segment != curve;
      auto &r = rows[i];
      if (a.joint != autosmooth)
        r = { 0, 1, 0, b.first, b.joint != autosmooth };
      else if (b.joint != autosmooth)
        {
          if (!first)
            r = { 1, 4, 0, 4.f * a.point + b.second };
          else if (last)
            r = { 0, 2, 0, a.point + b.second };
          else
            r.value = b.first;
        }
      else if (first && last)
        r = { 0, 3, 0, 2.f * a.point + b.point, false };
      else if (first)
        r = { 0, 2, 1, a.point + 2.f * b.point, false };
      else if (last)
        r = { 2, 7, 0, 8.f * a.point + b.point, false };
      else
        r = { 1, 4, 1, 4.f * a.point + 2.f * b.point, false };
      const auto &prev = rows[i - 1];
      const float m = r.left / prev.diagonal;
      r.diagonal -= m * prev.right;
      r.value -= m * prev.value;
    }
  for (std::size_t i = nodes.size (); i > 1; --i)
    {
      auto &n = nodes[i - 1];
      if (n.segment != curve)
        continue;
      const auto &r = rows[i - 1];
      const bool last = i == nodes.size () || nodes[i].segment != curve;
      n.first = (r.value - (last ? warp_point{} : r.right * nodes[i].first))
                / r.diagonal;
      if (!r.keep)
        n.second = last ? (n.first + n.point) * .5f
                        : 2.f * n.point - nodes[i].first;
    }
}

static void
_mirror (warp_joint joint, warp_point point, warp_point q, warp_point &other)
{
  if (joint == smooth)
    other
        = point + std::polar (std::abs (other - point), std::arg (point - q));
  if (joint == symmetrical)
    other = 2.f * point - q;
}

void
warp_drag (liquify_settings &p, warp_hit hit, warp_point q)
{
  const auto i = hit.index;
  auto &n = p.nodes[i];
  auto *next = i + 1 < p.nodes.size () && p.nodes[i + 1].segment == curve
                   ? &p.nodes[i + 1]
                   : nullptr;
  const auto v = q - n.point;
  switch (hit.handle)
    {
    case warp_handle::knot:
      if (n.segment == curve)
        n.second += v;
      if (next)
        next->first += v;
      n.point = q;
      break;
    case warp_handle::radius:
      if (std::abs (v) >= 1.f / 65536)
        n.radius = v;
      break;
    case warp_handle::center:
      n.center = std::min (1.f, std::abs (v) / std::abs (n.radius));
      break;
    case warp_handle::feather:
      n.feather = std::min (1.f, std::abs (v) / std::abs (n.radius));
      break;
    case warp_handle::strength:
      n.strength = v;
      break;
    case warp_handle::first:
      {
        auto &prev = p.nodes[i - 1];
        n.first = q;
        if (prev.segment == curve)
          _mirror (prev.joint, prev.point, q, prev.second);
        break;
      }
    case warp_handle::second:
      n.second = q;
      if (next)
        _mirror (n.joint, n.point, q, next->first);
      break;
    case warp_handle::path:
    case warp_handle::none:
      break;
    }
}

void
warp_click (liquify_settings &p, warp_hit hit, bool alt)
{
  if (hit.handle == warp_handle::none)
    return;
  const auto i = hit.index;
  auto &n = p.nodes[i];
  if (hit.handle == warp_handle::path)
    {
      const auto &a = p.nodes[i - 1];
      if (alt)
        {
          n.segment = n.segment == line ? curve : line;
          n.joint = autosmooth;
          n.first = (2.f * a.point + n.point) / 3.f;
          n.second = (a.point + 2.f * n.point) / 3.f;
        }
      else if (p.nodes.size () < liquify_settings::limit)
        {
          const auto mix = [t = hit.t] (warp_point a, warp_point b)
            { return a + t * (b - a); };
          auto inserted = mix_warps (a, n, mix (a.point, n.point), hit.t);
          if (n.segment == curve)
            {
              const auto middle = mix (n.first, n.second);
              inserted.first = mix (a.point, n.first);
              inserted.second = mix (inserted.first, middle);
              n.second = mix (n.second, n.point);
              n.first = mix (middle, n.second);
              inserted.point = mix (inserted.second, n.first);
            }
          p.nodes.insert (p.nodes.begin () + i, inserted);
        }
    }
  else if (!alt && hit.handle == warp_handle::strength && n.segment == start)
    n.mode = warp_mode ((int (n.mode) + 1) % 3);
  else if (!alt && hit.handle == warp_handle::knot && n.segment == curve)
    n.joint = warp_joint ((int (n.joint) + 1) % 4);
}

void
warp_delete (liquify_settings &p, warp_hit hit)
{
  auto &nodes = p.nodes;
  auto first = nodes.begin () + hit.index, last = first + 1;
  if (hit.handle == warp_handle::path)
    {
      while (first->segment != start)
        --first;
      while (last != nodes.end () && last->segment != start)
        ++last;
    }
  else if (hit.handle != warp_handle::knot)
    return;
  else if (first->segment == start && last != nodes.end ())
    last->segment = start;
  nodes.erase (first, last);
}
}
