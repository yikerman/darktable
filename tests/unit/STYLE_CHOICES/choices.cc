/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "catalog/edit_presets.h"
#include "catalog/style_file.h"
#include "ops/exposure/settings.h"
#include "ops/overlay/settings.h"
#include "session/prepare_import.h"
#include "tests/unit/INPUT/fixtures.h"
#include "tests/unit/RECORDS/state.h"
#include "tests/unit/support/edits.h"

#include <ranges>

using namespace dt;
using cases::check;

namespace
{
constexpr instance_id a{ 1 }, b{ 2 }, c{ 3 }, d{ 4 };
constexpr mask_id leaf{ 1 }, group{ 2 };

void
_order ()
{
  edit image{};
  image.stack = {
    { a, exposure_settings{ 1 }, true, {}, 1, DEVELOP_BLEND_NORMAL2, "sky" },
    { b, defaults ("velvia") },
    { c, exposure_settings{ 2 }, true, {}, 1, DEVELOP_BLEND_NORMAL2, "ground" }
  };
  auto style = cases::fragment (image);
  check (encode_fragment (style) == encode_edit (cases::valid (image)));
  const auto old = decode_fragment (encode_edit (cases::valid (image)));
  check (*old == *style && old.choices () == fragment_choices{});
  check (!validate_fragment (*style, { .reset = { d } }));
  check (!validate_fragment (*style, { .order = { { "rawprepare", "" } } }));
  check (!validate_fragment (*style, { .order = { { "unknown", "" } } }));
  const edit_style source{ style, {} };
  check (cases::rejected ([&] { select_style (source, { .order = true }); }));
  const auto selected = select_style (source, { { b }, {}, true });
  check (selected.fragment.choices ().order.size () == 3);
  std::swap (image.stack[0], image.stack[2]);
  auto without = select_style (source, { { b } });
  const auto appended = checked (append_fragment (image, without.fragment));
  check (appended->stack.front ().id == c
         && appended->stack.back ().params.name == "velvia");
  const auto sorted = checked (append_fragment (image, selected.fragment));
  check (sorted->stack[0].id == a && sorted->stack[1].id == b
         && sorted->stack[2].params.name == "velvia"
         && sorted->stack[3].id == c);

  image.stack.back ().coverage = leaf;
  image.masks.emplace (leaf, mask{ c, .5f });
  const auto refused = append_fragment (image, selected.fragment);
  check (!refused && refused.error ().what == edit_problem::forward_mask);
  check (!validate_fragment ({ image.stack, image.masks },
                             selected.fragment.choices ()));
  image.stack.back ().coverage.reset ();
  image.stack.back ().params = overlay_settings{ { {}, c } };
  const auto invalid = validate_fragment (
      { image.stack, image.masks },
      { .order = { { "overlay", "sky" }, { "exposure", "ground" } } });
  check (!invalid && invalid.error ().what == edit_problem::layer);
}

void
_updated (catalog_store &store, revision_id pinned,
          const cases::profile &paths)
{
  const auto owner = load_owned_revision (store, pinned);
  auto resources = owner.resources;
  resources.revisions.emplace (pinned, owner.root);
  const edit_style saved{ checked (validate_fragment (
                              { { { a, exposure_settings{ 1 }, true, leaf },
                                  { b, exposure_settings{ 2 } },
                                  { c, overlay_settings{ { pinned, {} } } } },
                                { { leaf, { a, .25f } } } })),
                          resources };
  const edit_style history{
    checked (validate_fragment (
        { { { b, exposure_settings{ 3 } },
            { a, exposure_settings{ 4 }, false, group, .5f },
            { c, overlay_settings{ { pinned, a } } },
            { d,
              overlay_settings{ { {}, a } },
              true,
              {},
              1,
              DEVELOP_BLEND_NORMAL2,
              "local" } },
          { { leaf, { b, .75f } },
            { group,
              { a, mask_group{ { leaf, DT_MASKS_COMBINE_REPLACE } } } } } })),
    resources
  };
  const auto merged = select_style (saved, { { a } }, &history,
                                    { { a, c, d }, { a }, true });
  const auto &parts = *merged.fragment;
  check (parts.stack.size () == 4
         && parts.stack.front () == saved.fragment->stack.front ());
  check (parts.stack[1].id == b && !parts.stack[1].enabled
         && parts.stack[1].params.get ("ev") == 4);
  check (merged.fragment.choices ().reset == std::set{ b });
  check (parts.masks.size () == 3
         && std::get<float> (parts.masks.at (leaf).value) == .25f);
  const auto &parent = parts.masks.at (*parts.stack[1].coverage);
  const auto child
      = std::get<mask_group> (parent.value).members.front ().child;
  check (parent.producer == b && parts.masks.at (child).producer == a
         && std::get<float> (parts.masks.at (child).value) == .75f);
  check (*layer_of (parts.stack[2].params) == layer_source{ pinned, a }
         && layer_of (parts.stack[3].params)->through == b);
  check (merged.resources.revisions.contains (pinned));
  check (cases::rejected (
      [&] { select_style (saved, { { c } }, &history, { { a } }); }));
  check (cases::rejected (
      [&] { select_style (saved, { { a, c } }, &history, { { d } }); }));
  save_style (store, "linked", merged.fragment, merged.resources);
  const auto file = paths.output / "linked.dtstyle2";
  export_recipe (file, store, { {}, "linked" });
  catalog_store copy (paths.output / "portable");
  check (import_recipe (file, copy).name == "linked");
  const auto imported = load_style (copy, "linked");
  check (imported.fragment.choices () == merged.fragment.choices ());
  const auto revision
      = *layer_of (imported.fragment->stack.at (2).params)->revision;
  check (revision != pinned
         && *imported.resources.revisions.at (revision) == *owner.root);
  check (layer_of (imported.fragment->stack.at (2).params)->through == a);
  const auto applied = checked (
      resolve_style (copy, {}, cases::valid (), imported, paste_mode::append));
  const auto result = checked (append_fragment ({}, applied.fragment));
  check (layer_of (result->stack.at (2).params)->revision == revision
         && layer_of (result->stack.at (3).params)->through
                == result->stack.at (1).id);
}

void
_targets (const cases::profile &paths)
{
  catalog_store store (paths.database);
  edit_events events;
  const auto one = paths.output / "one.tiff", two = paths.output / "two.tiff";
  cases::write_chart (one);
  cases::write_chart (two, 3);
  auto left = prepare_import (one), right = prepare_import (two);
  left.metadata["model"] = "first";
  right.metadata["model"] = "second";
  const auto ids = import_photos (store, events, std::array{ left, right });
  (void)change_facts (store, events, std::array{ ids.front () },
                      { .metadata = { { "model", "second" } } });
  check (effective_metadata (store, ids.front ()).at ("model") == "second");
  const std::array targets{ *find_version (store, ids.front ()),
                            *find_version (store, ids.back ()) };
  const auto save
      = [&] (const char *name, const char *model, float value, int rank)
    {
      save_preset (store, name,
                   { exposure_settings{ value }, { "ev" }, false }, {},
                   { .automatic = true,
                     .rank = rank,
                     .conditions = { { "model", model } } });
    };
  save ("first", "first", 2, 3);
  save ("second", "second", -1, 3);
  save ("later", "*", 6, 1);
  const edit_style source{
    checked (
        validate_fragment ({ { { a, exposure_settings{ 8 }, true, leaf, .4f },
                               { b, exposure_settings{ 7 }, false } },
                             { { leaf, { a, .75f } } } })),
    {}
  };
  const auto chosen = select_style (source, { { a, b }, { a, b }, true });
  check (!append_fragment ({}, chosen.fragment));
  save_style (store, "reset", chosen.fragment);
  auto reader = catalog_store::read_only (paths.database);
  const auto style = load_style (reader, "reset");
  check (style.fragment.choices () == chosen.fragment.choices ());
  auto data = encode_fragment (style.fragment);
  data.pop_back ();
  check (cases::rejected ([&] { decode_fragment (data); }));
  const auto change = apply_style (store, events, targets, style);
  check (change && change->updates.size () == 2);
  const auto inspect = [&]
    {
      for (const auto &[target, ev] :
           std::views::zip (targets, std::array{ 2.f, -1.f }))
        {
          const auto root
              = load_owned_revision (reader,
                                     *find_version (reader, target.id)->head)
                    .root;
          check (root->stack.size () == 2);
          const auto first = root->stack[0].params.as<exposure_settings> ();
          const auto second = root->stack[1].params.as<exposure_settings> ();
          check (first.ev == ev && second.ev == ev
                 && first.compensate_highlights
                 && !second.compensate_highlights);
          check (root->stack[0].enabled && root->stack[0].opacity == .4f
                 && !root->stack[1].enabled);
          check (root->masks.at (*root->stack[0].coverage).producer
                 == root->stack[0].id);
        }
    };
  inspect ();
  check (undo_style (store, events, *change));
  for (const auto &target : targets)
    check (find_version (reader, target.id)->head == target.head);
  save ("winner", "*", 5, 5);
  check (redo_style (store, events, *change));
  inspect ();
  check (undo_style (store, events, *change));
  const auto cleared = select_style (style, { { a, b } });
  check (cleared.fragment.choices () == fragment_choices{});
  auto grouped
      = apply_styles (store, events, targets, std::array{ cleared, style },
                      paste_mode::overwrite);
  check (grouped && grouped->updates.size () == 2);
  const auto stack
      = load_owned_revision (store, grouped->updates.front ().after)
            .root->stack;
  check (stack.size () == 4 && stack[0].params.get ("ev") == 8
         && stack[3].params.get ("ev") == 5);
  check (undo_style (store, events, *grouped));
  _updated (store, change->updates.back ().after, paths);
}

void
_sensor (const cases::profile &paths)
{
  catalog_store store (paths.output / "raw");
  edit_events events;
  const auto path = paths.output / "raw.dng";
  cases::write_bayer (path);
  auto photo = prepare_import (path);
  check (photo.metadata.at ("baseline_exposure") == "0.25");
  const auto id = import_photos (store, events, std::array{ photo }).front ();
  const auto root
      = load_owned_revision (store, *find_version (store, id)->head).root;
  const edit_style style{
    checked (validate_fragment (
        { { { a, exposure_settings{ 8 } }, { b, exposure_settings{ 7 } } },
          {} },
        { .reset = { a, b } })),
    {}
  };
  const auto first = [&]
    {
      const auto result = checked (
          resolve_style (store, id, root, style, paste_mode::overwrite));
      check (result.fragment->stack.back ().params.get ("ev") == 0);
      return result.fragment->stack.front ().params.get ("ev");
    };
  check (first () == .95f);
  photo.metadata.erase ("baseline_exposure");
  (void)refresh_photos (store, events, std::array{ photo });
  check (first () == .95f);
  photo.metadata["baseline_exposure"] = "0";
  (void)refresh_photos (store, events, std::array{ photo });
  check (first () == .7f);
  set_workflow (store, pixel_workflow::none);
  check (first () == 0);
  check (checked (resolve_style (store, id, root, style, paste_mode::append))
             .fragment->stack.front ()
             .params.get ("ev")
         == 0);
}
}

int
main ()
{
  const cases::profile paths;
  _order ();
  _targets (paths);
  _sensor (paths);
}
