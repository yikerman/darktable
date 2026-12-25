/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ir/edit.h"
#include "ops/channelmixerrgb/settings.h"
#include "ops/exposure/settings.h"

using namespace dt;

int
main ()
{
  constexpr instance_id first{ 9 }, second{ 2 };
  constexpr mask_id shared{ 1 }, red{ 4 }, limit{ 5 };
  const dt_color_target_t print{ DT_COLORSPACE_FILE, "print.icc",
                                 DT_INTENT_SATURATION, 1, 203 };
  const asset_id profile{ { 12 } };
  const mask_group members{ { red, DT_MASKS_COMBINE_REPLACE },
                            { limit, DT_MASKS_COMBINE_DIFFERENCE } };
  edit copy;
  {
    edit original{};
    original.source = source_id{ { 3 } };
    original.output = print;
    original.output_profile = profile;
    original.stack
        = { { first, exposure_settings{ 1 }, true, shared },
            { second, exposure_settings{ -1 }, false, shared },
            { instance_id{ 6 },
              channelmixerrgb_settings{ scene_illuminant::as_shot } } };
    original.masks
        = { { shared, { first, members } },
            { red,
              { first, threshold{ guide::candidate, channel::red, .5f } } },
            { limit, { first, .25f } } };
    copy = original;
    original.stack[1].params = exposure_settings{};
    original.masks.clear ();
    original.output.filename[0] = 'X';
    if (copy == original)
      return 1;
  }
  if (copy.stack.size () != 3 || copy.stack[0].id != first
      || copy.stack[1].id != second || copy.stack[1].enabled
      || copy.stack[0].coverage != shared || copy.stack[1].coverage != shared
      || copy.stack[1].params.as<exposure_settings> ().ev != -1)
    return 2;
  if (copy.source != source_id{ { 3 } } || copy.output != print
      || copy.output_profile != profile)
    return 3;
  if (copy.stack[2].params.as<channelmixerrgb_settings> ().illuminant
      != scene_illuminant::as_shot)
    return 4;
  if (copy.masks.at (shared).producer != first
      || std::get<mask_group> (copy.masks.at (shared).value) != members
      || std::get<threshold> (copy.masks.at (red).value).from
             != guide::candidate)
    return 5;
}
