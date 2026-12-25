/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "session/edit_switch.h"
#include "ui/gtk_ffi.hpp"
#include "ui/gui/presenter.hpp"

namespace dt
{
class mask_editor
{
public:
  mask_editor (GtkBox *page, GtkWidget *canvas,
               std::shared_ptr<bound_image> image, edit_events &events);
  ~mask_editor ();
  mask_editor (const mask_editor &) = delete;

private:
  enum class tool
  {
    pan,
    brush,
    circle,
    ellipse,
    gradient,
    path,
    move
  };
  struct drawing
  {
    gesture token;
    tool kind;
    mask_id id, group;
    instance_id anchor; // the producer of the mask
    mask_point origin;
    stroke paint{};
  };
  std::shared_ptr<bound_image> image;
  gtk::owned<GtkWidget> canvas;
  gtk::owned<GtkBox> root;
  GtkDropDown *target, *tools, *operation, *forms, *space, *mode, *channel,
      *source, *guide, *pressure;
  GtkSpinButton *radius, *hardness, *density, *opacity, *feather, *blur,
      *contrast, *brightness, *detail;
  GtkSpinButton *mix, *gain;
  std::array<GtkSpinButton *, 4> limits;
  GtkCheckButton *enabled, *invert, *first, *reverse;
  GtkEntry *name;
  GtkLabel *error;
  edit_events::subscription subscription;
  gtk::connections links;
  std::vector<instance_id> targets;
  std::vector<mask_id> ids;
  std::vector<dt_develop_blend_mode_t> modes;
  std::optional<drawing> active;
  std::shared_ptr<canvas_claim> claim;
  std::int64_t last_id = 0;
  bool updating = false;

  std::optional<instance_id> selected () const;
  std::optional<mask_id> form () const;
  const instance *
  item (instance_id id) const; // null once it has left the edit
  void refresh (std::optional<mask_id> focus = {});
  void refresh_modes (dt_develop_blend_mode_t flags);
  bool send (edit_command change);
  set_masks compose (instance_id target, mask_id id, mask_id group,
                     std::optional<mask> addition) const;
  void apply ();
  void add_band ();
  void cancel ();
  void take_canvas ();
  void preview (drawing &d, pointer_sample point, const canvas_frame &frame);
  bool drag (drag_phase phase, pointer_sample point,
             const canvas_frame &frame);
  void overlay (GtkSnapshot *snapshot, const canvas_frame &frame);
};
}
