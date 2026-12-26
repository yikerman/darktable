/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

// changes of the colors of a document, and which original belongs to them

#include "catalog/library.h"
#include "codecs/input.h"
#include "ops/exposure/settings.h"
#include "runtime/photo.h"
#include "session/decoded_originals.h"
#include "session/edit_switch.h"
#include "tests/unit/COLOR_BOUNDARY/check.h"
#include "tests/unit/INPUT/fixtures.h"
#include "tests/unit/support/edits.h"
#include "tests/unit/support/profile.h"

#include <latch>

using namespace dt;
using cases::check;

constexpr dt_color_target_t wide{ DT_COLORSPACE_PQ_REC2020, "",
                                  DT_INTENT_RELATIVE_COLORIMETRIC, 0, 600 };

static action_result
_send (bound_image &image, color_change change)
{
  return image.actions.send (image.document.editor.id (),
                             set_colors{ std::move (change) });
}

static void
_history (catalog_store &store, edit_events &events, version_id photo,
          version_id sensor)
{
  bound_image image (store, photo, events);
  auto &doc = image.document;
  auto &editor = doc.editor;
  const auto start = editor.current ();
  const auto profile = linear_icc (DT_COLORSPACE_LIN_REC2020),
             unused = linear_icc (DT_COLORSPACE_LIN_REC709);
  int events_seen = 0;
  const auto listener = events.subscribe (
      [&] (const edit_event &event)
        {
          if (const auto *change = std::get_if<live_edit> (&event))
            {
              // the first ones change nothing of the stack
              check (++events_seen > 3 || change->affected.empty ());
            }
        });

  // each choice is one step, and leaves the others alone
  const input_color input{ DT_COLORSPACE_FILE, doc.own (profile),
                           color_gamut::rec709 };
  doc.own (unused);
  check (_send (image, { .input = input }) == action_result::changed);
  check (_send (image, { .working = DT_COLORSPACE_PROPHOTO_RGB })
         == action_result::changed);
  check (_send (image, { .output = output_color{ wide } })
         == action_result::changed);
  check (editor.revisions ().size () == 4 && events_seen == 3);
  auto expected = *start;
  expected.color = input;
  expected.working = DT_COLORSPACE_PROPHOTO_RGB;
  expected.output = wide;
  check (*editor.current () == expected);
  check (_send (image, { .input = input, .output = output_color{ wide } })
         == action_result::unchanged);
  image.actions.send (editor.id (), undo{});
  check (editor.current ()->output == start->output
         && editor.current ()->working == DT_COLORSPACE_PROPHOTO_RGB);
  image.actions.send (editor.id (), redo{});
  check (*editor.current () == expected);

  // what cannot be is refused, and the edit stays
  for (const auto &wrong :
       { color_change{ .input = input_color{ DT_COLORSPACE_FILE } },
         color_change{ .input
                       = input_color{ DT_COLORSPACE_SRGB, profile.id () } },
         color_change{ .input = input_color{ DT_COLORSPACE_XYZ } },
         color_change{ .working = DT_COLORSPACE_SRGB },
         color_change{ .output
                       = output_color{ { DT_COLORSPACE_FILE, "",
                                         DT_INTENT_PERCEPTUAL, 0, 0 } } },
         color_change{ .output = output_color{ wide, profile.id () } } })
    check (_send (image, wrong) == action_result::rejected);
  check (editor.revisions ().size () == 4 && *editor.current () == expected);

  // not in the middle of a gesture
  image.actions.send (
      editor.id (),
      add_instance{ { instance_id{ 1 }, exposure_settings{ 1 } } });
  const auto drag = image.actions.begin (editor.id (), instance_id{ 1 });
  check (drag.has_value ());
  check (_send (image, { .working = DT_COLORSPACE_LIN_REC709 })
         == action_result::rejected);
  image.actions.send (editor.id (), end_drag{ *drag, true });

  // the bytes of a profile are saved with the edit that uses them, others not
  check (doc.save (store, events));
  const auto again = document_session::open (store, photo);
  check (*again.editor.current () == *editor.current ());
  check (again.resources.assets.size () == 1);
  check (again.resources.assets.at (profile.id ()) == profile);

  // a sensor has no sRGB samples
  bound_image raw (store, sensor, events);
  raw.document.editor.initialize (initial_edit (decode_original (
      *raw.document.editor.current (), raw.document.resources)));
  check (_send (raw, { .input = input_color{ DT_COLORSPACE_SRGB } })
         == action_result::rejected);
  check (_send (raw, { .input = input_color{ DT_COLORSPACE_LIN_REC2020 } })
         == action_result::changed);
}

// wait for the decoding that runs
static bool
_arrives (decoded_originals &originals)
{
  while (originals.busy ())
    if (originals.poll ())
      return true;
  return false;
}

static revision_resources
_available (const pinned_source &file)
{
  revision_resources result;
  result.originals.emplace (file.id (), file);
  return result;
}

