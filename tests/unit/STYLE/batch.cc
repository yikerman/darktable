/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "catalog/catalog_schema/sql.h"
#include "catalog/edit_style.h"
#include "ops/demosaic/settings.h"
#include "ops/exposure/settings.h"
#include "ops/overlay/settings.h"
#include "ops/rawprepare/settings.h"
#include "tests/unit/support/edits.h"
#include "tests/unit/support/profile.h"

#include <fstream>

using namespace dt;

static std::int64_t
_count (catalog_store &store)
{
  statement count (store, "SELECT count(*) FROM revisions");
  count.step ();
  return count.integer (0);
}

static bool
_group (const edit &image, std::size_t base, revision_id layer,
        asset_id raster)
{
  const auto &producer = image.stack.at (base),
             &consumer = image.stack.at (base + 1);
  if (producer.coverage != consumer.coverage || consumer.enabled)
    return false;
  const auto &group = image.masks.at (producer.coverage.value ());
  const auto &children = std::get<mask_group> (group.value).members;
  if (group.producer != producer.id || children.size () != 2)
    return false;
  const auto &file = image.masks.at (children[0].child),
             &cut = image.masks.at (children[1].child);
  const auto &internal = *layer_of (image.stack.at (base + 2).params);
  const auto &external = *layer_of (image.stack.at (base + 3).params);
  return file.producer == producer.id
         && std::get<asset_id> (file.value) == raster
         && cut.producer == producer.id && std::get<float> (cut.value) == .25f
         && children[1].combine == DT_MASKS_COMBINE_DIFFERENCE
         && !internal.revision && internal.through == producer.id
         && external.revision == layer && external.through == instance_id{ 1 };
}

