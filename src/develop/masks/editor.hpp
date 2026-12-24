/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "gui/presenter.hpp"
#include "views/edit_switch.h"

namespace dt
{
// only geometry downstream of the producer moves a point on its mask
struct edit_projection
{
  pixel_rect bounds;
  std::vector<grid_map> downstream;

  edit_projection(const edit &image, instance_id producer, pixel_rect original);
  pixel_point reverse(pixel_point p) const;
  mask_point normalize(pixel_point p) const;
  pixel_point forward(mask_point p) const;
};

class mask_editor
{
public:
  mask_editor(GtkBox *page, GtkWidget *canvas, std::shared_ptr<bound_image> image,
              edit_events &events, pixel_rect original, std::function<void()> activate);
  ~mask_editor();
  mask_editor(const mask_editor &) = delete;

private:
  enum class tool { pan, brush, circle, ellipse, gradient, path, move };
  struct drawing
  {
    gesture token;
    tool kind;
    mask_id id, group;
    edit_projection coordinates;
    canvas_transform canvas;
    mask_point origin;
    stroke paint{};
  };
  std::shared_ptr<bound_image> image;
  pixel_rect original;
  GtkWidget *canvas;
  GtkBox *root;
  GtkDropDown *target, *tools, *operation, *forms, *space, *mode, *channel, *source, *guide, *pressure;
  GtkSpinButton *radius, *hardness, *density, *opacity, *feather, *blur, *contrast, *brightness, *detail;
  GtkSpinButton *mix, *gain;
  std::array<GtkSpinButton *, 4> limits;
  GtkCheckButton *enabled, *invert, *first, *reverse;
  GtkEntry *name;
  GtkLabel *error;
  std::function<void()> activate;
  edit_events::subscription subscription;
  std::vector<instance_id> targets;
  std::vector<mask_id> ids;
  std::vector<dt_develop_blend_mode_t> modes;
  std::optional<drawing> active;
  std::int64_t last_id = 0;
  bool updating = false;

  std::optional<instance_id> selected() const;
  std::optional<mask_id> form() const;
  const instance &item(instance_id id) const;
  void refresh(std::optional<mask_id> focus = {});
  void refresh_modes(dt_develop_blend_mode_t flags);
  bool send(edit_command change);
  set_masks compose(instance_id target, mask_id id, mask_id group, std::optional<mask> addition) const;
  void apply();
  void add_band();
  void cancel();
  void preview(pointer_sample point);
  bool drag(drag_phase phase, pointer_sample point);
  void overlay(GtkSnapshot *snapshot, const canvas_transform &map);
};
}
