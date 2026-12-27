/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ops/crop/settings.h"
#include "ops/exposure/settings.h"
#include "tests/unit/support/edits.h"
#include "ui/masks/layouts.h"
#include "ui/masks/outline.hpp"
#include "ui/masks/shape_tool.hpp"
#include <cmath>
#include <cstdio>
#include <source_location>

using namespace dt;
using namespace dt::masks;

static void
_check (bool condition,
        std::source_location at = std::source_location::current ())
{
  if (!condition)
    {
      std::fprintf (stderr, "mask panel failed at %u\n", at.line ());
      std::abort ();
    }
}

int
main ()
{
  constexpr instance_id first{ 1 }, crop{ 2 };
  edit image{};
  image.stack = { { first, exposure_settings{} },
                  { crop, crop_settings{ .125f, .25f, .875f, .75f } } };
  std::int64_t last = 0;
  edit_session session (cases::valid (image));
  edit_events events;
  edit_actions actions (session, events);
  const auto send = [&] (tree &t)
    {
      _check (actions.send (session.id (), t.change)
              == action_result::changed);
      image = *session.current ();
    };
  tree start (image, image.stack.front (), last);
  const auto root = start.root ();
  const auto sub = start.add (root, mask{ first, mask_group{} }).id;
  start.combine (root, DT_MASKS_COMBINE_PRODUCT);
  start.combine (sub, DT_MASKS_COMBINE_DIFFERENCE);
  start.write (sub).name = "border";
  start.write (sub).opacity = .65f;
  send (start);
  const auto preset = decode_layout (encode_layout (groups (image, root)));
  _check (preset
          == layout{ { -1, DT_MASKS_COMBINE_PRODUCT, 1, "" },
                     { 0, DT_MASKS_COMBINE_DIFFERENCE, .65f, "border" } });
  tree restored (image, image.stack.front (), last);
  apply_layout (restored, row{ root }, preset, apply_mode::replace, "");
  send (restored);
  const auto added = rows (image, root).back ().at.id;
  _check (added != sub && groups (image, root) == preset
          && unused (image) == std::set{ sub });
  tree layer (image, image.stack.front (), last);
  stroke polygon{ { { { .25f, .375f }, .01f },
                    { { .75f, .375f }, .01f },
                    { { .75f, .625f }, .01f },
                    { { .25f, .625f }, .01f } },
                  true };
  const auto path = layer.add (added, mask{ first, polygon });
  auto alias = layer.add (added, layer.edge (path));
  _check (layer.edge (alias).combine == DT_MASKS_COMBINE_DIFFERENCE);
  auto copy = layer.unlink (alias);
  _check (path.id != copy.id && layer.read (path.id) == layer.read (copy.id));
  auto link = layer.add (added, layer.edge (path));
  _check (link.id == path.id);
  layer.move (copy, 1);
  layer.change.remove = unused (image);
  send (layer);
  _check (unused (image).empty ());
  const auto &members
      = std::get<mask_group> (image.masks.at (added).value).members;
  _check (members[1].child == path.id && members[2].child == copy.id);
  tree moved (image, image.stack.front (), last);
  const auto lifted = moved.drop ({ copy.id, added, 2 }, { root }, true);
  _check (moved.edge (lifted).combine == DT_MASKS_COMBINE_PRODUCT);
  _check (moved.group (added).members.size () == 2);
  send (moved);
  tree order (image, image.stack.front (), last);
  const auto first_row = order.drop (lifted, { added, root, 0 }, false);
  _check (first_row.index == 0 && first_row.id == copy.id);
  send (order);

  // crop [100,700) x [100,300), then a clockwise quarter turn
  edit_projection projection (image, first,
                              operation_frame{ { 0, 0, 800, 400 }, 1 });
  const auto crop_map = projection.map;
  projection.map = crop_map
                   | transform<space::shown, space::shown>{
                       { 0, 0, 200, 600 },
                       [=] (point_in<space::shown> p) -> point_in<space::shown>
                         {
                           return { 199 - (p.y - crop_map.bounds.y),
                                    p.x - crop_map.bounds.x };
                         },
                       [=] (point_in<space::shown> p) -> point_in<space::shown>
                         {
                           return { p.y + crop_map.bounds.x,
                                    199 - p.x + crop_map.bounds.y };
                         }
                     };
  auto close = [] (mask_point a, mask_point b)
    { return std::hypot (a.x - b.x, a.y - b.y) < 1e-6; };
  for (const double scale : { .75, 2.25 })
    {
      const coordinates view{ projection,
                              { { 0, 0, 200, 600 }, {}, { 15, 45 }, scale } };
      const auto screen = [&] (double x, double y)
        {
          return pixel_point{ 15 + scale * (300 - y), 45 + scale * (x - 100) };
        };
      auto shape = drawn_shape (polygon);
      auto &s = std::get<stroke> (shape);
      const auto knot = locate (shape, view, screen (200, 150)).value ();
      _check (knot.part == grip::node && knot.index == 0);
      drag (shape, knot, projection.bounds, view.normalize (screen (200, 150)),
            view.normalize (screen (280, 175)), {});
      _check (close (s.knots[0].point, { .35f, .4375f }));
      const auto add = screen (440, 162.5);
      const auto line = locate (shape, view, add).value ();
      _check (line.part == grip::segment && line.index == 0);
      auto node = insert (s, line.index, view.normalize (add));
      _check (close (s.knots.at (1).point, { .55f, .40625f }));
      smooth (s, node.index);
      const auto handle
          = locate (shape, view, view.project (*s.knots[1].out)).value ();
      _check (handle.part == grip::outward);
      drag (shape, handle, projection.bounds, *s.knots[1].out,
            view.normalize (screen (500, 130)), {});
      _check (close (*s.knots[1].out, { .625f, .325f })
              && close (*s.knots[1].in, { .475f, .4875f }));
      auto *surface = cairo_recording_surface_create (
          CAIRO_CONTENT_COLOR_ALPHA, nullptr);
      auto *cr = cairo_create (surface);
      trace_shape (cr, shape, projection, view.screen);
      double x, y, r, b;
      cairo_path_extents (cr, &x, &y, &r, &b);
      _check (r > screen (600, 150).x);
      cairo_new_path (cr);
      trace_shape (cr, ellipse{ { .5f, .5f }, .125f, .05f, .4f }, projection,
                   view.screen);
      cairo_path_extents (cr, &x, &y, &r, &b);
      const auto radius = std::hypot (50 * std::sin (.4), 20 * std::cos (.4));
      _check (std::abs (r - x - 2 * radius * scale) < .1);
      cairo_destroy (cr);
      cairo_surface_destroy (surface);
      _check (erase (s, node) && s.knots.size () == 4
              && s.knots[1] == polygon.knots[1]);
    }
}
