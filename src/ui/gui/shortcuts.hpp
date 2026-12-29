/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "ir/edit_binding.h"
#include "ui/gtk_ffi.hpp"
#include "ui/gui/actions.hpp"
#include "ui/gui/settings.hpp"

namespace dt
{
namespace shortcuts
{
using inputs::control;
using inputs::event;
using inputs::kind;
using inputs::phase;

const field_spec *field (const shortcut_target &target);
// includes saved fields with a custom control instead of a generated one
const field_spec *parameter (const shortcut_target &target);
std::vector<shortcut_effect> effects_for (const shortcut_target &target);
void import_bindings (desk &d, GtkWidget *receiver, const std::string &text,
                      std::function<void ()> saved = {});
std::optional<instance_id> resolve (desk &d, const shortcut_target &target);
std::optional<shortcut_target> pointed (desk &d, GtkWidget *widget);
const char *tab_group (std::string_view key);
std::string name (const shortcut_target &target);
std::string label (control input);

void store (desk &d, shortcut_set changes);
void load (desk &d);
void show_editor (desk &d, std::optional<shortcut_target> selected = {},
                  GtkWindow *parent = nullptr);
void show_help (desk &d);
void hide_help (desk &d);

class controller : public std::enable_shared_from_this<controller>
{
public:
  explicit controller (desk &d);
  ~controller ();
  controller (const controller &) = delete;
  void connect ();
  void restart (bool announce);
  bool dispatch (event next);
  void interrupt ();
  void unplug (kind device, unsigned index);
  void map (bool active);
  bool
  mapping () const
  {
    return visual;
  }
  // the editor holds a receiver only while listening on its own window
  std::function<void (control)> learn{};

private:
  struct edit;
  struct device;
  desk &d;
  std::shared_ptr<edit> editing;
  std::map<control, std::function<void (desk &)>> held;
  std::map<guint, control> physical;
  gtk::weak<GtkWidget> popup;
  gtk::weak<GtkWidget> pointer;
  gtk::source settle, mapped, polling;
  gtk::connections links;
  std::vector<std::unique_ptr<device>> ports;
  bool visual = false;

  bool capture (GdkEvent *event);
  bool assign_at_pointer (control input);
  void finish (bool cancel);
  void release_all ();
  void open (std::shared_ptr<edit> request);
  void poll ();
};
std::shared_ptr<controller> service (desk &d);
std::optional<event> desktop_event (GdkEvent *input);
void propose (desk &d, GtkWidget *receiver, shortcut next,
              std::function<void ()> saved = {});
}
}