int
main ()
{
  cases::profile paths;
  const auto path = paths.output / "image";
  std::ofstream (path) << "a";
  catalog_store store (paths.database);
  edit_events events;
  const auto a = import_source (store, events, path);
  const auto b = duplicate_version (store, events, a);
  const auto initial = *find_version (store, a);
  edit base{};
  base.source = initial.source;
  base.output.type = DT_COLORSPACE_LIN_REC2020;
  base.stack
      = { { instance_id{ 1 }, exposure_settings{}, true, mask_id{ 1 } } };
  base.masks = { { mask_id{ 1 }, { instance_id{ 1 }, .75f } } };
  revision_resources resources;
  resources.originals.try_emplace (initial.source);
  const auto layer
      = save_revision (store, events, initial, cases::valid (base), resources)
            .value ();
  const pinned_asset raster (std::array<std::uint8_t, 2>{ 42, 13 });
  resources.assets.emplace (raster.id (), raster);
  resources.revisions.insert_or_assign (layer, cases::valid (base));

  auto fragment = base;
  fragment.stack.push_back (
      { instance_id{ 7 }, exposure_settings{ 1 }, false, mask_id{ 1 } });
  fragment.stack.push_back (
      { instance_id{ 9 }, overlay_settings{ { {}, instance_id{ 1 } } } });
  fragment.stack.push_back (
      { instance_id{ 5 }, overlay_settings{ { layer, instance_id{ 1 } } } });
  fragment.masks.at (mask_id{ 1 }).value
      = mask_group{ { mask_id{ 8 }, DT_MASKS_COMBINE_REPLACE },
                    { mask_id{ 3 }, DT_MASKS_COMBINE_DIFFERENCE } };
  fragment.masks.emplace (mask_id{ 3 }, mask{ instance_id{ 1 }, .25f });
  fragment.masks.emplace (mask_id{ 8 },
                          mask{ instance_id{ 1 }, raster.id () });
  save_style (store, "shared", cases::fragment (fragment), resources);
  save_preset (store, "boost", { exposure_settings{ 2, -.5f }, { "ev" } });
  try
    {
      save_style (store, "missing", cases::fragment (fragment));
      return 1;
    }
  catch (const std::invalid_argument &)
    {
    }
  auto sensor = fragment;
  sensor.stack[0].params = rawprepare_settings{};
  if (validate_fragment ({ sensor.stack, sensor.masks }))
    return 2;
  if (style_names (store) != std::vector<std::string>{ "shared" }
      || preset_names (store, "exposure")
             != std::vector<std::string>{ "boost" })
    return 3;

  catalog_store reopened (paths.database);
  std::filesystem::remove (path);
  const auto style = load_style (reopened, "shared");
  if (!style.resources.assets.contains (raster.id ())
      || !style.resources.revisions.contains (layer))
    return 4;
  auto preset = load_preset (reopened, "exposure", "boost");
  auto expected = fragment;
  expected.stack[1].enabled = true;
  cases::set (expected.stack[1].params, &exposure_settings::ev, 2);
  if (*present (apply_preset (fragment, instance_id{ 7 }, preset)) != expected
      || apply_preset (fragment, instance_id{ 9 }, preset))
    return 6;
  // an RGB picture has no sensor codes to measure
  preset.values = exposure_settings{ .ev = 4, .deflicker = true };
  preset.keys.push_back ("deflicker");
  if (apply_preset (fragment, instance_id{ 7 }, preset).error ().what
      != edit_problem::missing_fact)
    return 7;

  browse_session browse;
  browse.refresh (store);
  const auto page = browse.page (0, 2);
  browse.select (page.cell (0));
  browse.select (page.cell (1), selection_mode::extend);
  const auto both = browse.freeze ();
  const auto frozen = freeze_style_targets (store, both);
  if (frozen.size () != 2)
    return 8;
  std::vector<catalog_change> changes;
  auto listener = events.subscribe (
      [&] (const edit_event &event)
        {
          if (const auto *notice = std::get_if<catalog_change> (&event))
            {
              catalog_write observer (reopened);
              changes.push_back (*notice);
            }
        });
  auto first = apply_style (store, events, frozen, style).value ();
  auto second
      = apply_style (store, events, freeze_style_targets (store, both), style)
            .value ();
  if (changes.size () != 2 || changes[1].versions != both.versions)
    return 9;
  for (auto target : { a, b })
    {
      const auto head = load_owned_revision (
          reopened, *find_version (reopened, target)->head);
      const auto &image = *head.root;
      const unsigned old = target == a;
      if (image.stack.size () != old + 8 || image.masks.size () != old + 6
          || !_group (image, old, layer, raster.id ())
          || !_group (image, old + 4, layer, raster.id ())
          || image.stack[old].coverage == image.stack[old + 4].coverage
          || image.output.type
                 != (old ? DT_COLORSPACE_LIN_REC2020 : DT_COLORSPACE_SRGB))
        return 10;
    }
  browse.select (page.cell (1));
  if (!undo_style (store, events, second) || !undo_style (store, events, first)
      || find_version (store, a)->head != layer
      || find_version (store, b)->head || changes.size () != 4)
    return 11;

  // a competing writer on the second item must roll back the first insertion
  // and head change
  const auto one = freeze_style_targets (store, browse.freeze ());
  if (one.size () != 1 || one.front ().id != b)
    return 12;
  auto other = apply_style (reopened, events, one, style).value ();
  const auto count = _count (store);
  if (apply_style (store, events, frozen, style) || _count (store) != count
      || find_version (store, a)->head != layer || changes.size () != 5)
    return 13;

  if (!undo_style (store, events, other))
    return 14;
  auto current = apply_style (store, events, frozen, style).value ();
  const auto original_a = find_version (store, a)->head;
  auto overlap = apply_style (
      reopened, events, freeze_style_targets (store, browse.freeze ()), style);
  if (!overlap || undo_style (store, events, current)
      || find_version (store, a)->head != original_a || changes.size () != 8)
    return 15;

  // a photograph that lacks what the style follows keeps its edit
  const auto shot = paths.output / "shot";
  std::ofstream (shot) << "b";
  const auto c = import_source (store, events, shot);
  edit raw{};
  raw.input.kind = input_kind::bayer;
  raw.source = find_version (store, c)->source;
  raw.stack = { { instance_id{ 1 }, rawprepare_settings{} },
                { instance_id{ 2 }, demosaic_settings{} } };
  revision_resources offline;
  offline.originals.try_emplace (raw.source);
  if (!save_revision (store, events, *find_version (store, c),
                      cases::valid (raw), offline))
    return 16;
  edit measured{};
  measured.stack
      = { { instance_id{ 1 }, exposure_settings{ .deflicker = true } } };
  const edit_style follows{ cases::fragment (measured), {} };
  const auto unchanged = find_version (store, a)->head;
  const auto partly = apply_style (
      store, events,
      std::array{ *find_version (store, a), *find_version (store, c) },
      follows);
  if (!partly || partly->updates.size () != 1
      || partly->updates[0].before.id != c || partly->refused.size () != 1
      || partly->refused[0].target.id != a
      || partly->refused[0].reason.what != edit_problem::missing_fact
      || partly->refused[0].reason.operation != "exposure"
      || find_version (store, a)->head != unchanged)
    return 17;
}
