/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "session/camera_session.hpp"
#include "session/prepare_import.h"

#include <algorithm>
#include <cctype>
#include <format>

namespace dt::camera
{
namespace fs = std::filesystem;

static void
_component (const std::string &name)
{
  if (name.empty () || name == "." || name == ".."
      || name.find ('/') != std::string::npos
      || name.find ('\0') != std::string::npos)
    throw std::invalid_argument ("invalid camera filename or session name");
}

static std::string
_filename (const destination &settings, const fs::path &file, unsigned number)
{
  const auto &pattern = settings.pattern;
  std::string name;
  for (std::size_t i = 0; i < pattern.size ();)
    {
      if (pattern[i] != '{')
        {
          name += pattern[i++];
          continue;
        }
      const auto end = pattern.find ('}', i);
      if (end == std::string::npos)
        throw std::invalid_argument ("incomplete camera filename pattern");
      const auto key = pattern.substr (i + 1, end - i - 1);
      if (key == "jobcode")
        name += settings.jobcode;
      else if (key == "sequence")
        name += std::format ("{:04}", number);
      else if (key == "file")
        name += file.stem ().string ();
      else
        throw std::invalid_argument ("unknown camera filename field");
      i = end + 1;
    }
  _component (name);
  return name;
}

session::session (address id, std::unique_ptr<device> camera,
                  destination settings)
    : id (std::move (id)), camera (std::move (camera))
{
  start (std::move (settings));
}

session::~session ()
{
  try
    {
      live (false, {});
    }
  catch (...)
    {
    } // an unplug still releases the device
}

void
destination::validate () const
{
  _component (jobcode);
  _filename (*this, "test.raw", 1);
  if (directory.empty ())
    throw std::invalid_argument ("select a session folder");
}

void
session::start (destination next)
{
  next.validate ();
  const auto path = fs::absolute (next.directory) / next.jobcode;
  fs::create_directories (path);
  if (!fs::is_directory (fs::symlink_status (path)))
    throw std::invalid_argument ("invalid session folder");
  folder = fs::canonical (path);
  output = std::move (next);
  counter = 0;
  last_stem.clear ();
  extensions.clear ();
}

std::vector<property>
session::settings (std::stop_token stop)
{
  return camera->settings (stop);
}

void
session::set (const std::string &key, const value &next, std::stop_token stop)
{
  const auto controls = settings (stop);
  const auto p = std::ranges::find (controls, key, &property::key);
  if (p == controls.end () || !p->writable
      || p->current.index () != next.index ())
    throw std::invalid_argument ("camera property changed or unavailable");
  if (const auto *f = std::get_if<float> (&next);
      f && !(*f >= p->minimum && *f <= p->maximum))
    throw std::invalid_argument ("camera setting outside its range");
  if (const auto *s = std::get_if<std::string> (&next);
      s
      && (s->find ('\0') != std::string::npos
          || (!p->choices.empty ()
              && std::ranges::find (p->choices, *s) == p->choices.end ())))
    throw std::invalid_argument ("camera setting unavailable");
  camera->set (key, next, stop);
}

void
session::live (bool enabled, std::stop_token stop)
{
  if (streaming == enabled)
    return;
  if (enabled)
    {
      if (!supports ().preview)
        throw std::invalid_argument ("camera does not support live view");
      const auto controls = settings (stop);
      for (const auto &p : controls)
        if ((p.key == "eosviewfinder" || p.key == "viewfinder") && p.writable
            && std::holds_alternative<bool> (p.current))
          {
            if (!std::get<bool> (p.current))
              {
                camera->set (p.key, true, stop);
                viewfinder = p;
              }
            break;
          }
    }
  else if (viewfinder)
    {
      camera->set (viewfinder->key, viewfinder->current, stop);
      viewfinder.reset ();
    }
  streaming = enabled;
}

pinned_source
session::preview (std::stop_token stop)
{
  if (!streaming)
    throw std::logic_error ("live view is off");
  return camera->preview (stop);
}

arrival
session::receive (catalog_store &store, const object &file,
                  std::stop_token stop)
{
  _component (file.name);
  const fs::path name (file.name);
  auto extension = name.extension ().string ();
  std::ranges::transform (extension, extension.begin (),
                          [] (unsigned char c) { return std::tolower (c); });
  if ((output.defaults.ignore_jpeg
       && (extension == ".jpg" || extension == ".jpeg"))
      || (output.defaults.raw_only && !raw_extension (extension)))
    return { file, {}, {} };
  check_canceled (stop);
  const auto original = camera->download (file, false, stop);
  // cameras can report both the direct capture reply and a file-added
  // event. a path on camera can also be reused for the very next shot
  if (std::holds_alternative<resolved_source> (
          resolve_source (store, original.id ())))
    return { file, {}, {} };

  // preserve the same sequence number for RAW and JPEG companions
  const auto stem = file.folder + "/" + name.stem ().string ();
  auto number = counter;
  if (stem != last_stem || extensions.contains (extension))
    ++number;
  fs::path path;
  const bool numbered
      = output.pattern.find ("{sequence}") != std::string::npos;
  for (unsigned collision = 0;; ++collision)
    {
      auto basename = _filename (output, name, number);
      if (collision && !numbered)
        basename += "-" + std::to_string (collision);
      path = folder / (basename + name.extension ().string ());
      // skip occupied names before staging a large file. copy_original
      // still publishes exclusively if a second writer wins this race
      const auto entry = fs::symlink_status (path);
      if (!fs::exists (entry))
        {
          try
            {
              // once bytes are in hand, cancellation or unplug must not lose
              // a completed transfer, even for a camera with volatile storage
              copy_original (path, original);
              break;
            }
          catch (const std::system_error &e)
            {
              if (e.code () != std::errc::file_exists)
                throw;
            }
        }
      // an interrupted import can leave a verified original without a catalog
      // entry
      else if (fs::is_regular_file (entry)
               && fs::file_size (path) == original.bytes ().size ()
               && std::holds_alternative<resolved_source> (
                   resolve_source (original.id (), path)))
        break;
      if (numbered)
        ++number;
    }
  if (number != counter)
    extensions.clear ();
  counter = number;
  last_stem = stem;
  extensions.insert (extension);

  try
    {
      import_assets assets{ &store };
      auto photo = prepare_photo_import (read_import_file (path),
                                         output.defaults, {}, &assets);
      if (photo.defaults->source != original.id ())
        throw std::runtime_error ("transferred file changed");
      photo.initial.metadata.emplace ("jobcode", output.jobcode);
      edit_events events;
      const auto version
          = import_photos (store, events, std::span{ &photo, 1 }).front ();
      return { file, std::move (path), version };
    }
  catch (const std::exception &e)
    {
      throw std::runtime_error (
          std::format ("camera file saved at {} but not imported - {}",
                       path.string (), e.what ()));
    }
}

static std::vector<std::string>
_bracket (const std::vector<property> &settings, const sequence &shots)
{
  const auto manual = std::ranges::find_if (
      settings, [] (const auto &p)
        { return p.key == "expprogram" || p.key == "autoexposuremode"; });
  const auto p = std::ranges::find (settings, "shutterspeed", &property::key);
  if (manual == settings.end ()
      || !std::holds_alternative<std::string> (manual->current)
      || !std::get<std::string> (manual->current).starts_with ('M')
      || p == settings.end () || !p->writable
      || !std::holds_alternative<std::string> (p->current))
    throw std::invalid_argument (
        "bracketing needs manual exposure and a selectable shutter speed");
  const auto where
      = std::ranges::find (p->choices, std::get<std::string> (p->current));
  const auto span = shots.brackets * shots.step;
  if (where - p->choices.begin () < span || p->choices.end () - where <= span)
    throw std::invalid_argument ("bracket exceeds available shutter speeds");
  std::vector<std::string> plan;
  for (int i = -span; i <= span; i += shots.step)
    {
      const auto &speed = where[i];
      if (speed.empty () || speed.starts_with ("bulb")
          || speed.starts_with ("Bulb") || speed.starts_with ("BULB"))
        throw std::invalid_argument ("bulb mode cannot be bracketed");
      plan.push_back (speed);
    }
  return plan;
}

static void
_delay (device &camera, std::chrono::milliseconds delay, std::stop_token stop)
{
  if (delay.count ())
    {
      std::mutex mutex;
      std::unique_lock lock (mutex);
      using clock = std::chrono::steady_clock;
      const auto end = clock::now () + delay;
      std::condition_variable_any interrupted;
      while (!stop.stop_requested () && clock::now () < end)
        {
          const auto deadline = std::min (
              end, clock::now () + std::chrono::milliseconds (500));
          interrupted.wait_until (lock, stop, deadline, [] { return false; });
          if (!stop.stop_requested ())
            camera.keep_alive (stop);
        }
    }
  check_canceled (stop);
}

void
session::capture (catalog_store &store, const sequence &shots,
                  const notification &report, std::stop_token stop)
{
  if (!supports ().capture || shots.key.empty () || shots.count < 1
      || shots.count > 9999 || shots.brackets < 0 || shots.brackets > 5
      || shots.step < 1 || shots.step > 9 || shots.delay.count () < 0
      || shots.delay > std::chrono::seconds (60))
    throw std::invalid_argument (
        "invalid capture sequence or unavailable shutter");
  check_canceled (stop);
  const auto prefix = "capture/" + shots.key + "/";
  if (find_handoff (store, prefix + "0"))
    throw std::invalid_argument ("this capture has already been requested");
  const auto speeds = shots.brackets ? _bracket (settings (stop), shots)
                                     : std::vector<std::string>{};
  const auto receiver = "camera/" + id.model + "/" + id.port;
  const auto restore = [&]
    {
      if (shots.brackets)
        camera->set ("shutterspeed", speeds[shots.brackets], {});
    };
  for (int i = 0; i < shots.total (); ++i)
    {
      _delay (*camera, shots.delay, stop);
      const bool bracket = shots.brackets != 0;
      const auto speed = bracket ? speeds[i % speeds.size ()] : std::string{};
      const auto payload = (folder / output.pattern).string () + "\n" + speed;
      const handoff_request request{ prefix + std::to_string (i),
                                     receiver,
                                     { payload.begin (), payload.end () } };
      std::optional<object> file;
      std::exception_ptr failure;
      const auto status = deliver_handoff (
          store, request,
          { receiver, false,
            [&] (const auto &, auto token)
              {
                try
                  {
                    if (bracket)
                      camera->set ("shutterspeed", speed, token);
                    check_canceled (token);
                  }
                catch (...)
                  {
                    failure = std::current_exception ();
                    return handoff_status::undelivered;
                  }
                file = camera->capture (token);
                return handoff_status::delivered;
              } },
          stop);
      if (status == handoff_status::unknown && !file)
        {
          try
            {
              restore ();
            }
          catch (...)
            {
            }
          throw disconnected ("shutter outcome unknown - check the camera "
                              "before capturing again");
        }
      try
        {
          if (failure)
            std::rethrow_exception (failure);
          if (!file)
            throw std::invalid_argument ("capture request already handled");
          report (receive (store, *file, stop));
        }
      catch (...)
        {
          try
            {
              restore ();
            }
          catch (...)
            {
            }
          throw;
        }
      restore ();
      check_canceled (stop);
    }
}
}
