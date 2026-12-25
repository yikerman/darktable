/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "catalog/revision.h"
#include "ops/exposure/settings.h"
#include "ops/overlay/settings.h"
#include "runtime/evaluate.h"
#include "tests/unit/support/profile.h"
#include "tests/unit/support/render.h"

#include <fstream>

using namespace dt;

static image_buffer
_patch (float red, float alpha)
{
  auto image = image_buffer::allocate (
      { 0, 0, 1, 1 }, { color_model::rgb, channel_role::alpha });
  image (0, 0, 0) = red;
  image (0, 0, 1) = 0;
  image (0, 0, 2) = 0;
  image (0, 0, 3) = alpha;
  return image;
}

int
main ()
{
  cases::profile paths;
  edit_events events;
  catalog_store store (paths.database);
  const auto path = paths.home / "layer";
  std::ofstream (path) << "layer";
  const auto version
      = *find_version (store, import_source (store, events, path));
  revision_resources resources;
  auto b = std::make_shared<edit> ();
  b->source = version.source;
  b->stack = { { instance_id{ 1 }, exposure_settings{ 1 } },
               { instance_id{ 2 }, exposure_settings{ 2 } } };
  resources.originals.emplace (b->source, pinned_source::read (path));
  const auto other = *save_revision (store, events, version, b, resources);
  resources.revisions.emplace (other, b);
  const pinned_source original (std::array<std::uint8_t, 1>{ 8 });
  resources.originals.emplace (original.id (), original);

  auto a = std::make_shared<edit> ();
  a->source = original.id ();
  a->stack = { { instance_id{ 4 },
                 overlay_settings{ { other, instance_id{ 1 } } } } };
  const auto base = _patch (.25f, .875f), layer = _patch (.5f, .5f);
  const auto load = [&] (const prepared_stage &stage) -> render_input
    { return { stage.key.revision ? layer : base }; };
  const auto shape = cases::rgb_original (a->source, base);
  const auto plan = cases::plan (
      capture_request (a, resources, { { 0, 0, 1, 1 } }), shape);
  if (!remove_version (store, events, version.id))
    return 1;
  const auto before = pinned_source::read (paths.database)->id ();
  resources.revisions.clear ();
  b.reset ();
  const auto result = evaluate_frame (plan, load, 16);
  if (result.pixels (0, 0, 0) != .625f || result.pixels (0, 0, 3) != .875f
      || base (0, 0, 0) != .25f)
    return 2;
  try
    {
      evaluate_frame (plan, load, 15);
      return 4;
    }
  catch (const std::bad_alloc &)
    {
    }

  auto self = std::make_shared<edit> (*a);
  self->stack
      = { { instance_id{ 1 }, exposure_settings{ 1 } },
          { instance_id{ 2 }, exposure_settings{ -1 } },
          { instance_id{ 3 }, overlay_settings{ { {}, instance_id{ 1 } } } } };
  const auto local = cases::plan (
      capture_request (self, resources, { { 0, 0, 1, 1 } }), shape);
  if (evaluate_frame (local, load).pixels (0, 0, 0) != .46875f)
    return 5;
  if (pinned_source::read (paths.database)->id () != before)
    return 6;
}
