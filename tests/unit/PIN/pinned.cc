/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ops/exposure/settings.h"
#include "ops/overlay/settings.h"
#include "session/jobs/pinned_export.h"
#include "tests/unit/support/edits.h"
#include "tests/unit/support/profile.h"

#include <latch>

using namespace dt;

static constexpr instance_id first{ 1 }, second{ 2 };
static constexpr revision_id layer{ 7 };
static constexpr mask_id raster{ 3 };

static bool
_inspect (const pinned_export &input, std::stop_token)
{
  const auto &request = *input.request;
  const auto &closure = request.closure;
  const auto &other = *closure.resources.revisions.at (layer);
  const auto &asset = std::get<asset_id> (other.masks.at (raster).value);
  return request.options.purpose == render_purpose::export_file
         && request.options.depth == precision::u16
         && request.options.dithering == dither::automatic
         && request.delivery.settings.type == DT_COLORSPACE_PQ_REC2020
         && request.delivery.settings.peak == 1500
         && request.original ().bytes ().front () == 11
         && closure.root->stack.at (0).params.as<exposure_settings> ().ev == 1
         && closure.order.front () == revision_stage{ layer, first }
         && closure.resources.originals.at (other.source)->bytes ().front ()
                == 22
         && other.stack.at (0).params.as<exposure_settings> ().ev == -1
         && closure.resources.assets.at (asset).bytes ().front () == 33
         && input.output.format == export_format::tiff
         && input.output.collision == collision_policy::skip
         && input.output.path.is_absolute ()
         && input.output.path.filename () == "A.tiff"
         && input.output.metadata.at ("artist") == "Ada";
}

int
main ()
{
  cases::profile paths;
  std::latch published{ 1 };
  work_queue queue;
  std::promise<void> release, finish;
  auto gate = queue.submit ([ready = release.get_future ()] (std::stop_token)
                              { ready.wait (); });
  std::optional<job<bool>> queued;
  std::weak_ptr<const render_request> live; // owns both edits
  std::optional<job<int>> late;
  {
    const pinned_source a (std::array<std::uint8_t, 1>{ 11 }),
        b (std::array<std::uint8_t, 1>{ 22 });
    const pinned_asset asset (std::array<std::uint8_t, 1>{ 33 });
    edit foreground{}, background{};
    foreground.source = a.id ();
    foreground.stack = { { first, exposure_settings{} },
                         { second, overlay_settings{ layer, first } } };
    background.source = b.id ();
    background.stack = { { first, exposure_settings{ -1 }, true, raster },
                         { second, exposure_settings{ 2 } } };
    background.masks = { { raster, { first, asset.id () } } };
    edit_session editor (cases::valid (foreground)),
        other (cases::valid (background));
    revision_resources available{ { { layer, other.accepted () } },
                                  { { asset.id (), asset } },
                                  { { a.id (), a }, { b.id (), b } } };
    auto *selected = &editor;
    const auto drag = editor.begin (first).value ();
    foreground.stack.front ().params = exposure_settings{ 1 };
    editor.update (drag, cases::valid (foreground));

    render_options options{ { 7, 13, 5, 3 } };
    options.depth = precision::u16;
    options.dithering = dither::automatic;
    export_output output{ "A.tiff" };
    output.metadata["artist"] = "Ada";
    auto target = bind_target (
        { DT_COLORSPACE_PQ_REC2020, "", DT_INTENT_PERCEPTUAL, 0, 1500 });
    auto pinned = pin_export (selected->current (), available, options, output,
                              target);
    live = pinned.request;
    queued = submit_export (queue, std::move (pinned), _inspect);

    selected = &other;
    editor.cancel (drag);
    background.stack.front ().params = exposure_settings{ 4 };
    selected->apply (cases::valid (background));
    options.depth = precision::u8;
    output.path = paths.output / "B.tiff";
    output.collision = collision_policy::replace;
    output.metadata.clear ();
    target.settings.peak = 2000;
    late = submit_export (
        queue,
        pin_export (selected->current (), available, options, output, target),
        [&published, ready = finish.get_future ()] (const pinned_export &,
                                                    std::stop_token)
          {
            published.count_down ();
            ready.wait ();
            return 42;
          });

    available.revisions.clear ();
    try
      {
        pin_export (editor.current (), available, options, output);
        return 1;
      }
    catch (const std::invalid_argument &)
      {
      }
    output.path.clear ();
    try
      {
        pin_export (selected->current (), available, options, output);
        return 2;
      }
    catch (const std::invalid_argument &)
      {
      }
  }

  if (live.expired () || queued->status () != job_status::accepted)
    return 3;
  queue.close ();
  release.set_value ();
  published.wait ();
  late->cancel ();
  finish.set_value ();
  queue.drain ();
  gate->get ();
  if (!queued->get () || !live.expired ())
    return 4;
  if (late->get () != 42 || late->status () != job_status::completed)
    return 5;
}
