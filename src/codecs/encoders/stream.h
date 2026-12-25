/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include <cstdio>
#include <memory>
#include <system_error>
#include <unistd.h>

namespace dt
{
inline std::unique_ptr<FILE, int (*) (FILE *)>
encoder_stream (int fd)
{
  const int copy = dup (fd);
  if (copy < 0)
    throw std::system_error (errno, std::generic_category ());
  if (FILE *stream = fdopen (copy, "wb"))
    return { stream, fclose };
  const int error = errno;
  close (copy);
  throw std::system_error (error, std::generic_category ());
}
}
