/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "codecs/input.h"
#include "ops/exposure/settings.h"
#include "session/edited_export.h"
#include "tests/unit/INPUT/fixtures.h"
#include "tests/unit/support/edits.h"
#include "tests/unit/support/profile.h"
#include "ui/bauhaus/controls.h"
#include "ui/views/darkroom.hpp"

#include <algorithm>
#include <cstring>
#include <future>
#include <glib/gi18n.h>
#include <link.h>

using namespace dt;
namespace fs = std::filesystem;

static void
_settle (darkroom &room)
{
  while (room.busy ())
    g_main_context_iteration (nullptr, true);
  if (!room.error ().empty ())
    g_error ("darkroom failed: %s", room.error ().c_str ());
}

static void
_cli (const fs::path &catalog, version_id version, const fs::path &output)
{
  auto *launcher = g_subprocess_launcher_new (G_SUBPROCESS_FLAGS_NONE);
  for (const char *key :
       { "DISPLAY", "WAYLAND_DISPLAY", "DBUS_SESSION_BUS_ADDRESS" })
    g_subprocess_launcher_unsetenv (launcher, key);
  GError *error = nullptr;
  auto *child = g_subprocess_launcher_spawn (
      launcher, &error, DT_CLI_PATH, catalog.c_str (),
      std::to_string (version.value).c_str (), output.c_str (), nullptr);
  if (!child || !g_subprocess_wait_check (child, nullptr, &error))
    g_error ("CLI failed: %s", error->message);
  g_object_unref (child);
  g_object_unref (launcher);
}

static image_buffer
_read (const fs::path &path)
{
  const auto decoded
      = decode_source (pinned_source::read (path).value (),
                       decode_quality::full, DT_COLORSPACE_LIN_REC709);
  if (decoded.facts.embedded_profile->id ()
          != linear_icc (DT_COLORSPACE_LIN_REC709).id ()
      || decoded.rgb ().bounds () != pixel_rect{ 0, 0, 5, 3 })
    g_error ("wrong output profile or geometry");
  return decoded.rgb ();
}

static cases::rgba
_sample (const image_buffer &image, int i)
{
  cases::rgba result;
  for (int c = 0; c < 4; ++c)
    result[c] = image (i % 5, i / 5, c);
  return result;
}

