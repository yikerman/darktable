/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "core/work_queue.h"
#include "runtime/mask_resize.h"
#include "ui/gtk_ffi.hpp"
#include "ui/gui/settings.hpp"

namespace dt::masks
{
struct resize_options
{
  int step = 2;
  bool percent = false;
  path_quality quality;
  static resize_options read (const settings_store *settings);
};

class path_resize
{
public:
  using receiver = std::function<bool (const std::optional<stroke> &)>;
  ~path_resize ();
  void cancel ();
  bool
  busy () const
  {
    return pending.has_value ();
  }

  double amount (std::int64_t id, const stroke &shape, pixel_rect domain,
                 bool percent);
  void request (work_queue &workers, std::int64_t id, const stroke &shape,
                pixel_rect domain, resize_options options, double amount,
                bool relative, receiver apply);

private:
  struct baseline
  {
    stroke initial, displayed;
    pixel_rect domain;
    double applied = 0;
    double unit (bool percent) const;
  };
  std::map<std::int64_t, baseline> paths;
  std::optional<job<std::optional<stroke>>> pending;
  std::int64_t selected = 0;
  double wanted = 0;
  receiver accept;
  gtk::wakeup done{ [this] { finish (); } };

  void finish ();
};

void resize_controls (GtkBox *box, resize_options options, double amount,
                      std::function<void (int)> apply,
                      std::function<void (resize_options)> configure);
void save_resize_options (settings_store &settings, resize_options options);
}
