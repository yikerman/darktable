/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "session/decoded_originals.h"
#include "runtime/photo.h"

#include <algorithm>

namespace dt
{
decoded_originals::decoded_originals (original first)
    : kept{ std::move (first) }
{
}

decoded_originals::~decoded_originals ()
{
  if (active)
    active->result.cancel ();
}

decoded_originals::original
decoded_originals::find (const edit &image) const
{
  const auto it
      = std::ranges::find (kept, decode_binding (image), [] (const original &o)
                             { return decode_binding (*o); });
  return it == kept.end () ? nullptr : *it;
}

void
decoded_originals::want (std::span<const valid_edit> edits,
                         const revision_resources &available,
                         work_queue &workers, std::function<void ()> finished)
{
  const auto needed = [&] (const decode_binding &binding)
    {
      return std::ranges::any_of (
          edits, [&] (const valid_edit &image)
            { return decode_binding (*image) == binding; });
    };
  kept.erase (std::remove_if (kept.begin () + 1, kept.end (),
                              [&] (const original &o)
                                { return !needed (decode_binding (*o)); }),
              kept.end ());
  std::erase_if (failed, [&] (const decode_binding &binding)
                   { return !needed (binding); });
  if (active)
    {
      active->needed = needed (active->binding);
      if (!active->needed)
        active->result.cancel ();
      return;
    }
  const auto missing = std::ranges::find_if (
      edits,
      [&] (const valid_edit &image)
        {
          return !find (*image) && !failed.contains (decode_binding (*image));
        });
  if (missing == edits.end ())
    return;
  auto task = workers.submit (
      [image = *missing, available] (std::stop_token stop) -> original
        {
          check_canceled (stop);
          return std::make_shared<const decoded_image> (
              decode_original (*image, available));
        },
      std::move (finished));
  if (!task)
    throw std::runtime_error ("image queue closed");
  active.emplace (decode_binding (**missing), std::move (*task));
}

bool
decoded_originals::poll ()
{
  auto done = take_finished (active, &decoding::result);
  if (!done)
    return false;
  if (done->result.status () == job_status::canceled)
    return true;
  try
    {
      kept.push_back (done->result.get ());
    }
  catch (...)
    {
      if (!done->needed)
        return true;
      failed.insert (done->binding);
      throw;
    }
  return true;
}
}
