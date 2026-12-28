/*
    This file is part of darktable,
    Copyright (C) 2016-2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ir/edit_codec.h"
#include "ops/ashift/structure.h"
#include "tests/unit/OP_crop/labels.h"
#include "tests/unit/UPGRADE/sample.h"

using namespace dt;
using namespace dt::ops;
using cases::check;

static void
_saved ()
{
  const auto image = decode_edit (
      cases::read_bytes (std::filesystem::path (DT_FIXTURES) / "v2.edit"));
  const auto &item = image->stack.front ();
  check (item.params.as<ashift_settings> ()
         == ashift_settings{ .lensshift_v = .5f,
                             .cropmode = ashift_crop::off,
                             .cl = .125f,
                             .cr = .75f,
                             .ct = .25f,
                             .cb = .875f,
                             .original_axes = false });
  check (*decode_edit (encode_edit (image)) == *image);
  input_facts facts{};
  facts.exif_orientation = 6;
  const operation_frame frame{ { 0, 0, 160, 240 }, 1, &facts };
  check (image.operations ().front ().geometry (frame).bounds
         == output_area{ 0, 0, 124, 150 });
}

static void
_geometry (backend target)
{
  constexpr pixel_rect frame{ 0, 0, 90, 60 };
  constexpr instance_id id{ 1 };
  const cases::labels photo (frame.width, frame.height);
  ashift_settings p{ .rotation = 90, .cropmode = ashift_crop::off };
  const auto turn = present (resolve_ashift (p, frame)).geometry ();
  const auto corner = turn.forward ({ 89, 0 });
  check (std::hypot (corner.x - 59, corner.y - 89) < 1e-8);
  check (std::abs (photo.render (photo.photo ({ { id, p } })).pixels (59, 89)
                   - cases::label (89, 0))
         < .01f);

  p = { .lensshift_v = std::log (2.f),
        .cl = .25f,
        .cr = .75f,
        .ct = .125f,
        .cb = .875f };
  p.lines = { { .2f, .1f, .3f, .9f } };
  p.quad = { { .1f, .2f, .3f, .4f }, { .5f, .6f, .7f, .8f } };
  const auto e = photo.photo ({ { id, p } });
  check (*decode_edit (encode_edit (cases::valid (e))) == e);
  const auto output = photo.render (e);
  // 2:1 vertical keystone gives X=45+(x-45)*4/3/(1+y/60),
  // Y=2y/(1+y/60). the first column of the top row starts at -15
  check (output.pixels.bounds () == pixel_rect{ 0, 0, 59, 45 });
  const auto warp = present (resolve_ashift (p, frame));
  const auto geom = warp.geometry ();
  for (const int u : { 5, 23, 48 })
    for (const int v : { 3, 21, 33 })
      {
        const double y = (v + 7.5) / (2 - (v + 7.5) / 60);
        const double x = 45 + (u + 29.5 - 60) * .75 * (1 + y / 60);
        const auto point = geom.reverse ({ double (u), double (v) });
        check (std::hypot (x - point.x, y - point.y) < 1e-5);
        check (std::abs (output.pixels (u, v) - (1 + x + 100 * y)) < .03);
        check (std::abs (output.pixels (u, v, 3) - .5f) < 1e-5);
      }
  const auto full = ashift_uncropped (p);
  check (full.cl == 0 && full.cr == 1 && full.lensshift_v == p.lensshift_v
         && p.cl == .25f);
  const auto guides = ashift_guides (
      ashift_settings{ .rotation = 11 }, true,
      { tag<space::input> (frame), unchanged (tag<space::input> (frame)) });
  const auto visible
      = present (resolve_ashift ({ .rotation = 11 }, frame)).geometry ();
  const auto top = visible.forward ({ guides[0].line.x1 * frame.width - .5,
                                      guides[0].line.y1 * frame.height - .5 });
  check (std::hypot (top.x + .5 - .2 * visible.bounds.width,
                     top.y + .5 - .2 * visible.bounds.height)
         < 1e-4);
  auto specific = full;
  specific.mode = ashift_lens::specific;
  specific.crop_factor = 1.5f;
  specific.f_length = 24;
  specific.aspect = 2;
  const auto lens = present (resolve_ashift (specific, frame)).geometry ();
  // effective focal length 36, film dimension 12, tan(half shift)=1/3.
  // the resulting 45 degree compression cancels horizontal aspect scaling
  const auto right = lens.forward ({ 60, 0 });
  const auto left = lens.forward ({ 30, 0 });
  check (std::abs (right.x - left.x - 40) < 1e-4);
  check (std::abs (lens.forward ({ 45, 30 }).y - 40 / std::sqrt (2.)) < 1e-4);
  const auto tiled = evaluate_tiled (photo.request (e), photo.image,
                                     memory_budget (64 << 20),
                                     { 7, 9, false, nullptr, target });
  check (cases::same (output.pixels, tiled.pixels, .05f));
  const auto moved
      = present (resolve_ashift (p, { -31, 25, 90, 60 })).geometry ();
  const auto x = geom.reverse ({ 23, 21 }), y = moved.reverse ({ 23, 21 });
  check (std::hypot (x.x - y.x - 31, x.y - y.y + 25) < 1e-7);
  check (!ashift_valid ({ .rotation = 90, .lensshift_v = 2 },
                        { 0, 0, 1600, 900 }));
  // after a quarter turn the top y is -350. its homogeneous weight
  // vanishes when (exp(shift) - 1) * 350 = 900
  const float limit = std::log1p (900.f / 350);
  for (float side : { -1.f, 1.f })
    {
      const ashift_settings test{ .rotation = 90,
                                  .lensshift_v = limit + side * .0001f };
      check (ashift_valid (test, { 0, 0, 1600, 900 }) == (side < 0));
    }
  const auto big = present (resolve_ashift (
      { .rotation = 90, .lensshift_v = 1.1f }, { 0, 0, 1600, 900 }));
  check (double (big.output.width) * big.output.height > 4 * 1600 * 900);
  const auto wide = big.geometry ();
  for (double u : { 0., big.output.width - 1. })
    for (double v : { 0., big.output.height - 1. })
      {
        const auto q = wide.forward (wide.reverse ({ u, v }));
        check (std::hypot (q.x - u, q.y - v) < 1e-5);
      }
}

static void
_fit ()
{
  const pixel_rect b{ 0, 0, 1200, 900 };
  ashift_settings p{ .rotation = 8 };
  const auto largest = ashift_autocrop (p, b);
  check (largest.cl > 0 && largest.cr < 1 && largest.ct > 0 && largest.cb < 1);
  p.cropmode = ashift_crop::original;
  const auto shift = ashift_autocrop (p, b, pixel_point{ .4, .55 });
  check (std::abs (shift.cl + shift.cr - .8) < 1e-5
         && std::abs (shift.ct + shift.cb - 1.1) < 1e-5);
  const auto fit = ashift_autocrop (p, b);
  const auto box = present (resolve_ashift (fit, b)).output;
  check (std::abs (box.width * 3 - box.height * 4) <= 6);
  check (ashift_straighten ({ 0, 0 }, { 5, 1 }) == 0);
  check (std::abs (ashift_straighten ({ 0, 0 }, { 100, 10 }) + 5.71059)
         < .001);
  for (auto axis :
       { ashift_axis::horizontal, ashift_axis::vertical, ashift_axis::both })
    for (bool control : { false, true })
      for (bool mod : { false, true })
        {
          const auto quad = ashift_guides (
              {}, true,
              { tag<space::input> (b), unchanged (tag<space::input> (b)) });
          const auto solution
              = ashift_fit ({}, { b, 1 }, quad, axis, control, mod, false);
          check (solution && std::abs (solution->rotation) < .01f
                 && std::abs (solution->lensshift_v) < .001f);
          check (!ashift_fit ({}, { b, 1 }, {}, axis, control, mod, false));
        }
  const std::array lines{ ashift_guide{ { .1f, .2f, .7f, .28f } },
                          ashift_guide{ { .1f, .5f, .7f, .58f } } };
  const auto straight = ashift_fit (
      {}, { b, 1 }, lines, ashift_axis::horizontal, true, false, false);
  check (straight && std::abs (straight->rotation + 5.71059) < .002);
}

static void
_structure ()
{
  auto rgb = image_buffer::allocate (
      { -3, 4, 180, 120 }, { color_model::rgb, channel_role::alpha });
  for (int y = 4; y < 124; ++y)
    for (int x = -3; x < 177; ++x)
      for (int c = 0; c < 4; ++c)
        rgb (x, y, c) = .1f;
  const memory_budget budget (8 << 20);
  device_stats stats{ backend::cpu };
  device_chain chain (stats, budget, {});
  check (
      ashift_structure (chain, rgb, rgb.bounds (), false, false, false, budget)
          .lines.empty ());
  for (int y = 20; y < 100; ++y)
    for (int x = 24; x < 135; ++x)
      for (int c = 0; c < 3; ++c)
        rgb (x, y, c) = .8f;
  const auto result = ashift_structure (chain, rgb, rgb.bounds (), false,
                                        false, false, budget);
  const auto &rectangle = result.lines;
  check (std::ranges::count (rectangle, true, &ashift_guide::relevant) == 4);
  check (std::ranges::none_of (rectangle, &ashift_guide::selected));
  for (bool detail : { false, true })
    for (bool edges : { false, true })
      {
        const auto found = ashift_structure (chain, rgb, rgb.bounds (), true,
                                             edges, detail, budget);
        const auto &lines = found.lines;
        check (lines.size () >= 4);
        check (std::ranges::any_of (lines,
                                    [] (const auto &l)
                                      {
                                        return l.line.x1 > .11
                                               && l.line.x1 < .19
                                               && l.line.x2 > .11
                                               && l.line.x2 < .19;
                                      }));
      }
}

int
main (int argc, char **argv)
{
  const auto target = argc == 1 ? backend::cpu
                      : std::string_view (argv[1]) == "vulkan"
                          ? backend::vulkan
                          : backend::opencl;
  check (defaults ("ashift").as<ashift_settings> () == ashift_settings{});
  check (!valid_operation (ashift_settings{ .cl = .8f, .cr = .2f }));
  check (!valid_operation (
      ashift_settings{ .lines = std::vector<ashift_line> (51) }));
  const auto lens = ashift_defaults (
      { { "focal_length", "35" }, { "crop_factor", "1.5" } });
  check (lens.f_length == 35 && lens.crop_factor == 1.5f);
  _saved ();
  _geometry (target);
  _fit ();
  _structure ();
}