static void
_originals (const pinned_source &file)
{
  auto available = _available (file);
  const auto decode = [&] (const edit &image)
    {
      return std::make_shared<const decoded_image> (
          decode_original (image, available));
    };
  const auto start = initial_edit (decode_source (file));
  const auto changed = [&] (const color_change &change)
    { return cases::valid (with_colors (*start, change)); };
  decoded_originals originals (decode (*start));
  work_queue workers (1);
  const auto want = [&] (std::vector<valid_edit> edits)
    { originals.want (edits, available, workers, {}); };

  // what is not in the samples decodes nothing
  auto other = with_colors (
      *start, { .input = input_color{ .gamut = color_gamut::rec709 },
                .output = output_color{ wide } });
  other.stack.push_back ({ instance_id{ 1 }, exposure_settings{ 1 } });
  want ({ cases::valid (other) });
  check (!originals.busy ());
  check (originals.find (other) == originals.first ());

  // another space does, and undo finds the first one
  const auto spaced = changed ({ .working = DT_COLORSPACE_LIN_REC2020 }),
             assigned
             = changed ({ .input = input_color{ DT_COLORSPACE_LIN_REC2020 } });
  want ({ spaced });
  check (originals.busy () && !originals.find (*spaced));
  check (_arrives (originals));
  want ({ spaced });
  check (!originals.busy ());
  check (matches (*spaced, *originals.find (*spaced)));
  check (originals.find (*start) == originals.first ());

  // two screens, the first one first. what is on neither is dropped
  want ({ assigned, spaced, start });
  check (_arrives (originals));
  want ({ start, assigned });
  check (!originals.busy () && originals.find (*assigned)
         && !originals.find (*spaced));

  // a result that nobody waits for any more is dropped when it arrives
  std::latch hold (1);
  const auto blocker = workers.submit (
      [&] (std::stop_token)
        {
          hold.wait ();
          return 0;
        });
  want ({ spaced });
  want ({ start });
  want ({ changed ({ .working = DT_COLORSPACE_PROPHOTO_RGB }) });
  hold.count_down ();
  const auto last = changed ({ .working = DT_COLORSPACE_PROPHOTO_RGB });
  while (!originals.find (*last))
    {
      check (originals.busy ());
      check (_arrives (originals));
      want ({ last });
    }
  check (!originals.find (*spaced) && !originals.busy ());

  // one that cannot be decoded says so once
  const pinned_asset broken (std::array<std::uint8_t, 4>{ 1, 2, 3, 4 });
  available.assets.emplace (broken.id (), broken);
  const auto wrong
      = changed ({ .input = input_color{ DT_COLORSPACE_FILE, broken.id () } });
  for (int i = 0; i < 2; ++i)
    {
      want ({ wrong });
      check (cases::refuses ([&] { _arrives (originals); }));
      want ({ wrong, spaced });
      check (_arrives (originals) && originals.find (*spaced));
      want ({ wrong });
      check (!originals.busy ());
      want ({ start });
    }

  // each window can have a different binding that failed
  const auto other_wrong
      = changed ({ .input = input_color{ DT_COLORSPACE_FILE, broken.id () },
                   .working = DT_COLORSPACE_PROPHOTO_RGB });
  for (int i = 0; i < 2; ++i)
    {
      want ({ wrong, other_wrong });
      check (cases::refuses ([&] { _arrives (originals); }));
    }
  want ({ wrong, other_wrong });
  check (!originals.busy ());
  want ({ wrong });
  want ({ wrong, other_wrong });
  check (cases::refuses ([&] { _arrives (originals); }));
  want ({ wrong, other_wrong });
  check (!originals.busy ());
}

// the profile of a sensor is not in its samples
static void
_sensor (const pinned_source &file)
{
  auto available = _available (file);
  const auto wide_icc = linear_icc (DT_COLORSPACE_LIN_REC2020);
  available.assets.emplace (wide_icc.id (), wide_icc);
  const auto start = initial_edit (decode_source (file));
  const auto original = decode_original (*start, available);
  for (const auto &change :
       { color_change{ .input = input_color{ DT_COLORSPACE_LIN_REC709 } },
         color_change{ .input
                       = input_color{ DT_COLORSPACE_FILE, wide_icc.id () } },
         color_change{ .working = DT_COLORSPACE_PROPHOTO_RGB } })
    check (matches (with_colors (*start, change), original));
}

int
main ()
{
  const cases::profile paths;
  const auto chart = paths.output / "chart.tif",
             bayer = paths.output / "bayer.dng";
  cases::write_chart (chart);
  cases::write_bayer (bayer);
  catalog_store store (paths.database);
  edit_events events;
  const auto photo = import_source (store, events, chart),
             sensor = import_source (store, events, bayer);
  _history (store, events, photo, sensor);
  _originals (pinned_source::read (chart).value ());
  _sensor (pinned_source::read (bayer).value ());
}
