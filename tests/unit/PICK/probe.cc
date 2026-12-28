/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ops/exposure/settings.h"
#include "tests/unit/RAW_LAYOUT/fixtures.h"
#include "tests/unit/support/edits.h"
#include "tests/unit/support/profile.h"
#include "ui/views/darkroom.hpp"

#include <cmath>

using namespace dt;

int
main ()
{
  cases::profile paths;
  catalog_store store (paths.database);
  edit_events events;
  work_queue workers (2);
  const auto path = paths.home / "chart.tif",
             mosaic = paths.home / "camera.dng";
  cases::write_chart (path);
  // a fresh photo without clipped highlights gets one automatic undo entry
  cases::write_sensor (
      mosaic, { .kind = input_kind::bayer, .orientation = 6 },
      [] (int, int) { return 1.f; },
      [] (TIFF *raw)
        {
          const std::uint32_t area[]{ 1, 3, 4, 8 };
          TIFFSetField (raw, TIFFTAG_ACTIVEAREA, area);
        });
  const auto a = import_source (store, events, path);
  const auto b = import_source (store, events, mosaic);
  const instance_id target{ 3 };
  {
    auto doc = document_session::open (store, a);
    edit value = *doc.editor.current ();
    value.working = DT_COLORSPACE_LIN_REC709;
    value.stack.push_back ({ target, exposure_settings{} });
    doc.editor.apply (cases::valid (value));
    if (!doc.save (store, events))
      return 1;
  }
  auto *app = gtk_application_new ("org.darktable.test.picker",
                                   G_APPLICATION_NON_UNIQUE);
  if (!g_application_register (G_APPLICATION (app), nullptr, nullptr))
    return 2;
  {
    darkroom room (app, store, events, workers);
    auto settle = [&]
      {
        while (room.busy ())
          g_main_context_iteration (nullptr, true);
        if (!room.error ().empty ())
          g_error ("cannot render %s", room.error ().c_str ());
      };
    if (!room.open (a))
      return 3;
    settle ();
    const auto first = room.current ();
    const auto root = first->document.editor.current ();
    room.observe ({ { measurement_kind::picker,
                      measurement_space::working,
                      { 3, 0, 1, 1 },
                      target },
                    { measurement_kind::waveform,
                      measurement_space::delivery,
                      { 0, 0, 5, 3 } } });
    settle ();
    const auto view = room.view ();
    const auto frame = view->accepted ();
    if (frame->frame->observations.size () != 2 || first->document.dirty ()
        || first->document.editor.current () != root
        || first->document.editor.undo ())
      return 4;
    const auto &waveform
        = std::get<scope_counts> (frame->frame->observations.back ().values);
    if (waveform.columns != 5)
      return 5;
    const auto monitor = bind_target (
        { DT_COLORSPACE_LIN_REC709, "", DT_INTENT_PERCEPTUAL, 0, 203 });
    const auto paper = bind_target (
        { DT_COLORSPACE_SRGB, "", DT_INTENT_PERCEPTUAL, 0, 203 });
    room.set_monitor (monitor);
    room.set_proof (paper);
    room.toggle_second ();
    room.observe ({ { measurement_kind::histogram,
                      measurement_space::proof,
                      { 0, 0, 5, 3 } } },
                  true);
    settle ();
    const auto &proof
        = room.view (true)->accepted ()->frame->observations.front ();
    if (proof.request.space != measurement_space::proof
        || first->document.dirty ())
      return 6;
    auto proposed = exposure_suggestion::from (*view, 0, {}).value ();
    auto stale = proposed;
    if (!(std::abs (proposed.ev () - std::log2 (.1845f / .5f)) < .00001f)
        || !proposed.accept (*view, *first) || proposed.accept (*view, *first))
      return 7;
    first->actions.send (first->document.editor.id (), undo{});
    if (first->document.editor.current () != root
        || stale.accept (*view, *first))
      return 8;
    settle ();
    auto prior = exposure_suggestion::from (*view, 0, {}).value ();
    if (!room.open (a))
      return 9;
    settle ();
    if (prior.accept (*room.view (), *room.current ())
        || room.current ()->document.dirty ())
      return 10;

    if (!room.open (b))
      return 11;
    settle ();
    const auto camera = room.current ();
    if (camera->document.editor.current ()->input.kind != input_kind::bayer
        || camera->document.editor.undo ()
        || room.view ()->accepted ()->frame->pixels.bounds ()
               != pixel_rect{ 0, 0, 3, 5 })
      return 12;
    if (!room.save () || !room.open (b))
      return 13;
    settle ();
    if (room.current ()->document.dirty ()
        || *room.current ()->document.editor.current ()
               != *camera->document.editor.current ())
      return 14;
  }
  workers.drain ();
  g_object_unref (app);
}
