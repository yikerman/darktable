/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "session/input_devices.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <utility>

namespace dt::inputs
{
events
gamepad::read (bytes data)
{
  events out;
  for (const auto byte : data)
    {
      buffer[used++] = byte;
      if (used != int (buffer.size ()))
        continue;
      used = 0;
      // the Linux joystick ABI is a timestamp, a native signed 16-bit
      // value, a type and a number. initial state is not a gesture
      std::int16_t value;
      std::memcpy (&value, &buffer[4], sizeof value);
      const unsigned index = buffer[7];
      if (buffer[6] == 1)
        out.push_back ({ { kind::pad, index, device },
                         value ? phase::press : phase::release });
      if (buffer[6] != 2 || index >= axes.size ())
        continue;
      const unsigned stick = index / 2;
      axes[index] = std::abs (int (value)) > 4000 ? value : 0;
      if (!axes[index] && !axes[index ^ 1])
        {
          distance[index] = distance[index ^ 1] = 0;
          if (auto prior = std::exchange (moving[stick], {}))
            out.push_back ({ { kind::axis, *prior, device }, phase::release });
        }
    }
  return out;
}

events
gamepad::advance (elapsed dt)
{
  // integrate up to five steps per second, as in libs/tools/gamepad.c:121-177
  events out;
  for (unsigned i = 0; i < axes.size (); ++i)
    distance[i] += axes[i] * (dt.count () / (32768. * 200));
  for (unsigned i : { 0u, 2u })
    {
      auto &x = distance[i];
      auto &y = distance[i + 1];
      const bool horizontal = std::abs (x) >= 2 * std::abs (y);
      const auto steps = std::trunc (horizontal ? x : -y);
      if (!steps)
        continue;
      unsigned axis = i;
      if (horizontal)
        {
          x -= steps;
          y = 0;
        }
      else
        {
          const double slope = x / y;
          axis += std::abs (slope) < .5 ? 1 : slope < 0 ? 5 : 4;
          y += steps;
          x = axis == i + 1 ? 0 : slope * y;
        }
      if (const auto prior = std::exchange (moving[i / 2], axis);
          prior && *prior != axis)
        out.push_back ({ { kind::axis, *prior, device }, phase::release });
      out.push_back ({ { kind::axis, axis, device }, phase::move, steps });
    }
  return out;
}
}
