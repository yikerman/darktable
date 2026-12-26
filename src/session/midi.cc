/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "session/input_devices.hpp"

#include <utility>

namespace dt::inputs
{
int
midi::distance (unsigned index, int value)
{
  // rotary encoder formats in src/libs/tools/midi.c:183-209
  switch (mode)
    {
    case encoding::complement:
      return value < 65 ? value : value - 128;
    case encoding::offset:
      return value - 64;
    case encoding::sign:
      return value < 32 ? value : 32 - value;
    case encoding::offset5:
      return value - 16;
    case encoding::sign6:
      return value < 64 ? value : 64 - value;
    case encoding::automatic:
    case encoding::absolute:
      break;
    }
  const auto last = std::exchange (previous[index], value);
  if (!last)
    return 0;
  if (mode == encoding::automatic)
    {
      // five identical down moves select a relative encoder. a varying
      // value selects absolute motion until devices are reinitialized
      if (value != *last)
        mode = encoding::absolute;
      else if (++repeats == 5)
        {
          switch (value)
            {
            case 127:
              mode = encoding::complement;
              break;
            case 63:
              mode = encoding::offset;
              break;
            case 33:
              mode = encoding::sign;
              break;
            case 15:
              mode = encoding::offset5;
              break;
            case 65:
              mode = encoding::sign6;
              break;
            default:
              mode = encoding::absolute;
            }
        }
      return value - *last;
    }
  if (value == 0)
    return !*last ? -1 : -1000000;
  if (value == 127)
    return *last == 127 ? 1 : 1000000;
  return value - *last;
}

events
midi::read (bytes data)
{
  events out;
  for (const auto byte : data)
    {
      // real-time messages may occur between the two data bytes and do
      // not cancel running status
      if (byte >= 0xf8)
        continue;
      if (byte >= 0x80)
        {
          status = byte >> 4;
          code.reset ();
          continue;
        }
      if (status != 8 && status != 9 && status != 11)
        continue;
      if (!code)
        {
          code = byte;
          continue;
        }
      const auto index = *code;
      code.reset ();
      if (status == 11)
        {
          if (const int delta = distance (index, byte))
            out.push_back ({ { kind::knob, index, device },
                             phase::move,
                             double (delta) });
        }
      else
        out.push_back (
            { { kind::note, index, device },
              status == 9 && byte ? phase::press : phase::release });
    }
  return out;
}
}
