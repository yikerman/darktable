/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "codecs/encoders/encoder.h"

#include <algorithm>
#include <cerrno>
#include <system_error>
#include <unistd.h>

namespace dt
{
void
write_bytes (int fd, std::span<const std::uint8_t> bytes, std::stop_token stop)
{
  while (!bytes.empty ())
    {
      check_canceled (stop);
      const auto n = write (fd, bytes.data (),
                            std::min<std::size_t> (bytes.size (), 1 << 20));
      if (n < 0 && errno == EINTR)
        continue;
      if (n <= 0)
        throw std::system_error (n ? errno : EIO, std::generic_category ());
      bytes = bytes.subspan (n);
    }
}
}
