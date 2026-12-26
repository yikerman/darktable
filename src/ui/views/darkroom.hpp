/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "core/decoded_image.h"
#include "runtime/dispatch.h"
#include "runtime/frame_output.h"
#include "session/decoded_originals.h"
#include "session/edit_switch.h"
#include "ui/gtk_ffi.hpp"
#include "ui/gui/color_picker_proxy.hpp"
#include "ui/gui/display.hpp"
#include "ui/gui/presenter.hpp"
#include "ui/libs/modulegroups.hpp"

namespace dt
{
class mask_editor;
// where a hosted darkroom reports to. it borrows the window
struct editor_host
{
  GtkWindow *window;
  std::function<void (const std::string &)> report{};
  // why the last save failed, empty once it is resolved
  std::function<void (const std::string &)> unsaved{};
  std::function<void ()>
      changed{}; // another photograph is bound, or another version of it
  std::function<void (panel_page)> reveal{};
  module_hooks modules{};
  std::function<void ()> display_changed{};
  std::function<bool (guint, GdkModifierType)> shortcut{};
};

// the application owns catalog, events and workers. completed edits are saved
// in the background within a fixed bound, see save_bound
class darkroom
{
public:
  static constexpr int save_bound
      = 1000; // ms from a completed edit to its commit

  // with a workspace of its own, in a borrowed window or a new one
  darkroom (GtkApplication *app, catalog_store &store, edit_events &events,
            work_queue &workers, GtkWindow *host = nullptr,
            std::shared_ptr<render_dispatch> engine = {});
  // the host places widget(), the pages and the scopes, and routes keys to
  // key()
  darkroom (editor_host host, catalog_store &store, edit_events &events,
            work_queue &workers, std::shared_ptr<render_dispatch> engine);
  ~darkroom ();
  darkroom (const darkroom &) = delete;

  // keep the old session bound until decoding succeeds on a worker
  [[nodiscard]] bool open (version_id version);
  // now, and wait for it. false leaves the reason in save_error()
  [[nodiscard]] bool save ();
  const std::string &
  save_error () const
  {
    return failure;
  }
  // the preference of both windows, see window_display
  void set_monitor (bound_target monitor);
  // scopes measure the whole picture shown
  void observe (std::vector<measurement_request> measurements,
                bool secondary = false);
  bool busy () const;
  const std::string &
  error () const
  {
    return message;
  }

  std::shared_ptr<bound_image>
  current () const
  {
    return shown ? shown->edit : nullptr;
  }
  GtkWindow *window (bool secondary = false) const;
  GtkWidget *canvas (bool secondary = false) const;
  std::shared_ptr<render_view> view (bool secondary = false) const;
  GtkWidget *exposure_slider (instance_id target) const;
  GtkWidget *
  widget () const
  {
    return GTK_WIDGET (center.get ());
  }
  GtkWidget *
  scopes () const
  {
    return GTK_WIDGET (controls.get ());
  }
  GtkWidget *
  page (panel_page page) const
  {
    return GTK_WIDGET (pages.at (unsigned (page)).get ());
  }
  bool key (guint key, GdkModifierType modifiers);
  void history (bool redo);
  bool
  proofing () const
  {
    return simulation.has_value ();
  }
  void set_proof (std::optional<bound_target> target, bool paper = false,
                  const std::string &name = {});
  void assess_second (bool enabled);
  void toggle_second ();
  void add_exposure ();
  bool add_operation (std::string_view name);
  void set_panels (std::span<const panel_definition> definitions);
  panel_stack *
  panels () const
  {
    return modules.get ();
  }

private:
  // the edit on screen and the pixels it applies to
  struct photograph
  {
    std::shared_ptr<bound_image> edit;
    decoded_originals originals;

    photograph (std::shared_ptr<bound_image> edit, decoded_image source)
        : edit (std::move (edit)),
          originals (
              std::make_shared<const decoded_image> (std::move (source)))
    {
    }
    // its frame and its facts are the same in any colors
    const decoded_image &
    source () const
    {
      return *originals.first ();
    }
  };
  struct screen
  {
    gtk::weak<GtkWindow> window;
    gtk::weak<GtkWidget> canvas;
    std::shared_ptr<render_view> view;
    bound_target monitor;                     // preference
    std::unique_ptr<window_display> display{};
    std::vector<measurement_request> readings{};
    std::optional<edit_session::snapshot> reference{};
    decoded_originals::original input{}; // of the last request
    bool waiting = false;                // for another one
  };
  struct loading
  {
    image_request token;
    std::shared_ptr<bound_image> image;
    job<decoded_image> result;
  };

  struct saving
  {
    std::shared_ptr<bound_image> image;
    save_snapshot snapshot;
    job<std::optional<version_info>> result;
  };

  catalog_store &store;
  edit_events &events;
  work_queue &workers;
  // rendering and exports can occupy every other worker
  work_queue saver{ 1 };
  editor_host host;
  std::shared_ptr<render_dispatch> execution;
  edit_switch images;
  bool owned;
  screen primary, second;
  std::optional<bound_target> simulation;
  bool simulate_paper = false;
  std::string proof_name;
  gtk::owned<GtkOverlay> center;
  gtk::owned<GtkBox> controls;
  std::array<gtk::owned<GtkBox>, 4> pages; // by panel_page
  GtkWidget *layout = nullptr;   // the workspace of its own
  GtkWidget *proof_label;
  GtkLabel *status = nullptr;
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
    bool area;
    std::optional<request_id> pending{};
  };
  std::optional<sample_target> picker;
  std::shared_ptr<canvas_claim> sampling;
  struct sample_box
  {
    point_in<space::shown> start, end;
  }; // samples of the shown picture
  std::optional<sample_box> selection;
  std::vector<panel_definition> definitions;
  std::unique_ptr<panel_stack> modules;
  std::unique_ptr<mask_editor> masks;
  std::optional<loading> pending;
  bool second_assessment = false;
  std::shared_ptr<photograph> shown; // null before the first one
  edit_events::subscription listener;
  std::string message, failure;
  std::optional<saving> committing;
  // a decoded, rendered or saved result is there
  gtk::wakeup progress{ [this] { poll (); } };
  gtk::source save_timer;
  gtk::connections links;
  std::int64_t last_id = 0;

  void report (std::string text);
  void arrange ();
  void plan_save ();
  void begin_save ();
  void finish_save (saving done);
  void saved (const save_snapshot &snapshot,
              const std::optional<version_info> &stored);
  void save_failed (std::string reason);
  void refresh_readings ();
  void select_scope ();
  void start_sample (instance_id id, measurement_space space,
                     sample_receiver receive, bool area);
  void clear_sample ();
  void take_canvas ();
  void pick (drag_phase phase, pointer_sample p, const canvas_frame &frame);
  void draw_selection (GtkSnapshot *snapshot, const canvas_frame &frame);
  void poll ();
  void bind (screen &s);
  void bind_panels ();
  void show_reference (std::optional<edit_session::snapshot> reference);
  void request (screen &s);
  void decode_missing ();
  void follow_display (screen &s);
  void disconnect ();
};
}
