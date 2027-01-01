/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "core/bound_target.h"

#include <array>
#include <gtk/gtk.h>
#include <memory>
#include <string>
#include <vector>

namespace dt
{
class darkroom;
struct render_frame;
struct sample_box;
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

struct scope_point
{
  enum class role
  {
    live,
    primary,
    selected
  };
  std::array<float, 3> codes;
  bound_target target;
  role kind = role::live;

  bool operator== (const scope_point &) const = default;
};

class scopes
{
public:
  scopes (darkroom &room, settings_store *preferences, work_queue &workers,
          GtkDropDown *mode);
  scopes (settings_store &preferences, work_queue &workers);
  ~scopes ();
  scopes (const scopes &) = delete;
  GtkWidget *widget () const;
  void refresh ();
  void show (std::shared_ptr<const render_frame> frame);
  void samples (std::vector<scope_point> values,
                const sample_box *selection = nullptr);
  const ops::harmony_panel_services *services () const;

private:
  struct state;
  std::shared_ptr<state> panel;
};
}
