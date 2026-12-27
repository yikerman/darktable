/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "catalog/edit_presets.h"
#include "tests/unit/RECORDS/state.h"
#include "tests/unit/support/edits.h"
#include "tests/unit/support/host.h"
#include "tests/unit/support/render.h"

#include <cmath>
#include <iostream>

using namespace dt;
using cases::check;

int
main ()
{
  const auto &spec = operation ("colorbalance");
  edit photo{};
  photo.stack = { { { 12 }, defaults ("colorbalance"), false },
                  { { 14 }, defaults ("colorbalance"), false } };
  auto root = cases::valid (photo);
  for (int i = 0; i < 2; ++i)
    {
      const auto &preset = spec.presets.at (1 - i);
      const auto target = photo.stack[i].id;
      root = checked (
          apply_preset (*root, target, builtin_preset (spec, preset)));
      const auto &item = root->stack[i];
      check (item.enabled && item.mode == DEVELOP_BLEND_AVERAGE);
      const auto &group = root->masks.at (*item.coverage);
      check (group.producer == target && group.refine.feather == 250
             && group.refine.from == guide::input && group.refine.blur == 2
             && std::abs (group.refine.contrast - (i ? 0.f : .09f)) < 1e-6f);
      const auto &members = std::get<mask_group> (group.value).members;
      check (members.size () == (i ? 5 : 4));
      const auto &hue = std::get<parametric> (
          root->masks.at (members.back ().child).value);
      check (hue.component == mask_channel::lab_hue
             && hue.bands[0].invert == bool (i) && hue.bands[1].enabled == !i);
    }

  // centers of the same CIELAB stripes after both presets and their migrated
  // masks, measured with 568e41788a src/develop/blend.c:1006
  using triple = std::array<float, 3>;
  constexpr std::array samples{ triple{ 50, 0, 0 },   triple{ 25, 20, 0 },
                                triple{ 75, 20, 0 },  triple{ 50, 40, 0 },
                                triple{ 50, 0, 20 },  triple{ 50, 0, -20 },
                                triple{ 50, -20, 0 }, triple{ 36, -10, -6 } };
  constexpr std::array expected{ triple{ 49.3391f, -.0301f, -.1326f },
                                 triple{ 24.0327f, 21.5127f, 1.0550f },
                                 triple{ 76.0038f, 19.7260f, .7188f },
                                 triple{ 50.7203f, 40.1215f, 1.1004f },
                                 triple{ 50.5483f, 1.2997f, 20.1740f },
                                 triple{ 47.9526f, -1.3524f, -19.7117f },
                                 triple{ 48.2820f, -19.9687f, -.9526f },
                                 triple{ 34.6126f, -10.9818f, -6.8031f } };
  constexpr pixel_rect bounds{ 0, 0, 128, 128 };
  auto input = image_buffer::allocate (
      bounds, { color_model::lab, channel_role::alpha });
  for (int y = 0; y < 128; ++y)
    for (int x = 0; x < 128; ++x)
      {
        for (int c = 0; c < 3; ++c)
          input (x, y, c) = samples[x / 16][c];
        input (x, y, 3) = 1;
      }
  const pinned_source source (std::array<std::uint8_t, 1>{ 0 });
  edit image = *root;
  image.source = source.id ();
  const auto decoded = cases::rgb_original (
      image.source, cases::lab_to_rgb (input, photo.working));
  revision_resources owned;
  owned.originals.emplace (source.id (), source);
  const auto request
      = capture_request (cases::valid (image), owned, { bounds });
  const auto result = cases::rgb_to_lab (
      evaluate_photo (request, decoded).pixels, photo.working);
  float maximum = 0;
  for (int i = 0; i < 8; ++i)
    {
      for (int c = 0; c < 3; ++c)
        {
          const auto value = result (16 * i + 8, 64, c);
          std::cout << value << ' ';
          check (std::isfinite (value));
          maximum = std::max (maximum, std::abs (value - expected[i][c]));
        }
      std::cout << '\n';
    }
  std::cout << "maximum absolute error " << maximum << '\n' << std::flush;
  // coefficient and guide differ at transitions. the reference blends and
  // feathers in Lab, while the edit uses linear RGB
  check (maximum < 1.5f);

  // on a constant patch the filter preserves coverage. recover the candidate
  // from the measured Lab average and opacity, then average in XYZ instead
  constexpr std::array linear{ triple{ 24.01676f, 22.521444f, 1.557488f },
                               triple{ 76.455072f, 19.693335f, 1.013188f },
                               triple{ 50.577418f, 40.092469f, .884255f },
                               triple{ 50.631169f, 1.530631f, 20.206952f },
                               triple{ 48.052878f, -1.221058f, -19.714943f },
                               triple{ 48.060798f, -19.987286f, -1.058433f },
                               triple{ 34.329657f, -11.171648f, -6.976778f } };
  constexpr std::array alpha{ .624221f, .624221f, .546687f, .624221f,
                              .860965f, .860965f, .943331f };
  float flat_error = 0, mask_error = 0;
  for (std::size_t i = 0; i < linear.size (); ++i)
    {
      for (int y = 0; y < 128; ++y)
        for (int x = 0; x < 128; ++x)
          for (int c = 0; c < 3; ++c)
            input (x, y, c) = samples[i + 1][c];
      const auto flat = cases::rgb_original (
          image.source, cases::lab_to_rgb (input, photo.working));
      render_options options{ bounds };
      options.plane = image.stack[i < 4 ? 1 : 0].coverage;
      const auto evaluated = evaluate_photo (
          capture_request (cases::valid (image), owned, options), flat);
      const auto measured
          = cases::rgb_to_lab (evaluated.pixels, photo.working);
      const auto opacity = evaluated.plane.value () (64, 64);
      std::cout << "opacity " << opacity << ", Lab ";
      mask_error = std::max (mask_error, std::abs (opacity - alpha[i]));
      for (int c = 0; c < 3; ++c)
        {
          std::cout << measured (64, 64, c) << ' ';
          flat_error = std::max (
              flat_error, std::abs (measured (64, 64, c) - linear[i][c]));
        }
      std::cout << '\n';
    }
  std::cout << "flat maximum " << flat_error << ", coverage " << mask_error
            << '\n'
            << std::flush;
  check (mask_error < .002f && flat_error < .02f);
}
