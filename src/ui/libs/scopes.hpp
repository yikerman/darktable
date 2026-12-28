/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "core/color_types.h"

#include <array>
#include <gtk/gtk.h>
#include <memory>
#include <string>
#include <vector>

namespace dt
{
class darkroom;
class settings_store;
class work_queue;
namespace ops
{
struct harmony_panel_services;
}

struct scope_mark
{
  double position;
  std::string label;
  bool white, peak;
};

std::vector<scope_mark> scope_grid (const dt_color_target_t &target);

class scopes
{
public:
  scopes (darkroom &room, settings_store *preferences, work_queue &workers,
          GtkDropDown *mode);
  ~scopes ();
  scopes (const scopes &) = delete;
  GtkWidget *widget () const;
  void refresh ();
  // encoded samples of the accepted scope output
  void samples (std::vector<std::array<float, 3>> values);
  const ops::harmony_panel_services *services () const;

private:
  struct state;
  std::shared_ptr<state> panel;
};
}
