/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "catalog/edit_style.h"
#include "runtime/dispatch.h"
#include "session/printprof.hpp"

namespace dt::printing
{
struct margins
{
  double top = 0, right = 0, bottom = 0, left = 0;
  bool operator== (const margins &) const = default;
};

struct stock
{
  std::string name = "iso_a4_210x297mm";
  double width = 210, height = 297;
  margins hardware{};
  std::string label{};
  bool operator== (const stock &) const = default;
};

struct page
{
  stock paper{};
  bool landscape = false;
  margins inset{ 17, 17, 17, 17 };
  int dpi = 300;
};

struct rect
{
  double x, y, width, height;
  bool operator== (const rect &) const = default;
};

struct geometry
{
  double width, height;
  rect printable;
  bool limited;
};

// boxes are fractions of the printable rectangle. all physical lengths
// and offsets are millimeters from the top-left of the oriented sheet
enum class alignment
{
  top_left,
  top,
  top_right,
  left,
  center,
  right,
  bottom_left,
  bottom,
  bottom_right
};

// an area can wait on the page for its photo
struct box
{
  std::optional<version_info> version;
  rect area{ 0, 0, 1, 1 };
  alignment anchor = alignment::center;
  bool fill = false;
};

struct placement
{
  rect image, clip;
};
geometry measure (const page &paper);
rect physical (const geometry &sheet, rect area);
placement place (const geometry &sheet, const box &box, pixel_rect photo);
std::vector<box> arrange (std::span<const version_info> photos,
                          const geometry &sheet);

struct layout
{
  page setup{};
  color_settings color{};
  std::vector<box> boxes{};
  std::string style{};
  bool append = true;
};

struct sheet
{
  layout plan;
  std::string title; // names a job after its first photo
  std::map<version_id, revision_closure> photos;
  std::optional<edit_style> style;
  std::map<version_id, std::shared_ptr<const output_variables>> variables{};
};

struct preview
{
  std::size_t box;
  placement position;
  render_frame frame;
  pixel_rect original;
  bool narrow; // the image profile leaves out part of the printer gamut
};

sheet capture (catalog_store &store, layout plan, std::stop_token stop = {});
std::vector<preview> proof (const sheet &images, const bound_target &monitor,
                            int edge, render_dispatch &engine,
                            std::stop_token stop = {});
pinned_asset document (const sheet &images, render_dispatch &engine,
                       std::stop_token stop = {});
bool pdf_available ();
}
