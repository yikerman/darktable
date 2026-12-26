/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include <array>
#include <chrono>
#include <compare>
#include <cstdint>
#include <optional>
#include <span>
#include <vector>

namespace dt::inputs
{
enum class kind
{
  key,
  button,
  scroll,
  note,
  knob,
  pad,
  axis
};
struct control
{
  kind type;
  unsigned code, device = 0, modifiers = 0;
  auto operator<=> (const control &) const = default;
};
enum class phase
{
  press,
  move,
  release
};
struct event
{
  control input;
  phase action;
  double amount = 1;
  bool operator== (const event &) const = default;
};

using events = std::vector<event>;
using bytes = std::span<const std::uint8_t>;
using elapsed = std::chrono::milliseconds;

enum class encoding
{
  automatic,
  absolute,
  complement,
  offset,
  sign,
  offset5,
  sign6
};
class midi
{
public:
  explicit midi (unsigned device, encoding mode = encoding::automatic)
      : device (device), mode (mode)
  {
  }
  events read (bytes data);

private:
  unsigned device;
  encoding mode;
  std::array<std::optional<int>, 128> previous{};
  int status = 0, repeats = 0;
  std::optional<unsigned> code;
  int distance (unsigned index, int value);
};

class gamepad
{
public:
  explicit gamepad (unsigned device) : device (device) {}
  events read (bytes data);
  events advance (elapsed dt);

private:
  unsigned device;
  std::array<std::uint8_t, 8> buffer{};
  int used = 0;
  std::array<int, 4> axes{};
  std::array<double, 4> distance{};
  std::array<std::optional<unsigned>, 2> moving{};
};

// the operating system supplies bytes only. recognition and timing are
// independent of the lifetime and fragmentation of the stream
class port
{
public:
  explicit port (kind device, unsigned number, unsigned subdevice = 0);
  ~port ();
  port (const port &) = delete;
  bytes receive ();

private:
  int fd;
  std::array<std::uint8_t, 512> buffer{};
};
}
