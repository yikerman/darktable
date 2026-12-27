/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "session/jobs/sidecar.h"
#include "codecs/encoders/encoder.h"

#include <bit>
#include <glib/gi18n.h>

namespace dt
{
file_result
write_sidecar (const std::filesystem::path &original,
               const export_metadata &selected, std::stop_token stop)
{
  check_canceled (stop);
  try
    {
      const auto name = original.filename ();
      if (name.empty () || name == "." || name == ".."
          || original.native ().contains ('\0'))
        throw std::invalid_argument (_ ("invalid sidecar filename"));
      auto path = std::filesystem::absolute (original);
      path += ".xmp";
      auto packet = sidecar_packet (selected);
      if (packet.empty ())
        throw std::invalid_argument (_ ("no XMP metadata selected"));
      packet.insert (0, "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n");
      auto result = detail::publish_file (
          path, stop,
          [&] (int fd)
            {
              write_bytes (
                  fd,
                  { std::bit_cast<const std::uint8_t *> (packet.data ()),
                    packet.size () },
                  stop);
            });
      if (result.status == file_status::skipped)
        result.message = _ (
            "existing XMP sidecar left unchanged to preserve its metadata");
      return result;
    }
  catch (const job_canceled &)
    {
      throw;
    }
  catch (const std::exception &error)
    {
      return { file_status::failed, {}, error.what () };
    }
}
}
