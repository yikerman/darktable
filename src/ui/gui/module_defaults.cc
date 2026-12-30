/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ui/gui/module_defaults.hpp"
#include "codecs/camera_facts.h"
#include "ir/prepare.h"
#include "ops/ashift/settings.h"
#include "ops/channelmixerrgb/settings.h"
#include "ops/colormapping/panel.hpp"
#include "ops/crop/panel.hpp"
#include "ops/demosaic/settings.h"
#include "ops/denoiseprofile/settings.h"
#include "ops/spektrafilm/settings.h"
#include "ui/gui/presets.hpp"

#include <algorithm>
#include <glib/gi18n.h>

namespace dt
{
settings
module_defaults (const panel_context &c, std::string_view name,
                 std::optional<instance_id> resetting)
{
  const auto root = c.editor.current ();
  if (name == channelmixerrgb_settings::name)
    return calibration_defaults (root, monochrome_sensor (root), resetting);
  if (name == ops::colormapping_settings::name)
    return ops::colormapping_defaults (c, resetting.value_or (instance_id{}));
  if (name == ops::spektrafilm_settings::name && c.actions.film_pack)
    return ops::spektrafilm_settings{ .pack
                                      = c.actions.film_pack->key (false) };

  if (name == ops::demosaic_settings::name)
    {
      auto p = ops::default_demosaic (monochrome_sensor (root)
                                          ? input_kind::monochrome
                                          : root->input.kind);
      if (c.original)
        p.sensitivity = ops::capture_sensitivity (c.original->facts);
      return p;
    }
  const auto &spec = operation (name);
  if (spec.preferred)
    {
      const auto first
          = std::ranges::find_if (root->stack, [name] (const instance &i)
                                    { return i.params.name == name; });
      const bool secondary = spec.can_store_multiple ()
                             && first != root->stack.end ()
                             && first->id != resetting;
      const auto kind = spec.scene_default && monochrome_sensor (root)
                            ? input_kind::monochrome
                            : root->input.kind;
      metadata_fields fields;
      if (c.original)
        {
          fields = c.original->metadata;
          apply_camera_identity (fields, c.original->facts);
        }
      fields["baseline_exposure"] = fact_text (
          c.original ? c.original->facts.baseline_exposure : c.baseline);
      return preferred_settings (spec, fields, secondary, kind, c.workflow,
                                 c.preferences
                                     && c.preferences->get (per_camera));
    }
  if (name == ops::ashift_settings::name)
    {
      auto p = c.original ? ops::ashift_defaults (c.original->metadata)
                          : ops::ashift_settings{};
      if (c.preferences)
        p.cropmode
            = ops::ashift_crop (c.preferences->get (ashift_autocrop_choice));
      return p;
    }
  if (c.original)
    {
      if (name == ops::denoiseprofile_settings::name)
        return ops::denoiseprofile_defaults (c.original->facts);
      if (spec.initial)
        if (auto initial = spec.initial (c.original->facts))
          return { spec.name, spec.write (initial->params) };
      if (name == crop_settings::name && !resetting && c.preferences)
        return ops::crop_defaults (c);
    }
  return defaults (name);
}

const char *
module_unavailable (const panel_context &c, std::string_view name)
{
  const auto root = c.editor.current ();
  const auto kind = root->input.kind;
  const bool mosaic
      = kind != input_kind::rgb && kind != input_kind::linear_raw;
  if (name == "rawprepare" && kind == input_kind::rgb)
    return _ ("raw black/white point correction\nonly works for the sensors "
              "that need it");
  if (name == "hotpixels" && !mosaic)
    return _ ("hot pixel correction\nonly works for raw images");
  if (name == "rawdenoise" && (!mosaic || kind == input_kind::monochrome))
    return _ ("raw denoising\nonly works for raw images");
  if (name == "cacorrect"
      && (kind != input_kind::bayer || monochrome_sensor (root)))
    return _ ("automatic chromatic aberration correction\nonly for Bayer raw "
              "files with 3 color channels");
  if ((name == "demosaic" && !mosaic)
      || ((name == "colorreconstruct" || name == "highlights")
          && monochrome_sensor (root)))
    return _ ("not applicable");
  return nullptr;
}

const char *
module_warning (const panel_context &c, const instance &item)
{
  if (adapts_scene (item)
      && std::ranges::count_if (c.editor.current ()->stack, adapts_scene) > 1)
    return _ ("double CAT applied");
  return nullptr;
}
}
