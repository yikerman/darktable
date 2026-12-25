/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "develop/render/frame_output.h"
#include "develop/render/dispatch.h"
#include "gui/display.hpp"
#include "gui/presenter.hpp"
#include "gui/color_picker_proxy.hpp"
#include "imageio/input.h"
#include "libs/modulegroups.hpp"
#include "views/edit_switch.h"

namespace dt
{
class mask_editor;
// the application owns catalog, events and workers. an optional host is
// borrowed for this workspace and remains open when the darkroom leaves.
class darkroom
{
public:
  darkroom(GtkApplication *app, catalog_store &store, edit_events &events, work_queue &workers,
           GtkWindow *host = nullptr, std::shared_ptr<render_dispatch> engine = {});
  ~darkroom();
  darkroom(const darkroom &) = delete;

  // keep the old session bound until decoding succeeds on a worker
  [[nodiscard]] bool open(version_id version);
  [[nodiscard]] bool save();
  void show_proof(display_targets targets);
  // the preference of both windows, see window_display
  void set_monitor(bound_target monitor);
  void observe(std::vector<measurement_request> measurements, bool proof = false);
  bool busy() const;
  const std::string &error() const { return message; }

  std::shared_ptr<bound_image> current() const { return images.current(); }
  GtkWindow *window(bool proof = false) const;
  GtkWidget *canvas(bool proof = false) const;
  std::shared_ptr<render_view> view(bool proof = false) const;
  GtkWidget *exposure_slider(instance_id target) const;
  GtkBox *toolbar() const { return tools; }
  GtkBox *footer() const { return bottom; }
  bool add_operation(std::string_view name);
  void set_panels(std::span<const panel_definition> definitions);
  panel_stack *panels() const { return modules.get(); }

private:
  struct screen
  {
    GtkWindow *window;
    GtkWidget *canvas;
    std::shared_ptr<render_view> view;
    bound_target monitor; // preference
    std::optional<bound_target> simulation{}; // soft proof
    bool paper = false;
    std::unique_ptr<window_display> display{};
    std::vector<measurement_request> readings{};
    edit_session::snapshot reference{};
  };
  struct loading
  {
    image_request token;
    std::shared_ptr<bound_image> image;
    job<decoded_image> result;
  };

  catalog_store &store;
  edit_events &events;
  work_queue &workers;
  std::shared_ptr<render_dispatch> execution;
  edit_switch images;
  bool owned;
  screen primary, proof;
  GtkBox *tools, *bottom;
  GtkBox *controls;
  GtkBox *center;
  GtkLabel *status;
  GtkLabel *sample;
  GtkWidget *apply_sample;
  GtkWidget *scope;
  GtkDropDown *mode;
  std::optional<exposure_suggestion> suggestion;
  struct sample_target
  {
    instance_id instance;
    measurement_space space;
    sample_receiver receive;
    std::optional<request_id> pending{};
  };
  std::optional<sample_target> picker;
  GtkWidget *sampling = nullptr;
  struct sample_box { pixel_point start, end; };
  std::optional<sample_box> selection;
  GtkWidget *layout;
  std::vector<panel_definition> definitions;
  std::unique_ptr<panel_stack> modules;
  std::unique_ptr<mask_editor> masks;
  std::optional<loading> pending;
  std::optional<decoded_image> source;
  edit_events::subscription listener;
  std::string message;
  guint timer = 0;
  std::int64_t last_id = 0;

  void report(std::string text);
  void refresh_readings();
  void select_scope();
  void start_sample(instance_id id, measurement_space space, sample_receiver receive, bool area);
  void clear_sample();
  void pick(drag_phase phase, pointer_sample p);
  void schedule();
  void poll();
  void bind(screen &s);
  void bind_panels();
  void show_reference(edit_session::snapshot reference);
  void add_exposure();
  void request(screen &s);
  void follow_display(screen &s);
  void disconnect();
  void history(bool redo);
};
}
