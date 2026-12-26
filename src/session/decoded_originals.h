/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "core/work_queue.h"
#include "ir/request.h"

#include <set>

namespace dt
{
// the original of one photograph, decoded for the edits on screen. which one
// belongs to an edit follows from its decode_binding and nothing else, so
// undo, another revision or a snapshot need no rule of their own.
// one owner thread
class decoded_originals
{
public:
  using original = std::shared_ptr<const decoded_image>;

  // the first one stays, because tools refer to its frame and its facts
  explicit decoded_originals (original first);
  decoded_originals (const decoded_originals &) = delete;
  ~decoded_originals ();

  const original &
  first () const
  {
    return kept.front ();
  }
  // null while it has to be decoded
  original find (const edit &image) const;

  // the edits on screen, the most urgent first. what none of them needs is
  // dropped, also when it arrives. what they lack is decoded, one at a time.
  // finished tells that poll() is due
  void want (std::span<const valid_edit> edits,
             const revision_resources &available, work_queue &workers,
             std::function<void ()> finished);
  // whether to look again and to call want(). throws the reason if an original
  // cannot be decoded, once per binding while a screen still wants it
  bool poll ();
  bool
  busy () const
  {
    return active.has_value ();
  }

private:
  struct decoding
  {
    decode_binding binding;
    job<original> result;
    bool needed = true;
  };
  std::vector<original> kept;
  std::optional<decoding> active;
  std::set<decode_binding> failed;
};
}
