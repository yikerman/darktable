/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "library.h"
#include "codecs/render_assets.h"
#include "tests/unit/AUTOMATE/fixture.h"

namespace dt::cases::library
{
namespace
{
constexpr int extent = 32;
constexpr float dark = .125f, light = .25f;

photograph
_photograph (catalog_store &store, const fs::path &path, float level)
{
  const auto source = pinned_source::read (path).value ().id ();
  const auto ids = source_versions (store, source);
  check (ids.size () == 2 && location_versions (store, path) == ids);
  const auto base = find_version (store, ids.front ()).value ();
  const auto facts = read_facts (store, base.id);
  check (base.head && facts.rating == 1 && !facts.rejected
         && facts.labels.empty () && facts.tags.empty ());
  check (read_place (store, ids.back ())->leader == base.id);
  return { base, facts, ids.back (), level };
}

pinned_asset
_plane ()
{
  auto image = image_buffer::allocate (
      { 0, 0, extent, extent }, { color_model::none, channel_role::coverage });
  for (int y = 0; y < extent; ++y)
    for (int x = 0; x < extent; ++x)
      image (x, y) = x < extent / 2 ? 0.f : .5f;
  return encode_raster (image);
}

void
_pixels (const fs::path &file, float left, float right)
{
  const auto source = pinned_source::read (file).value ();
  const auto pixels
      = decode_source (source, decode_quality::full, DT_COLORSPACE_LIN_REC709)
            .rgb ();
  check (pixels.bounds () == pixel_rect{ 0, 0, extent, extent });
  for (int y = 0; y < extent; ++y)
    for (int x = 0; x < extent; ++x)
      for (int c = 0; c < 3; ++c)
        check (std::abs (pixels (x, y, c) - (x < extent / 2 ? left : right))
               < 1e-5f);
}
}

originals::originals (const profile &paths)
    : a (paths.home / "roll/a.tif"), b (paths.home / "roll/b.tif"),
      away (paths.home / "disconnected")
{
  fs::create_directory (a.parent_path ());
  write_flat (a, dark, extent);
  write_flat (b, light, extent);
}

album::album (catalog_store &store, const originals &files)
    : a (_photograph (store, files.a, dark)),
      b (_photograph (store, files.b, light)), plane (_plane ())
{
  check (a.original.source != b.original.source);
  check (collect (store, {}, decode_edit).size () == 4);
  expect (store, 1, 1);
  revision_resources owned;
  owned.assets.emplace (plane.id (), plane);
  const instance_id lift{ 17 };
  const mask_id half{ 5 };
  const auto parts = checked (
      validate_fragment ({ { { lift, exposure_settings{ 1 }, true, half } },
                           { { half, { lift, plane.id () } } } }));
  save_style (store, style, parts, owned);
}

std::vector<version_id>
album::copies () const
{
  return { a.copy, b.copy };
}

void
album::expect (catalog_store &store, int stars_a, int stars_b,
               std::optional<int> exposure_a) const
{
  const auto verify = [&] (const photograph &image, int stars, int ev)
    {
      const auto &base = image.original;
      check (find_version (store, base.id)->head == base.head
             && read_facts (store, base.id) == image.facts);
      auto wanted = image.facts;
      wanted.rating = stars;
      check (read_facts (store, image.copy) == wanted);
      const auto copy = find_version (store, image.copy).value ();
      check (copy.source == base.source && copy.head);
      const auto activity = read_activity (store, image.copy);
      check (activity.imported && activity.edited == exposure_a.has_value ());
      if (!exposure_a)
        {
          check (copy.head == base.head);
          return;
        }
      check (copy.head != base.head && activity.changed);
      const auto saved = load_owned_revision (store, *copy.head);
      check (saved.root->source == base.source
             && saved.root->stack.size () == 1);
      const auto &item = saved.root->stack.front ();
      check (item.enabled && item.params.as<exposure_settings> ().ev == ev
             && item.coverage);
      const auto &mask = saved.root->masks.at (*item.coverage);
      check (mask.producer == item.id
             && std::get<asset_id> (mask.value) == plane.id ());
      check (saved.resources.assets.at (plane.id ()) == plane);
    };
  verify (a, stars_a, exposure_a.value_or (0));
  verify (b, stars_b, 1);
}

void
album::offline (catalog_store &store, const originals &files) const
{
  const auto missing = missing_originals (store);
  check (missing.size () == 1 && missing.front ().source == a.original.source
         && missing.front ().path == files.a);
  const auto copy = find_version (store, a.copy).value ();
  const auto loaded = load_revision (store, *copy.head);
  check (!loaded.resources.originals.at (copy.source)
         && loaded.resources.assets.at (plane.id ()) == plane);
  expect (store, 4, 5, 2);
}

void
album::delivered (catalog_store &store, const fs::path &folder,
                  bool first_available) const
{
  const auto path = [&] (version_id id)
    { return folder / (std::to_string (id.value) + ".pfm"); };
  check (std::ranges::distance (fs::directory_iterator (folder))
         == (first_available ? 2 : 1));
  // half coverage interpolates between the original and 2^EV times its light
  if (first_available)
    _pixels (path (a.copy), a.level, a.level * 2.5f);
  else
    check (!fs::exists (path (a.copy)));
  _pixels (path (b.copy), b.level, b.level * 1.5f);
  for (const auto &image : { a, b })
    {
      check (!read_activity (store, image.original.id).exported);
      check (read_activity (store, image.copy).exported.has_value ());
    }
  expect (store, 4, 5, 2);
}
}
