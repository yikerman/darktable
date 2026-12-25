/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "common/edit_style.h"
#include "gui/accelerators.hpp"
#include "views/edit_switch.h"

namespace dt
{
struct picker_values;
struct input_facts;
enum class measurement_space;
using sample_receiver = std::function<void(const picker_values &)>;

struct panel_context
{
  edit_session &editor;
  edit_actions &actions;
  edit_events &events;
  exposure_facts facts;
  float baseline = 0;
  // pre-operation sample in working RGB, or linear Rec.709 for Lab controls
  std::function<void(instance_id, std::function<void(std::array<float, 3>)>)> pick{};
  std::function<void(instance_id, measurement_space, sample_receiver)> pick_area{};
  std::shared_ptr<const input_facts> source{};
};

// a panel is bound to one instance. release subscriptions and cancel active
// gestures in unbind, even if a child widget has an independent reference.
struct panel_content
{
  GtkWidget *widget;
  std::function<void()> unbind{};
  std::function<void(const instance &)> refresh{};
  GtkWidget *primary = nullptr;
};

struct panel_definition
{
  const char *name;
  const char *label;
  bool (*matches)(const settings &);
  panel_content (*build)(const panel_context &, instance_id);
  settings (*defaults)(const panel_context &, instance_id) = nullptr;
  panel_content (*quick)(const panel_context &, instance_id) = nullptr;
};

std::span<const panel_definition> editor_panels();

enum class panel_page { modules, quick, history, masks };

class panel_stack
{
public:
  panel_stack(GtkBox *parent, catalog_store &store, std::shared_ptr<bound_image> image,
              edit_events &events, exposure_facts facts, float baseline,
              std::span<const panel_definition> definitions,
              std::function<void(edit_session::snapshot)> compare,
              decltype(panel_context::pick) pick = {}, decltype(panel_context::pick_area) pick_area = {},
              std::shared_ptr<const input_facts> source = {});
  ~panel_stack();
  panel_stack(const panel_stack &) = delete;

  GtkWidget *control(instance_id id) const;
  GtkBox *mask_tools() const;
  void show(panel_page page);
  bool focus(instance_id id);
  bool reset(instance_id id);
  bool preset(instance_id id, const std::string &name);
  GtkPopover *menu(instance_id id);

private:
  struct state;
  std::shared_ptr<state> binding;
};
}
