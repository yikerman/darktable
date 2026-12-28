/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ir/edit_codec.h"
#include "ops/colorzones/settings.h"
#include "ops/crop/settings.h"
#include "ops/demosaic/settings.h"
#include "ops/exposure/settings.h"
#include "runtime/dispatch.h"
#include "runtime/frame_output.h"
#include "tests/unit/COLOR_BOUNDARY/check.h"
#include "tests/unit/OP_demosaic/fixtures.h"
#include "tests/unit/support/edits.h"
#include "tests/unit/support/render.h"

using namespace dt;
using namespace dt::ops;
using cases::check;
using cases::close;

namespace
{
constexpr instance_id demosaic_id{ 2 }, zones_id{ 4 };
constexpr int width = 147, height = 109;

decoded_image
_original (source_id source, image_decoder type, int top)
{
  auto samples
      = image_buffer::allocate ({ 0, 0, width + 10, height + top + 1 },
                                { color_model::none, channel_role::sensor });
  input_facts facts{};
  facts.decoder = type;
  facts.full = samples.bounds ();
  facts.active = { 3, top, width, height };
  facts.exif_orientation = 6;
  facts.white = 1;
  if (type == image_decoder::xtrans)
    facts.xtrans = cases::fuji;
  else if (type == image_decoder::bayer)
    facts.cfa = { { 0, 1, 1, 2 } };

  for (int y = 0; y < facts.full.height; ++y)
    for (int x = 0; x < facts.full.width; ++x)
      {
        const int u = x - facts.active.x;
        samples (x, y) = u < 42    ? .1f
                         : u < 98  ? .1f + .012f * (u - 42)
                         : (u & 2) ? .65f
                                   : .15f;
      }

  return { source, facts, samples };
}

struct scene
{
  pinned_source source{ std::array<std::uint8_t, 1>{ 9 } };
  revision_resources resources{};
  decoded_image original;
  edit image{};

  explicit scene (image_decoder type, int top = 1)
      : original (_original (source.id (), type, top))
  {
    resources.originals.emplace (source.id (), source);
    image = *initial_edit (original);
    const auto prepare = cases::step<rawprepare_settings> (image).params;
    demosaic_settings p = default_demosaic (original.facts.kind ());
    if (type == image_decoder::bayer)
      p.method = reconstruction::rcd_dual;
    if (type == image_decoder::xtrans)
      p.method = reconstruction::markesteijn_dual;
    p.dual_threshold = 0;
    p.sharpen = true;
    p.boost = .75f;
    p.iterations = 1;
    image.stack = { { { 1 }, prepare },
                    { demosaic_id, p },
                    { { 3 }, exposure_settings{ 1 } } };
  }

  request_ptr
  request (render_options options = {}) const
  {
    options.region = photo_bounds (image, original, options);
    return capture_request (cases::valid (image), resources, options);
  }

