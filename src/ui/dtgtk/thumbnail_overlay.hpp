/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "catalog/browse.h"
#include "runtime/focus.h"
#include "ui/dtgtk/culling.hpp"

#include <gtk/gtk.h>

namespace dt
{
enum class overlay_mode
{
  none,
  hover,
  extended_hover,
  always,
  extended,
  mixed,
  block
};

struct thumbnail_options
{
  overlay_mode mode = overlay_mode::hover;
  bool tooltip = true;
  int timeout = 3;
  bool peaking = false;
  bool smooth = false;
  bool scrollbars = true;
  bool pointer = true;
  bool operator== (const thumbnail_options &) const = default;
};

struct thumbnail_details
{
  std::string text{}, tooltip{};
  std::filesystem::path voice{};
  std::vector<focus_region> regions{};
  bool monochrome = false, local_copy = false;
};

struct thumbnail_overlay
{
  browse_row row{};
  thumbnail_details details{};
  thumbnail_options options{};
  bool visible = false;
  double scale = 0;
  std::string hover{};

  std::string hit (int w, int h, double x, double y) const;
  void draw (GtkDrawingArea *area, cairo_t *cr, int w, int h) const;
};

void paint_star (cairo_t *cr, bool filled);
void paint_label (cairo_t *cr, int label);
std::filesystem::path voice_note (const std::filesystem::path &photo);
}
