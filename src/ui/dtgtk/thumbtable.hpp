/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "session/thumbnail.h"
#include <gtk/gtk.h>

namespace dt
{
class thumb_table
{
public:
  // the size is in logical pixels. a reply of a larger extent is denser
  using loader = std::function<thumbnail_result (const browse_page &, int,
                                                 std::stop_token)>;
  using activate = std::function<void (version_id)>;
  thumb_table (browse_session &session, work_queue &queue, loader load,
               activate open, browse_mode mode = browse_mode::collection);
  ~thumb_table ();
  thumb_table (const thumb_table &) = delete;

  GtkWidget *widget () const;
  GtkPicture *picture (version_id id) const;
  bool busy () const;
  void refresh ();
  void mark ();                // the selection or anchor changed elsewhere
  void reload (version_id id); // its edit changed
  void set_loader (loader load);
  void filmstrip (std::size_t count, int height = 0);
  void cull (std::size_t count);
  std::size_t culling () const;
  bool step (int delta);
  std::span<const browse_row> rows () const;
  void observe (std::function<void ()> selected); // by the user, in this table

private:
  struct state;
  std::unique_ptr<state> data;
};
}