  render_options
  mask (demosaic_mask which) const
  {
    return { .region = {},
             .view = view_of<demosaic_settings> (demosaic_id,
                                                 demosaic_view{ which }),
             .display = display_targets{ bind_target (image.output) },
             .show_mask = true };
  }
};

void
_compare (const image_buffer &a, const image_buffer &b, double epsilon)
{
  const auto r = a.bounds ();
  check (b.bounds () == r && a.format () == b.format ()
         && a.grid () == b.grid ());
  for (int y = r.y; y < r.y + r.height; ++y)
    for (int x = r.x; x < r.x + r.width; ++x)
      for (int c = 0; c < a.channels (); ++c)
        close (a (x, y, c), b (x, y, c), epsilon);
}

evaluated_image
_tiled (const scene &s, const render_options &options, backend device)
{
  const auto request = s.request (options);
  tile_stats stats;
  auto result = evaluate_tiled (request, s.original, memory_budget (256 << 20),
                                { 31, 29, false, &stats, device });
  check (result.plane && !stats.whole_frame && stats.tiles > 1
         && stats.retry_code == 0);
  if (device != backend::cpu)
    check (stats.device_tiles == stats.tiles);
  const auto whole = evaluate_photo (request, s.original);
  check (whole.plane && make_frame (*request, result).mask_displayed);
  _compare (*result.plane, *whole.plane,
            device == backend::cpu ? 2e-6 : .0004);
  _compare (result.pixels, whole.pixels,
            device == backend::cpu ? 2e-6 : .0004);
  return result;
}

void
_diagnostics (image_decoder type, backend device)
{
  scene s (type);
  const auto saved = encode_edit (cases::valid (s.image));
  const render_options file{ .region = {},
                             .purpose = render_purpose::export_file };
  const auto exported = evaluate_photo (s.request (file), s.original);
  const auto radius = s.mask (demosaic_mask::radius);
  const auto contrast = s.mask (demosaic_mask::contrast);
  auto mix = s.mask (demosaic_mask::dual);

  // EXIF 6 turns (x,y) into (height-1-y,x), after removing the sensor margin
  const auto center = height / 2;
  const auto ring = _tiled (s, radius, device);
  check (ring.plane->bounds () == pixel_rect{ 0, 0, height, width });
  close ((*ring.plane) (center, width / 2), 50. / 255, 1e-6);
  close ((*ring.plane) (height - 1, width / 2), 0, 0);
  close ((*ring.plane) (height - 5, width / 2), 31. / 255, 1e-6);
  const auto sharp = _tiled (s, contrast, device);
  _compare (sharp.pixels, ring.pixels, 1e-6);
  close ((*sharp.plane) (center, 20), 0, 1e-6);
  check ((*sharp.plane) (center, 120) > .98f);
  close (sharp.pixels (center, 120, 3), 1, 0);

  if (type != image_decoder::monochrome)
    {
      const auto dual = _tiled (s, mix, device);
      _compare (dual.pixels, ring.pixels, 1e-6);
      // at zero threshold even a shallow luminance ramp selects the
      // high-frequency pass
      close ((*dual.plane) (center, 20), 0, 2e-6);
      close ((*dual.plane) (center, 71), 1, 2e-6);
      auto unsharpened = s;
      cases::set (unsharpened.image.stack[1].params,
                  &demosaic_settings::sharpen, false);
      const auto plain = _tiled (unsharpened, mix, device);
      _compare (*plain.plane, *dual.plane, 2e-6);
    }
  check (encode_edit (cases::valid (s.image)) == saved);
  check (cases::refuses (
      [&]
        {
          mix.display.reset ();
          mix.purpose = render_purpose::export_file;
          s.request (mix);
        }));
  const auto after = evaluate_photo (s.request (file), s.original);
  check (!after.plane);
  _compare (exported.pixels, after.pixels, 0);

  s.image.stack.push_back ({ { 5 }, crop_settings{ .125f, .1f, .9f, .8f } });
  auto reduced = radius;
  reduced.grid = { .5 };
  _tiled (s, reduced, device);
  colorzones_settings zones{ .channel = zone_axis::lightness };
  zones.curves[0] = { { 0, .5 }, { 1, .75 } };
  s.image.stack.insert (s.image.stack.end () - 1, instance{ zones_id, zones });
  reduced.view = view_of<colorzones_settings> (zones_id, colorzones_view{});
  _tiled (s, reduced, device);
}

void
_offset (backend device)
{
  scene first (image_decoder::monochrome),
      shifted (image_decoder::monochrome, 13);
  for (float boost : { 0.f, .75f })
    {
      const auto render = [&] (scene &s)
        {
          cases::set (s.image.stack[1].params, &demosaic_settings::boost,
                      boost);
          return _tiled (s, s.mask (demosaic_mask::radius), device);
        };
      const auto a = render (first), b = render (shifted);
      _compare (*a.plane, *b.plane, 0);
      // one short half-span from the center. sigma = .50 + boost * (.5)^2
      close ((*b.plane) (height / 2, width / 2 + height / 2),
             (boost > 0 ? 68. : 50.) / 255, 1e-6);
      _compare (evaluate_photo (first.request (), first.original).pixels,
                evaluate_photo (shifted.request (), shifted.original).pixels,
                1e-6);
    }
}

void
_cache (backend device)
{
  scene s (image_decoder::bayer);
  render_dispatch engine ({ .device = device, .edge = 38 });
  render_stats stats;
  const auto run = [&] (render_options options)
    { return engine.render (s.request (options), s.original, {}, &stats); };
  const auto radius = s.mask (demosaic_mask::radius);
  const auto contrast = s.mask (demosaic_mask::contrast);
  const auto a = run (radius);
  check (a.plane && !stats.reused);
  const auto normal = run ({});
  check (!normal.plane && !stats.reused);
  const auto b = run (contrast);
  check (b.plane && !stats.reused);
  check (run (radius).plane && stats.reused);
  const render_options file{ .region = {},
                             .purpose = render_purpose::export_file };
  _compare (run (file).pixels, normal.pixels, 1e-6);
  cases::set (s.image.stack[2].params, &exposure_settings::ev, 2.f);
  const auto changed = run (file);
  check (!changed.plane && !stats.reused);
  close (changed.pixels (40, 20), 2 * normal.pixels (40, 20), .0001);
  _compare (run (radius).pixels, a.pixels, .0001);
}
}

int
main (int argc, char **argv)
{
  const auto device = argc == 1 ? backend::cpu
                      : std::string_view (argv[1]) == "vulkan"
                          ? backend::vulkan
                          : backend::opencl;
  _offset (device);
  for (const auto type : { image_decoder::bayer, image_decoder::xtrans,
                           image_decoder::monochrome })
    _diagnostics (type, device);
  _cache (device);
}
