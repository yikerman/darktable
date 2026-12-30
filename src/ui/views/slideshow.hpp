/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "ui/dtgtk/thumbtable.hpp"
#include "ui/gui/actions.hpp"

namespace dt
{
class slideshow
{
public:
  struct host
  {
    std::function<void ()> leave;
    std::function<void (const std::string &)> report;
  };
  struct command
  {
    const char *name, *label;
    void (*run) (slideshow &);
    std::vector<accelerator> keys;
  };

  // the collection supplies a frozen sequence. the worker's loader must
  // own its database path, monitor and renderer independently of the view
  slideshow (const browse_session &collection, work_queue &queue,
             thumb_table::loader load, std::function<void ()> leave,
             int delay = 5);
  // the desktop owns keyboard dispatch and the shared message area
  slideshow (const browse_session &collection, work_queue &queue,
             thumb_table::loader load, host callbacks, int delay);
  ~slideshow ();
  slideshow (const slideshow &) = delete;

  static std::span<const command> commands ();
  GtkWidget *widget () const;
  version_id current () const;
  bool busy () const;
  bool playing () const;
  int delay () const;
  void play ();
  void pause ();
  bool step (int delta);
  void set_loader (thumb_table::loader load);

private:
  struct state;
  std::unique_ptr<state> data;
};
}
