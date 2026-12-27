/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "catalog/edit_presets.h"
#include "codecs/input.h"
#include "codecs/render_assets.h"
#include "ops/rasterfile/settings.h"
#include "runtime/coverage.h"
#include "session/edit_switch.h"
#include "tests/unit/INPUT/fixtures.h"
#include "tests/unit/support/operations.h"
#include "tests/unit/support/profile.h"

#include <bit>
#include <fstream>
#include <png.h>
#include <source_location>

using namespace dt;
using namespace dt::ops;

namespace
{
using s = rasterfile_settings;
using enum s::channels;
using namespace std::filesystem;

void
_check (bool ok, std::source_location at = std::source_location::current ())
{
  if (!ok)
    throw std::runtime_error ("failed at line " + std::to_string (at.line ()));
}

void
_invalid (auto run)
{
  try
    {
      run ();
    }
  catch (const std::invalid_argument &)
    {
      return;
    }
  throw std::runtime_error ("expected invalid mask");
}

pinned_asset
_png (const path &file, int format, int width, int height, const auto &samples)
{
  png_image image{};
  image.version = PNG_IMAGE_VERSION;
  image.width = width;
  image.height = height;
  image.format = format;
  _check (png_image_write_to_file (&image, file.c_str (), 0, samples.data (),
                                   0, nullptr));
  return present (pinned_asset::read (file));
}

pinned_asset
_pfm (const path &file)
{
  std::ofstream out (file, std::ios::binary);
  out << "PF\n2 2\n2.0\n";
  // bottom row first, big-endian. the scale magnitude is not a mask gain
  for (float sample : { -.1f, -.3f, -.5f, .125f, 1.8f, -.1f, .25f, .5f, .75f,
                        .875f, -1.f, .375f })
    for (auto shift : { 24, 16, 8, 0 })
      out.put (char (std::bit_cast<std::uint32_t> (sample) >> shift));
  out.close ();
  return present (pinned_asset::read (file));
}

void
_channels (const path &dir)
{
  const auto png = _png (
      dir / "codes.png", PNG_FORMAT_RGBA, 2, 1,
      std::array<unsigned char, 8>{ 20, 165, 81, 255, 176, 49, 92, 0 });
  const auto deep = _png (
      dir / "linear.png", PNG_FORMAT_LINEAR_RGB, 2, 1,
      std::array<unsigned short, 6>{ 400, 65001, 2450, 45678, 307, 991 });
  const auto pfm = _pfm (dir / "hdr.pfm");
  constexpr std::array modes{ all,      red,     green,    blue,
                              redgreen, redblue, greenblue };
  constexpr std::array first{ 165, 20, 165, 81, 165, 81, 165 },
      second{ 176, 176, 49, 92, 176, 176, 92 },
      wide{ 65001, 400, 65001, 2450, 65001, 2450, 65001 };
  constexpr std::array a{ .75f, .25f, .5f, .75f, .5f, .75f, .75f },
      b{ .875f, .875f, 0.f, .375f, .875f, .875f, .375f },
      d{ 1.f, .125f, 1.f, 0.f, 1.f, .125f, 1.f };
  for (auto mode : modes)
    {
      const auto i = std::size_t (mode);
      const auto read = [&] (const pinned_asset &data, bool keep = false)
        {
          auto imported
              = import_rasterfile (data, mode, keep ? "mask.pfm" : "");
          _check (valid_operation (imported.settings));
          return rasterfile_plane (imported.settings, imported.data);
        };
      const auto rgb = read (png), rgb16 = read (deep), raw = read (pfm, true),
                 stored = read (pfm);
      _check (std::abs (rgb (0, 0) - first[i] / 255.f) < 1e-7f
              && std::abs (rgb (1, 0) - second[i] / 255.f) < 1e-7f);
      _check (std::abs (rgb16 (0, 0) - wide[i] / 65535.f) < 1e-7f);
      _check (raw (0, 0) == a[i] && raw (1, 0) == b[i] && raw (0, 1) == 0
              && raw (1, 1) == d[i]);
      for (int y = 0; y < 2; ++y)
        for (int x = 0; x < 2; ++x)
          {
            _check (stored (x, y) >= 0 && stored (x, y) <= 1);
            _check (std::abs (stored (x, y)
                              - std::round (raw (x, y) * 65535) / 65535)
                    < 1e-7f);
          }
    }
  for (const auto &file : { png, pfm })
    {
      auto decoded = decode_source (pinned_source (file.bytes ()));
      const auto gray = on_host (
          [&] (device_chain &chain)
            {
              return channel_values (
                  chain, std::get<image_buffer> (decoded.pixels),
                  mask_channel::gray, decoded.facts.working);
            });
      const auto mask = import_rasterfile (file, all);
      const auto max = rasterfile_plane (mask.settings, mask.data);
      _check (std::abs (gray (0, 0) - max (0, 0)) > .05f);
      _invalid (
          [&]
            {
              import_rasterfile (pinned_asset (file.bytes ().first (12)), all);
            });
    }
  _invalid (
      [&]
        {
          import_rasterfile (
              pinned_asset (std::array<std::uint8_t, 3>{ 'P', '6', 10 }), all);
        });
  const auto kept = import_rasterfile (pfm, red, "mask.pfm");
  auto p = kept.settings;
  ++p.width;
  _invalid ([&] { rasterfile_plane (p, kept.data); });
  p.source.reset ();
  _check (!valid_operation (p));
  _check (!valid_operation (s{ .mode = s::channels (7) }));
}

void
_scale (const path &dir, backend target)
{
  const path file = dir / "asymmetric.png";
  constexpr std::array<unsigned char, 6> samples{ 0, 51, 102, 255, 153, 0 };
  const auto embedded = _png (file, PNG_FORMAT_GRAY, 3, 2, samples);
  const asset_reference reference{ file, embedded.id () };
  const auto bound = import_rasterfile (bind_asset (reference), blue,
                                        file.filename ().string ());
  const auto stored = import_rasterfile (embedded, blue);
  std::ofstream (file) << "replaced";
  _invalid ([&] { bind_asset (reference); });
  constexpr pixel_rect bounds{ -4, 9, 5, 7 }, tile{ -3, 11, 3, 4 };
  auto image = image_buffer::allocate (
      bounds, { color_model::rgb, channel_role::alpha }, { .5, 2, 3 });
  for (int y = 9; y < 16; ++y)
    for (int x = -4; x < 1; ++x)
      {
        image (x, y, 0) = -1;
        image (x, y, 1) = .5f;
        image (x, y, 2) = 3;
        image (x, y, 3) = .25f;
      }
  auto ctx = cases::context_of (image);
  const std::map files{ std::pair{ embedded.id (), embedded },
                        std::pair{ stored.data.id (), stored.data } };
  ctx.assets = &files;
  const auto evaluate = [&] (const s &p, pixel_rect window)
    {
      auto context = ctx;
      context.window = tag<space::output> (window);
      auto result = run_device (
          target, memory_budget (1 << 20), {}, [&] (device_chain &chain)
            { return rasterfile_mask (chain, p, context, image.grid ()); });
      _check (result.stats.target == target && !result.stats.retry_code);
      _check (result.pixels.bounds () == window
              && result.pixels.grid () == image.grid ());
      return result.pixels;
    };
  const auto empty = evaluate (s{}, tile);
  _check (empty (-3, 11) == 0 && empty (-1, 14) == 0);
  const auto whole = evaluate (stored.settings, bounds),
             linked = evaluate (bound.settings, bounds),
             crop = evaluate (stored.settings, tile);
  const auto op = present (bind_operation (stored.settings));
  const auto photo
      = run_operation (image, op, ctx, target, memory_budget (1 << 20));
  _check (photo.pixels.raw () == image.raw ());
  _check (op.scratch (35, ctx.frame) == 0);
  _check (op.needs (ctx.frame, tag<space::output> (tile))
          == tag<space::input> (tile));
  render_options options{ bounds };
  options.view = view_of<s> ({ 1 }, rasterfile_view{});
  ctx.frame.render = &options;
  _check (op.needs (ctx.frame, tag<space::output> (tile)) == ctx.frame.bounds);
  _check (op.scratch (35, ctx.frame) == (6 + 35) * sizeof (float));
  const typed_settings view (rasterfile_view{});
  ctx.view = &view;
  const auto preview
      = run_operation (image, op, ctx, target, memory_budget (1 << 20));
  for (int y = 9; y < 16; ++y)
    for (int x = -4; x < 1; ++x)
      {
        const double u = (x + 4) * 3. / 5, v = std::min (1., (y - 9) * 2. / 7);
        const int i = int (u);
        const auto row = [&] (int r)
          {
            return std::lerp (double (samples[r + i]),
                              double (samples[r + std::min (2, i + 1)]),
                              u - i);
          };
        const double expected = std::lerp (row (0), row (3), v) / 255;
        _check (std::abs (whole (x, y) - expected) < 3e-7
                && whole (x, y) == linked (x, y));
        if (x >= -3 && x < 0 && y >= 11 && y < 15)
          _check (crop (x, y) == whole (x, y));
        for (int c = 0; c < 3; ++c)
          _check (std::abs (preview.pixels (x, y, c) - expected - .1) < 4e-7);
        _check (preview.pixels (x, y, 3) == .25f);
      }
  const input_facts facts{ .decoder = image_decoder::bayer,
                           .full = bounds,
                           .active = bounds };
  ctx.frame.facts = &facts;
  auto mosaic = image_buffer::allocate (
      bounds, { color_model::none, channel_role::sensor }, image.grid ());
  for (int y = 9; y < 16; ++y)
    for (int x = -4; x < 1; ++x)
      mosaic (x, y) = .0625f;
  const auto raw
      = run_operation (mosaic, op, ctx, target, memory_budget (1 << 20));
  _check (raw.stats.target == target && !raw.stats.retry_code);
  for (int y = 9; y < 16; ++y)
    for (int x = -4; x < 1; ++x)
      _check (std::abs (raw.pixels (x, y) - whole (x, y) - .05f) < 2e-7f);
}

void
_trace (const path &dir)
{
  std::array<unsigned char, 40 * 24> samples{};
  samples.fill (153);
  for (int y = 3; y < 13; ++y)
    for (int x = 0; x < 40; ++x)
      if ((x >= 1 && x < 11) || (x >= 18 && x < 27) || x >= 35)
        samples[y * 40 + x] = 152;
  const auto imported = import_rasterfile (
      _png (dir / "paths.png", PNG_FORMAT_GRAY, 40, 24, samples), all);
  const auto paths = rasterfile_paths (imported.settings, imported.data);
  _check (paths.size () == 2);
  for (const auto &path : paths)
    _check (path.closed && valid_shape (path)
            && path.knots.front ().radius == .0005f);
}

void
_history (const cases::profile &paths)
{
  const auto source = paths.output / "photo.tif";
  cases::write_chart (source);
  catalog_store store (paths.database);
  edit_events events;
  const auto version = import_source (store, events, source);
  bound_image binding (store, version, events);
  auto &doc = binding.document;
  const auto file = _pfm (paths.output / "source.pfm");
  constexpr instance_id id{ 1 };
  const auto send = [&] (edit_command command)
    {
      _check (binding.actions.send (doc.editor.id (), std::move (command))
              == action_result::changed);
    };
  send (add_default{ { id, s{} } });
  for (auto mode : { all, red, green, blue, redgreen, redblue, greenblue })
    for (auto name : { "", "source.pfm" })
      {
        const auto value = import_rasterfile (file, mode, name);
        const auto key = doc.own (value.data);
        const auto before = doc.editor.current ();
        send (replace_settings{ id, value.settings });
        send (undo{});
        _check (doc.editor.current () == before);
        send (redo{});
        _check (doc.save (store, events));
        const auto saved = read_document (store, version);
        const auto restored = find_instance (*saved.root, id)->params.as<s> ();
        _check (restored == value.settings
                && saved.resources.assets.at (key) == value.data);
        auto next = restored;
        next.mode = blue;
        const auto plane
            = rasterfile_plane (next, saved.resources.assets.at (key));
        _check (next.file.empty ()
                    ? plane (0, 0)
                          == rasterfile_plane (restored, value.data) (0, 0)
                    : plane (0, 0) == .75f);
      }
  std::vector<std::string> keys;
  for (const auto &field : operation (s::name).fields)
    keys.emplace_back (field.key);
  save_preset (store, "channels",
               capture_preset (doc.editor.current (), id, keys, true),
               doc.resources);
  revision_resources resources;
  const auto kept = load_preset (store, s::name, "channels", &resources);
  _check (resources.assets.size () == 1
          && resources.assets.at (file.id ()) == file);
  _check (kept.values == find_instance (*doc.editor.current (), id)->params);
  save_preset (store, "red", { s{ red }, { "mode" } });
  const auto choice = load_preset (store, s::name, "red");
  const auto after
      = checked (apply_preset (*doc.editor.current (), id, choice));
  const auto selected = find_instance (*after, id)->params.as<s> ();
  _check (selected.mode == red && selected.source == file.id ());
}
}

int
main (int argc, char **argv)
{
  cases::profile paths;
  const auto target = argc == 1 ? backend::cpu
                      : std::string_view (argv[1]) == "vulkan"
                          ? backend::vulkan
                          : backend::opencl;
  _check (defaults (s::name).as<s> () == s{});
  _check (operation (s::name).order == 3.1);
  _channels (paths.output);
  _scale (paths.output, target);
  _trace (paths.output);
  _history (paths);
}
