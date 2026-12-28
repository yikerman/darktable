/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "codecs/input.h"
#include "ir/edit_codec.h"
#include "ops/ashift/fit.h"
#include "ops/crop/settings.h"
#include "ops/flip/settings.h"
#include "ops/lens/settings.h"
#include "ops/liquify/settings.h"
#include "runtime/dispatch.h"
#include "tests/unit/OP_crop/labels.h"

using namespace dt;
using namespace dt::ops;
using cases::check;

namespace
{
constexpr instance_id perspective{ 3 }, liquify{ 4 };
constexpr ashift_line original{ .375f, .25f, .625f, .75f,
                                control_space::original };

void
_preview ()
{
  const cases::labels photo (128, 96);
  const ashift_settings turn{ .rotation = 90, .cl = .25f, .cr = .75f };
  const auto image = photo.photo ({ { perspective, turn } });
  const auto saved = cases::valid (image);
  render_options options{ .region = { 1, 3, 32, 16 } };
  render_dispatch renderer ({ .edge = 8 });
  for (auto filter : { pixel_filter::bicubic, pixel_filter::bilinear })
    {
      options.filters.warp = filter;
      for (int i = 0; i < 4; ++i)
        {
          const bool full = i % 2;
          options.uncropped
              = full ? std::optional (perspective) : std::nullopt;
          const auto request
              = capture_request (saved, photo.resources, options);
          check (request->closure.root == saved);
          const auto bounds = photo_bounds (image, photo.image, options);
          check (bounds == pixel_rect{ 0, 0, full ? 96 : 48, 128 });
          const edit_projection projection (
              image, perspective, original_frame (photo.image), options);
          const auto point = projection.reverse ({ 12, 7 });
          // a clockwise turn puts the last row on the left. the crop
          // removes the first and last 24 columns of the rotated image
          const int row = full ? 83 : 59;
          check (std::abs (point.x - 7) < 1e-6
                 && std::abs (point.y - row) < 1e-6);
          render_stats stats;
          const auto output
              = renderer.render (request, photo.image, {}, &stats);
          check (stats.reused == (i >= 2));
          check (std::abs (output.pixels (12, 7) - cases::label (7, row))
                 < .01f);
        }
    }
  const auto refused = [&]
    {
      return cases::rejects (
          [&] { capture_request (saved, photo.resources, options); });
    };
  options.purpose = render_purpose::export_file;
  check (refused ());
  options.purpose = render_purpose::preview;
  options.display = display_targets{ bind_target (image.output),
                                     bind_target (image.output) };
  check (refused ());
  options.uncropped.reset ();
  check (photo_bounds (image, photo.image, options).width == 48);
  check (*saved == image);
}

void
_orientations ()
{
  const cases::labels photo (64, 48);
  // avoid rounding ties. a radius of one changes only (20,24),
  // copying (18,24) there before any reorientation
  const liquify_settings warp{ { { .point = { 20.125f / 64, 24.125f / 64 },
                                   .radius = 1.f / 64,
                                   .strength = 4.f / 64,
                                   .coordinates
                                   = control_space::original } } };
  for (auto direction :
       { orientation::horizontal, orientation::vertical, orientation::half,
         orientation::transpose, orientation::left, orientation::right,
         orientation::transverse })
    {
      auto image = photo.photo (
          { { liquify, warp }, { { 1 }, flip_settings{ direction } } });
      const auto after = photo.render (image);
      std::swap (image.stack[0], image.stack[1]);
      const auto before = photo.render (image);
      check (cases::same (before.pixels, after.pixels));
      if (direction == orientation::horizontal)
        check (before.pixels (63 - 20, 24) == cases::label (18, 24));
    }
}

void
_controls ()
{
  cases::labels photo (128, 96);
  const auto frame = original_frame (photo.image);
  const ashift_settings lines{
    .lines = { original },
    .quad = { original, { .5f, .25f, .75f, .75f, control_space::original } }
  };
  const liquify_settings warp{ { { .point = { .375f, .1875f },
                                   .radius = .125f,
                                   .strength = .0625f,
                                   .coordinates
                                   = control_space::original } } };
  auto image
      = photo.photo ({ { { 1 }, crop_settings{ .125f, 0, .875f, 1 } },
                       { { 2 }, flip_settings{ orientation::horizontal } },
                       { perspective, lines },
                       { liquify, warp } });
  const auto saved = encode_edit (cases::valid (image));
  const auto before = controls_before (image, perspective, frame);
  for (const bool quad : { false, true })
    {
      const auto guides = ashift_guides (lines, quad, before);
      const auto &line = guides.front ().line;
      check (guides.size () == (quad ? 4 : 1));
      check (std::abs (line.x1 - 64.f / 96) < 1e-6f && line.y1 == .25f);
      check (std::abs (line.x2 - 32.f / 96) < 1e-6f && line.y2 == .75f);
      const auto back = line.in (control_space::original, before);
      check (std::abs (back.x1 - original.x1) < 1e-6f
             && back.y2 == original.y2);
    }

  // the crop leaves 96 columns. the guide is measured from the edge,
  // the stamp from the first center, so its mirror is 95 - (48 - 16)
  const auto prepared = prepare_photo (photo.request (image), photo.image);
  const auto projected = prepared.plan.stages.back ()
                             .steps.back ()
                             .op.settings.as<liquify_settings> ();
  const auto &node = projected.nodes.front ();
  check (std::abs (node.point * 96.f - warp_point (63, 24)) < 1e-5f);
  check (std::abs (node.radius * 96.f + 16.f) < 1e-5f);
  check (std::abs (node.strength * 96.f + 8.f) < 1e-5f);
  const auto rendered = photo.render (image);
  check (std::abs (rendered.pixels (63, 24) - cases::label (44, 24)) < .01f);
  const auto tiles
      = evaluate_tiled (photo.request (image), photo.image,
                        memory_budget (64 << 20), { 7, 9, false });
  check (cases::same (tiles.pixels, rendered.pixels));
  check (*decode_edit (saved) == image);
  image.stack[0].enabled = image.stack[1].enabled = false;
  check (
      std::abs (photo.render (image).pixels (48, 24) - cases::label (44, 24))
      < .01f);

  // a valid near-pole warp puts the endpoints in the same float.
  // the arc-length step of a Liquify path must stay positive
  const ashift_settings large{ .rotation = 90, .lensshift_v = 1.9454101f };
  image.stack[2].params = large;
  const auto compressed = controls_before (image, liquify, frame);
  const liquify_settings fine{ { { .point = { .75f, .375f },
                                   .radius = 1.f / 65536,
                                   .coordinates
                                   = control_space::original } } };
  const auto radius
      = fine.in (control_space::input, compressed).nodes.front ().radius;
  check (std::abs (radius) > 0 && std::abs (radius) < 1e-8f);

  const auto quad = ashift_guides (
      large, true, controls_before (image, perspective, frame));
  const auto &side = quad.front ().line;
  const auto corner = compressed.convert (
      { side.x1, side.y1 }, control_space::input, control_units::axes);
  check (std::hypot (corner.x - .2, corner.y - .2) < 1e-5);

  image.stack[2].params = lines;
  photo.image.facts.correction = dng_lens{ .warp = { { 1, 0, 0, 0 } } };
  image.stack[0] = {
    { 1 }, lens_settings{ .method = lens_method::metadata, .scale_md = 1.25f }
  };
  const auto scaled = controls_before (image, liquify, frame);
  const liquify_settings curve{ { warp.nodes.front (),
                                  { .segment = warp_segment::curve,
                                    .point = { .625f, .3125f },
                                    .first = { .5f, .375f },
                                    .second = { .5f, .25f },
                                    .coordinates
                                    = control_space::original } } };
  const auto local = curve.in (control_space::input, scaled);
  const auto &end = local.nodes.back ();
  // the lens scales around (64,48), leaving that control fixed
  check (std::abs (end.first * 128.f - warp_point (64, 48)) < 1e-4f);
  check (std::abs (end.second * 128.f - warp_point (64, 28)) < 1e-4f);
  check (std::abs (local.nodes[0].radius * 128.f - 20.f) < 1e-4f);
  check (std::abs (local.nodes[0].strength * 128.f - 10.f) < 1e-4f);
  const auto line = original.in (control_space::input, scaled);
  check (std::abs (line.x1 * 128.f - 43.875f) < 1e-4f);
  check (std::abs (line.in (control_space::original, scaled).x1 - original.x1)
         < 1e-6f);
}

void
_folded_controls ()
{
  const cases::labels photo (64, 48);
  const auto frame = original_frame (photo.image);
  // a strength of 24 moves the center back by 12 pixels. both (32,24)
  // and (20,24) now sample (20,24)
  const liquify_settings fold{
    { { .point = { .5f, .375f }, .radius = 8.f / 64, .strength = 24.f / 64 } }
  };
  auto image = photo.photo (
      { { { 1 }, flip_settings{ orientation::horizontal }, false },
        { { 2 }, fold },
        { perspective, ashift_settings{} },
        { liquify, liquify_settings{} } });
  const auto path = controls_before (image, perspective, frame);
  constexpr ashift_line start{ 32.5f / 64, 24.5f / 48, .5f, .75f };
  constexpr ashift_line end{ .25f, .25f, 32.5f / 64, 24.5f / 48 };
  constexpr ashift_line other{ .125f, .25f, .125f, .75f };
  image.stack[2].params
      = ashift_settings{ .lines
                         = { start.in (control_space::original, path),
                             end.in (control_space::original, path),
                             other.in (control_space::original, path) } };

  constexpr warp_point center{ 32.f / 64, 24.f / 64 };
  constexpr warp_point left{ 20.f / 64, 24.f / 64 };
  const liquify_settings drawn{ {
      { .point = center, .radius = 8.f / 64, .strength = 4.f / 64 },
      { .point = left, .radius = 8.f / 64, .strength = 4.f / 64 },
      { .point = left, .radius = 4.f / 64, .strength = 12.f / 64 },
      { .point = { .125f, .125f }, .radius = .125f, .strength = .0625f },
      { .segment = warp_segment::curve,
        .point = { .75f, .125f },
        .first = center,
        .second = { .625f, .125f } },
      { .segment = warp_segment::curve,
        .point = { .75f, .625f },
        .first = { .875f, .25f },
        .second = center },
      { .point = left, .radius = 12.f / 64, .strength = 4.f / 64 },
  } };
  const auto stored = drawn.in (control_space::original, path);
  check (stored.in (control_space::input, path) == drawn);
  image.stack[3].params = stored;
  auto reopened = *decode_edit (encode_edit (cases::valid (image)));
  for (const bool mirror : { false, true })
    {
      reopened.stack[0].enabled = mirror;
      const auto guides = ashift_guides (
          reopened.stack[2].params.as<ashift_settings> (), false,
          controls_before (reopened, perspective, frame));
      check (guides[0].line == start && guides[1].line == end);
      check (guides[2].line
             == (mirror ? ashift_line{ .875f, .25f, .875f, .75f } : other));
      const auto prepared
          = prepare_photo (photo.request (reopened), photo.image);
      auto expected = drawn;
      if (mirror)
        {
          auto &node = expected.nodes[3];
          node.point = { (63.f - 8) / 64, .125f };
          node.radius = -.125f;
          node.strength = -.0625f;
        }
      check (prepared.plan.stages.back ()
                 .steps.back ()
                 .op.settings.as<liquify_settings> ()
             == expected);
    }
}

void
_legacy ()
{
  operation_values lines = ashift_settings{ .lines = { original } };
  lines.fields.erase ("original_axes");
  std::get<std::vector<operation_record>> (lines.fields.at ("lines"))
      .front ()
      .fields.erase ("coordinates");
  lines.fields.at ("quad")
      = std::vector<float>{ .2f, .3f, .4f, .5f, .6f, .7f, .8f, .9f };
  upgrade_operation (lines, 1);
  check (valid_operation (lines));
  const auto p = lines.as<ashift_settings> ();
  check (!p.original_axes);
  check (p.quad.size () == 2 && p.quad[1].x1 == .6f);
  check (p.lines.front ().coordinates == control_space::input);
  const liquify_settings local{ { { .point = { 20.f / 64, 24.f / 64 },
                                    .radius = 1.f / 64,
                                    .strength = 4.f / 64 } } };
  operation_values nodes = local;
  std::get<std::vector<operation_record>> (nodes.fields.at ("nodes"))
      .front ()
      .fields.erase ("coordinates");
  upgrade_operation (nodes, 1);
  check (nodes == operation_values (local));
  // a v1 stamp stays on input column 20, even on a mirrored photograph
  const cases::labels photo (64, 48);
  const auto image
      = photo.photo ({ { { 1 }, flip_settings{ orientation::horizontal } },
                       { liquify, nodes } });
  check (photo.render (image).pixels (20, 24) == cases::label (63 - 18, 24));
}
}

int
main (int argc, char **argv)
{
  if (argc == 2)
    {
      const auto camera
          = decode_source (present (pinned_source::read (argv[1])));
      const auto &facts = camera.facts;
      const auto lens = resolve_lens ({}, facts, facts.active);
      const auto defaults = ashift_defaults (camera.metadata);
      // X-T4, 16mm with a 24mm equivalent focal length
      check (lens.focal == 16 && defaults.f_length == lens.focal);
      check (facts.crop_factor == 1.5f
             && defaults.crop_factor == facts.crop_factor);
      return 0;
    }
  _preview ();
  _orientations ();
  _controls ();
  _folded_controls ();
  _legacy ();
}
