/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "session/input_devices.hpp"

#include <cerrno>
#include <fcntl.h>
#include <format>
#include <stdexcept>
#include <system_error>
#include <unistd.h>

namespace dt::inputs
{
port::port (kind device, unsigned number, unsigned subdevice)
{
  if (device != kind::note && device != kind::pad)
    throw std::invalid_argument ("unknown input device");
  const auto name
      = device == kind::note
            ? std::format ("/dev/snd/midiC{}D{}", number, subdevice)
            : std::format ("/dev/input/js{}", number);
  fd = open (name.c_str (), O_RDONLY | O_NONBLOCK | O_CLOEXEC | O_NOFOLLOW);
  if (fd < 0)
    throw std::system_error (errno, std::generic_category (), name);
}
port::~port () { close (fd); }
bytes
port::receive ()
{
  const auto n = ::read (fd, buffer.data (), buffer.size ());
  if (n > 0)
    return { buffer.data (), std::size_t (n) };
  if (n < 0 && (errno == EAGAIN || errno == EINTR))
    return {};
  throw std::system_error (n ? errno : ENODEV, std::generic_category ());
}
}
