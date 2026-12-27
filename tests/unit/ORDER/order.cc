/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ir/edit_order.h"
#include "ops/channelmixerrgb/settings.h"
#include "ops/crop/settings.h"
#include "ops/demosaic/settings.h"
#include "ops/exposure/settings.h"
#include "ops/overlay/settings.h"
#include "ops/rawprepare/settings.h"
#include <limits>

using namespace dt;

// what a change answers. an accepted one becomes the edit
static std::optional<edit_problem>
_after (edit &image, const edit_change &change)
{
  if (!change)
    return change.error ().what;
  image = **change;
  return {};
}

int
main ()
{
  constexpr instance_id upstream{ 60 }, producer{ 30 }, trim{ 5 },
      consumer{ 1 }, self{ 4 }, external{ 2 };
  constexpr mask_id shared{ 5 }, group{ 2 }, leaf{ 3 }, nested{ 4 };
  constexpr std::optional<edit_problem> ok{};

  edit image;
  image.stack
      = { { upstream, exposure_settings{} },
          { producer, exposure_settings{ 1 }, false, group },
          { trim, crop_settings{ .25f, .25f, .75f, .75f } },
          { consumer, exposure_settings{ -1 }, true, group },
          { self, overlay_settings{ { {}, trim } } },
          { external, overlay_settings{ { revision_id{ 19 }, trim } } } };
  image.masks = {
    { shared, { upstream, .5f } },
    { group,
      { producer, mask_group{ { nested, DT_MASKS_COMBINE_REPLACE },
                              { shared, DT_MASKS_COMBINE_DIFFERENCE } } } },
    { leaf, { producer, threshold{ guide::candidate, channel::red, .5f } } },
    { nested, { producer, mask_group{ { leaf, DT_MASKS_COMBINE_REPLACE } } } }
  };
  if (!validate_order (image))
    return 1;
  const edit original = image;
  if (_after (image, move_instance (image, consumer, producer))
          != edit_problem::forward_mask
      || image != original)
    return 2;
  if (_after (image, remove_instance (image, producer))
          != edit_problem::missing_mask
      || image != original)
    return 3;
  if (_after (image, remove_instance (image, trim)) != edit_problem::layer
      || image != original)
    return 4;
  if (_after (image, move_instance (image, trim, self)) != ok
      || _after (image, move_instance (image, trim, consumer)) != ok
      || image != original)
    return 5;

  constexpr instance_id added{ 7 };
  constexpr mask_id extra{ 8 };
  if (_after (image, insert_instance (
                         image, { added, exposure_settings{}, true, extra }))
          != edit_problem::missing_mask
      || image != original)
    return 6;
  if (_after (
          image,
          insert_instance (
              image, { added, exposure_settings{}, true, extra }, {},
              { { extra,
                  { added,
                    mask_group{ { extra, DT_MASKS_COMBINE_REPLACE } } } } }))
          != edit_problem::cyclic_mask
      || image != original)
    return 7;
  if (_after (
          image,
          insert_instance (
              image, { added, exposure_settings{}, true, extra }, upstream,
              { { extra,
                  { added,
                    mask_group{ { shared, DT_MASKS_COMBINE_REPLACE } } } } }))
          != edit_problem::forward_mask
      || image != original)
    return 8;
  if (_after (image, insert_instance (
                         image, { added, exposure_settings{}, true, extra },
                         consumer, { { extra, { added, .8f } } }))
          != ok
      || image.stack[3].id != added
      || _after (image, remove_instance (image, added)) != ok
      || image != original)
    return 9;

  if (_after (image, duplicate_instances (image, producer, external, trim,
                                          mask_id{ 10 }))
          != edit_problem::duplicate_instance
      || image != original)
    return 10;
  if (_after (image, duplicate_instances (image, producer, external,
                                          instance_id{ 80 }, leaf))
          != edit_problem::duplicate_mask
      || image != original)
    return 11;
  if (_after (image,
              duplicate_instances (
                  image, producer, external,
                  instance_id{ std::numeric_limits<std::int64_t>::max () },
                  mask_id{ 10 }))
          != edit_problem::identities
      || image != original)
    return 12;

  if (_after (image, duplicate_instances (image, producer, external,
                                          instance_id{ 80 }, mask_id{ 10 }))
      != ok)
    return 13;
  if (image.stack.size () != 11 || image.masks.size () != 7
      || image.stack[6].coverage != mask_id{ 10 }
      || image.stack[8].coverage != mask_id{ 10 } || image.stack[6].enabled
      || image.stack[7].params != original.stack[2].params)
    return 14;
  const auto &tree
      = std::get<mask_group> (image.masks.at (mask_id{ 10 }).value);
  if (tree
          != mask_group{ { mask_id{ 12 }, DT_MASKS_COMBINE_REPLACE },
                         { shared, DT_MASKS_COMBINE_DIFFERENCE } }
      || image.masks.at (mask_id{ 11 }).producer != instance_id{ 80 }
      || std::get<mask_group> (image.masks.at (mask_id{ 12 }).value)
                 .members.front ()
                 .child
             != mask_id{ 11 })
    return 15;
  if (image.stack[9].params.as<overlay_settings> ().layer.through
          != instance_id{ 81 }
      || image.stack[10].params != original.stack[5].params)
    return 16;
  for (int id : { 84, 83, 82, 81, 80 })
    if (_after (image, remove_instance (image, instance_id{ id })) != ok)
      return 17;
  if (image != original)
    return 18;

  image.masks.at (leaf).value
      = mask_group{ { group, DT_MASKS_COMBINE_REPLACE } };
  if (validate_order (image).error ().what != edit_problem::cyclic_mask)
    return 19;
  image = original;
  if (_after (image,
              insert_instance (
                  image,
                  { added,
                    overlay_settings{ .source = ops::overlay_source::stage } },
                  {}))
          != edit_problem::layer
      || image != original)
    return 20;
  if (_after (image, insert_instance (
                         image, { added, overlay_settings{ { {}, added } } }))
          != edit_problem::layer
      || image != original)
    return 21;
  if (_after (image, insert_instance (image, { added, demosaic_settings{} }))
          != edit_problem::wrong_picture
      || image != original)
    return 22;

  edit raw;
  raw.input.kind = input_kind::bayer;
  raw.stack = { { upstream, rawprepare_settings{} },
                { trim, demosaic_settings{} },
                { consumer, channelmixerrgb_settings{} } };
  if (!validate_order (raw))
    return 23;
  const edit baseline = raw;
  if (_after (raw, move_instance (raw, upstream))
          != edit_problem::wrong_picture
      || raw != baseline)
    return 24;
  if (_after (raw, move_instance (raw, consumer, trim))
          != edit_problem::wrong_picture
      || raw != baseline)
    return 25;
  if (_after (raw, remove_instance (raw, trim)) != edit_problem::wrong_picture
      || raw != baseline)
    return 26;
  if (_after (raw, insert_instance (
                       raw, { added, overlay_settings{ { {}, upstream } } }))
          != edit_problem::layer
      || raw != baseline)
    return 27;
  if (_after (
          raw,
          insert_instance (
              raw, { added, exposure_settings{}, true, extra }, {},
              { { extra,
                  { trim, threshold{ guide::input, channel::blue, .1f } } } }))
          != edit_problem::mask_stage
      || raw != baseline)
    return 28;
}
