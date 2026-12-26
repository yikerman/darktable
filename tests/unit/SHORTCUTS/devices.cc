/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "session/input_devices.hpp"
#include <cstring>

using namespace dt::inputs;
using namespace std::chrono_literals;
int
main ()
{
  midi m (2);
  const control knob{ kind::knob, 3, 2 }, key{ kind::note, 67, 2 };
  const std::uint8_t first[]{ 0xB1, 3, 58, 3, 0xf8 };
  const std::uint8_t second[]{ 60, 3, 62, 0x91, 67, 80, 67, 0 };
  if (!m.read (first).empty ()
      || m.read (second)
             != events{ { knob, phase::move, 2 },
                        { knob, phase::move, 2 },
                        { key, phase::press },
                        { key, phase::release } })
    return 1;
  midi relative (2, encoding::complement);
  const std::uint8_t turn[]{ 0xB1, 3, 127, 3, 1 };
  if (relative.read (turn)
      != events{ { knob, phase::move, -1 }, { knob, phase::move, 1 } })
    return 2;
  midi automatic (2), absolute (2, encoding::absolute);
  const std::uint8_t train[]{ 0xb1, 3, 63, 3, 63, 3, 63, 3, 63, 3, 63, 3, 63 };
  const std::uint8_t down[]{ 3, 63 };
  if (!automatic.read (train).empty () || !absolute.read (train).empty ()
      || !absolute.read (down).empty ()
      || automatic.read (down) != events{ { knob, phase::move, -1 } })
    return 6;
  gamepad pad (1);
  const auto packet = [] (int type, int index, std::int16_t value)
    {
      std::array<std::uint8_t, 8> data{};
      std::memcpy (&data[4], &value, sizeof value);
      data[6] = type;
      data[7] = index;
      return data;
    };
  const auto button = packet (1, 2, 1);
  if (!pad.read (packet (0x81, 2, 1)).empty ()
      || !pad.read (bytes (button).first (3)).empty ()
      || pad.read (bytes (button).subspan (3))
             != events{ { { kind::pad, 2, 1 }, phase::press } })
    return 3;
  pad.read (packet (2, 1, -16384));
  const control stick{ kind::axis, 1, 1 };
  if (!pad.advance (399ms).empty ()
      || pad.advance (1ms) != events{ { stick, phase::move, 1 } }
      || pad.advance (800ms) != events{ { stick, phase::move, 2 } }
      || pad.read (packet (2, 1, 3999)) != events{ { stick, phase::release } }
      || !pad.advance (20s).empty ())
    return 4;
  pad.read (packet (2, 0, 16384));
  pad.read (packet (2, 1, -16384));
  if (pad.advance (400ms)
      != events{ { { kind::axis, 5, 1 }, phase::move, 1 } })
    return 5;
}