int
main ()
{
  cases::profile paths;
  const auto source = paths.home / "chart.tif";
  const auto queued = paths.output / "queued.tif";
  const auto cli = paths.output / "reopened.tif";
  cases::write_chart (source);
  auto *app = gtk_application_new ("org.darktable.test.pilot",
                                   G_APPLICATION_NON_UNIQUE);
  if (!g_application_register (G_APPLICATION (app), nullptr, nullptr))
    return 1;

  // hold the export in the queue until both its editor and catalog have closed
  work_queue exports;
  std::promise<void> release;
  auto gate = exports.submit ([wait = release.get_future ()] (std::stop_token)
                                { wait.wait (); });
  std::optional<job<file_result>> delivery;
  std::weak_ptr<const render_request> pending;
  version_id version;
  edit saved;
  constexpr instance_id first{ 4 }, second{ 7 }, lab{ 2 };
  constexpr mask_id shared{ 5 };
  {
    catalog_store store (paths.database);
    edit_events events;
    version = import_source (store, events, source);
    auto seed = document_session::open (store, version);
    saved = *seed.editor.current ();
    saved.working = DT_COLORSPACE_LIN_REC709;
    saved.output.type = DT_COLORSPACE_LIN_REC709;
    saved.stack = { { first, exposure_settings{}, true, shared },
                    { second, exposure_settings{}, true, shared },
                    { lab, defaults ("colorize"), false } };
    saved.masks = {
      { shared,
        { first, threshold{ guide::candidate, channel::red, .5f }, .5f } }
    };
    seed.editor.apply (cases::valid (saved));
    if (!seed.save (store, events))
      return 2;

    work_queue workers{ 2 };
    darkroom room (app, store, events, workers);
    if (!room.open (version))
      return 3;
    _settle (room);
    const auto image = room.current ();
    const auto &doc = image->document;
    const auto id = doc.editor.id ();
    gtk_spin_button_set_value (bauhaus::entry (room.exposure_slider (first)),
                               1);
    gtk_spin_button_set_value (bauhaus::entry (room.exposure_slider (second)),
                               -1);
    cases::set (saved.stack[0].params, &exposure_settings::ev, 1);
    cases::set (saved.stack[1].params, &exposure_settings::ev, -1);
    if (!doc.dirty () || *doc.editor.current () != saved)
      return 4;
    auto pinned = pin_export (doc.editor.current (), doc.resources,
                              { { 0, 0, 5, 3 } }, { queued });
    pending = pinned.request;
    delivery = submit_export (exports, std::move (pinned), deliver_file);

    if (image->actions.send (id, set_enabled{ lab, true })
        != action_result::changed)
      return 5;
    saved.stack[2].enabled = true;
    if (image->actions.send (id, delete_instance{ second })
            != action_result::changed
        || room.exposure_slider (second))
      return 6;
    if (image->actions.send (id, undo{}) != action_result::changed
        || *doc.editor.current () != saved || !room.exposure_slider (second)
        || !room.save ())
      return 7;
    _settle (room);
    if (doc.dirty ())
      return 7;
    gtk_window_close (room.window ());
  }
  if (gtk_application_get_windows (app) || pending.expired ()
      || delivery->status () != job_status::accepted)
    return 8;

  _cli (paths.database, version, cli);
  const auto disk = _read (cli);
  // the masked 1.125 red sample through Lab, from a separate evaluation of the
  // tint HSL(0, .5, .5) mixed with half of the lightness
  constexpr cases::rgba red{ .831526178f, .289293625f, .288235824f, .25f };
  for (int c = 0; c < 3; ++c)
    if (!(std::abs (disk (0, 1, c) - red[c]) < .000005f))
      return 9;

  {
    catalog_store store (paths.database);
    edit_events events;
    work_queue workers{ 2 };
    darkroom room (app, store, events, workers);
    if (!room.open (version))
      return 10;
    const auto monitor = bind_target (saved.output);
    const auto proof = bind_target (
        { DT_COLORSPACE_SRGB, "", DT_INTENT_PERCEPTUAL, 0, 203 });
    room.toggle_second ();
    _settle (room);
    const auto root = room.current ()->document.editor.current ();
    const auto primary = room.view ()->accepted ();
    room.set_proof (proof);
    _settle (room);
    const auto secondary = room.view (true)->accepted ();
    if (*root != saved || !primary || !secondary
        || primary->request->closure.root != root
        || secondary->request->closure.root != root
        || primary->id.view == secondary->id.view
        || primary->frame->delivery != monitor
        || primary->frame->display->proof
        || room.view ()->accepted ()->frame->display->proof != proof
        || secondary->frame->display->proof != proof)
      return 11;
    if (dl_iterate_phdr (
            [] (dl_phdr_info *module, size_t, void *) -> int
              {
                return std::strstr (module->dlpi_name, "libgtk-3.so")
                       || std::strstr (module->dlpi_name, "libgdk-3.so");
              },
            nullptr))
      return 12;

    // all three outputs are linear Rec.709. only the sRGB proof clips to the
    // device range.
    for (int i = 0; i < 15; ++i)
      {
        auto patch = _sample (disk, i);
        if (patch[3] != cases::chart[i][3]
            || !cases::matches (_sample (primary->frame->pixels, i), patch))
          return 13;
        for (int c = 0; c < 3; ++c)
          patch[c] = std::clamp (patch[c], 0.f, 1.f);
        if (!cases::matches (_sample (secondary->frame->pixels, i), patch))
          return 14;
      }

    // an edit made in response to the commit is saved as well
    const auto image = room.current ();
    const auto set = [&] (float ev)
      {
        image->actions.send (image->document.editor.id (),
                             set_exposure{ first, exposure_field::ev, ev });
      };
    set (2);
    auto edit_again = events.subscribe (
        [&] (const edit_event &event)
          {
            if (std::holds_alternative<saved_edit> (event))
              set (3);
          });
    if (!room.save ())
      return 15;
    _settle (room);
    if (image->document.dirty ())
      return 15;
    const auto persisted = document_session::open (store, version);
    if (persisted.editor.current ()
            ->stack[0]
            .params.as<exposure_settings> ()
            .ev
        != 3)
      return 16;
    edit_again.reset ();

    // one that answers every save is not lost in silence
    float next = 3;
    auto endless = events.subscribe (
        [&] (const edit_event &event)
          {
            if (std::holds_alternative<saved_edit> (event))
              set (next += .5f);
          });
    set (-1);
    gtk_window_close (room.window ());
    while (room.busy ())
      g_main_context_iteration (nullptr, true);
    if (!room.window () || !image->document.dirty ()
        || room.save_error () != _ ("new edits remain unsaved"))
      return 21;
    endless.reset ();
    set (2);

    // a listener may also close its receiver before save returns
    auto close = events.subscribe (
        [&] (const edit_event &event)
          {
            if (std::holds_alternative<saved_edit> (event))
              gtk_window_close (room.window ());
          });
    if (!room.save ())
      return 17;
    _settle (room);
    if (image->document.dirty () || room.window ())
      return 17;
  }
  if (gtk_application_get_windows (app))
    return 18;
  g_object_unref (app);

  release.set_value ();
  exports.drain ();
  gate->get ();
  if (delivery->get ().status != file_status::delivered || !pending.expired ())
    return 19;
  const auto original = _read (queued);
  if (!cases::matches (_sample (original, 0), cases::crossing.second)
      || !cases::matches (_sample (original, 1), cases::below.second)
      || !cases::matches (_sample (original, 5), { 1.125f, 0, 0, .25f }))
    return 20;
}
