/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "session/camera_session.hpp"
#include <atomic>
#include <format>
#include <semaphore>

namespace dt::camera::test
{
inline pinned_source
swatch (int number)
{
  const auto payload
      = std::format ("P3\n2 1\n255\n{} 0 0 0 255 0\n", number % 256);
  return pinned_source (
      { reinterpret_cast<const std::uint8_t *> (payload.data ()),
        payload.size () });
}

inline const address where{ "Simulated", "usb:1,2" };
inline const object button{ "/DCIM", "photo.ppm" };

struct state
{
  capabilities features{ true, true };
  std::atomic_int opened = 0, closed = 0, clicks = 0, frames = 0,
                  downloaded = 0;
  std::atomic_int zoom = 1;
  std::atomic_bool finder = false, lost = false, lose_receipt = false,
                   lose_download = false;
  std::atomic_bool stall = false, block_file = false, event_ready = false;
  std::atomic_bool block_listen = false;
  std::binary_semaphore entered{ 0 }, proceed{ 0 };
  std::string program = "M", shutter = "1/500", iso = "100";
  std::vector<std::string> captured;
  std::vector<card_file> files{ { button },
                                { { "/DCIM", "other.ppm" } },
                                { { "/DCIM", "external.ppm" } } };
  std::function<pinned_source (const object &, bool)> image{};
  std::function<void ()> before_shutter{}, after_transfer{};
  void
  wait ()
  {
    entered.release ();
    proceed.acquire ();
  }
};

struct simulation final : device
{
  std::shared_ptr<state> s;
  int number;
  explicit simulation (std::shared_ptr<state> data)
      : s (data), number (++s->opened)
  {
  }
  ~simulation () override { ++s->closed; }
  capabilities
  supports () const override
  {
    return s->features;
  }

  std::vector<property>
  settings (std::stop_token) override
  {
    return {
      { "expprogram", "mode", s->program, true, { "M", "P" } },
      { "shutterspeed",
        "shutter",
        s->shutter,
        true,
        { "bulb", "1/125", "1/250", "1/500", "1/1000", "1/2000" } },
      { "iso", "ISO", s->iso, true, { "100", "200", "400" } },
      { "viewfinder", "viewfinder", bool (s->finder) },
      { "autofocusdrive", "autofocus", false },
      { "eoszoom",
        "zoom",
        std::to_string (s->zoom.load ()),
        true,
        { "1", "5" } },
      { "eoszoomposition", "position", std::string ("0,0") },
      { "manualfocusdrive", "manual focus", 0.f, true, {}, -250, 250, 1 },
      { "batterylevel", "battery", std::string ("75%"), false }
    };
  }

  void
  set (const std::string &key, const value &next, std::stop_token) override
  {
    if (key == "eoszoom")
      s->zoom = std::stoi (std::get<std::string> (next));
    if (key == "viewfinder")
      s->finder = std::get<bool> (next);
    if (key == "shutterspeed")
      s->shutter = std::get<std::string> (next);
    if (key == "iso")
      s->iso = std::get<std::string> (next);
  }

  object
  capture (std::stop_token stop) override
  {
    check_canceled (stop);
    if (s->before_shutter)
      s->before_shutter ();
    ++s->clicks;
    s->captured.push_back (s->shutter);
    if (s->lose_receipt)
      throw disconnected ("lost shutter response");
    return button;
  }

  void
  keep_alive (std::stop_token stop) override
  {
    check_canceled (stop);
  }

  event
  listen (std::stop_token) override
  {
    if (s->block_listen.exchange (false))
      s->wait ();
    if (s->lost)
      throw disconnected ("camera removed");
    if (s->event_ready.exchange (false))
      return object{ "/DCIM", "external.ppm" };
    return {};
  }

  std::vector<card_file>
  files (std::stop_token) override
  {
    return s->files;
  }

  pinned_source
  download (const object &f, bool thumbnail, std::stop_token stop) override
  {
    check_canceled (stop);
    ++s->downloaded;
    if (s->lose_download)
      throw disconnected ("unplugged during file transfer");
    if (s->block_file.exchange (false))
      s->wait ();
    const auto payload
        = s->image ? s->image (f, thumbnail)
                   : swatch (thumbnail                   ? 50
                             : f.name == "external.ppm"  ? 222
                             : f.name == "other.ppm"     ? 180
                             : f.name.ends_with (".JPG") ? 120
                                                         : s->clicks.load ());
    if (s->after_transfer)
      s->after_transfer ();
    return payload;
  }

  pinned_source
  preview (std::stop_token) override
  {
    ++s->frames;
    if (s->stall.exchange (false))
      s->wait ();
    return swatch (number == 1 ? 255 : 0);
  }
};

inline provider
simulated (const std::shared_ptr<state> &data)
{
  return { [] (std::stop_token) { return std::vector{ where }; },
           [data] (const address &selected, std::stop_token stop)
             {
               check_canceled (stop);
               if (selected != where)
                 throw disconnected ("camera address changed");
               return std::make_unique<simulation> (data);
             } };
}
}
