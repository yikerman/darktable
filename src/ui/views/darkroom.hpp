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

#include <future>

namespace dt
{
class desk;
class scopes;
class screen_picker;
class snapshot_panel;
void proof_in_darkroom (desk &d, version_id id, const bound_target &printer,
                        bool override_output);
class mask_editor;
class settings_store;
// where a hosted darkroom reports to. it borrows the window
struct editor_host
{
  GtkWindow *window;
  std::function<void (const std::string &)> report{};
  // why the last save failed, empty once it is resolved
  std::function<void (const std::string &)> unsaved{};
  std::function<void (std::optional<version_id>)> changed{};
  std::function<void ()> sync_focus{};
  std::function<void (panel_page)> reveal{};
  module_hooks modules{};
  std::function<void ()> display_changed{};
  std::function<bool (guint, GdkModifierType)> shortcut{};
  std::function<bool (GdkEvent *)> shortcut_event{};
  std::function<void ()> cancel_shortcut{};
  std::function<void ()> unavailable{};
  settings_store *preferences = nullptr;
  std::function<void ()> hide_masks{};
  const display_output *output
      = nullptr; // the host already follows this window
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

  [[nodiscard]] bool open (version_id version,
                           const std::string &filename = {},
                           bool loading_screen = true);
  std::optional<version_id>
  requested () const
  {
    if (const auto version = images.requested ())
      return version;
    if (shown && !shown->presented)
      return shown->edit->document.version ().id;
    return {};
  }
  // request a save now. leave waits asynchronously for all completed edits
  [[nodiscard]] bool save ();
  bool
  saving () const
  {
    return images.saving ();
  }
  bool switching (version_id id) const;
  std::future<std::optional<version_info>>
  observe_save (std::function<void ()> wake);
  void leave (std::function<void (std::string)> done);
  void resume_saving ();
  bool
  leaving () const
  {
    return bool (depart);
  }
  const std::string &
  save_error () const
  {
    return failure;
  }
  void set_engine (std::shared_ptr<render_dispatch> engine);
  // the preference of both windows, see window_display
  void set_monitor (bound_target monitor, display_profile_source secondary
                                          = display_profile_source::all);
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
    return !requested () && shown ? shown->edit : nullptr;
  }
  decoded_originals::original
  displayed_original () const
  {
    const auto frame = primary.view ? primary.view->accepted () : nullptr;
    return current () && frame
               ? shown->originals.find (*frame->request->closure.root)
               : nullptr;
  }
  std::optional<pixel_rect> processed_bounds (version_id id) const;
  GtkWindow *window (bool secondary = false) const;
  GtkWidget *canvas (bool secondary = false) const;
  std::shared_ptr<render_view> view (bool secondary = false) const;
  std::shared_ptr<const render_frame> panel_frame () const;
  void navigation_mapped (std::function<void ()> refresh);
  GtkWidget *exposure_slider (instance_id target) const;
  GtkWidget *
  widget () const
  {
    return GTK_WIDGET (stage.get ());
  }
  GtkOverlay *
  canvas_overlay () const
  {
    return center.get ();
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
  void reset_history (session_id id, const valid_edit &before);
  bool
  proofing () const
  {
    return simulation.has_value ();
  }
  void set_proof (std::optional<bound_target> target, bool paper = false,
                  const std::string &name = {});
  void assess_second (bool enabled);
  void toggle_second ();
  void toggle_pin ();
  bool
  pinned () const
  {
    return pin.has_value ();
  }
  GtkWidget *
  information_line () const
  {
    return GTK_WIDGET (footer.get ());
  }
  GtkWidget *snapshots ();
  void take_snapshot ();
  GtkWidget *color_picker ();
  void reset_color_picker ();
  void configure_inspection ();
  void set_warnings (std::optional<gamut_warning> gamut,
                     std::optional<raw_warning> raw);
  void set_peaking (bool enabled);
  void configure_masks ();
  void mask_sides (bool left, bool right);
  module_layouts &
  layouts () const
  {
    return *host.modules.layouts;
  }
  void add_exposure ();
  void orient (ops::orientation step);
  bool add_operation (std::string_view name);
  settings new_settings (std::string_view name) const;
  bool add_operation (settings params);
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
    render_view preview{ edit->document.editor.id (), view_id{ 3 } };
    request_id preview_for{};
    std::shared_ptr<const view_frame> reusable{};
    std::weak_ptr<render_dispatch> presented_by{};
    bool presented = false;
    std::shared_ptr<const output_variables> variables{};
    std::optional<job<std::shared_ptr<const output_variables>>>
        loading_variables{};

    photograph (std::shared_ptr<bound_image> edit, decoded_image source)
        : edit (std::move (edit)),
          originals (
              std::make_shared<const decoded_image> (std::move (source)))
    {
    }
    void
    retire_preview ()
    {
      preview.hide ();
      reusable.reset ();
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
    display_profile_source source = display_profile_source::all;
    display_output output{ monitor, monitor };
    std::unique_ptr<window_display> display{};
    std::vector<measurement_request> readings{};
    struct comparison
    {
      edit_session::snapshot root;
      std::shared_ptr<const output_variables> variables{};
    };
    std::optional<comparison> reference{};
    decoded_originals::original input{}; // of the last request
    bool waiting = false;                // for another one
    pixel_rect native{};
    sample_grid grid{};
    gtk::source rescale{};
    std::optional<job<image_buffer>> peaking{};
    std::shared_ptr<const render_frame> texture{};
    void retire ();
  };

  catalog_store &store;
  edit_events &events;
  work_queue &workers;
  editor_host host;
  std::shared_ptr<render_dispatch> execution;
  gtk::wakeup progress{ [this] { poll (); } };
  edit_switch images;
  bool owned;
  screen primary, second;
  std::optional<revision_resources> pin{};
  gtk::weak<GtkToggleButton> pin_button{};
  friend class snapshot_panel;
  std::unique_ptr<snapshot_panel> comparison{};
  std::optional<bound_target> simulation;
  bool simulate_paper = false;
  std::string proof_name;
  gtk::owned<GtkBox> stage;
  gtk::owned<GtkOverlay> center;
  gtk::owned<GtkBox> controls;
  std::array<gtk::owned<GtkBox>, 4> pages; // by panel_page
  GtkWidget *layout = nullptr;   // the workspace of its own
  GtkWidget *screen_label;
  GtkLabel *status = nullptr;
  GtkLabel *sample;
  GtkWidget *apply_sample;
  friend class screen_picker;
  std::unique_ptr<dt::scopes> graphs;
  std::unique_ptr<screen_picker> samples;
  std::optional<gamut_warning> gamut{};
  std::optional<raw_warning> raw{};
  bool peaking = false;
  std::function<void ()> navigation;
  GtkWidget *scope;
  GtkDropDown *mode;
  std::optional<exposure_suggestion> suggestion;
  struct input_task
  {
    request_id frame;
    valid_edit snapshot;
    instance_id instance;
    measurement_grid grid;
    analysis_receiver receive;
    std::optional<job<typed_settings>> pending;
  };
  std::vector<std::shared_ptr<input_task>> analyses;
  struct sample_target
  {
    measurement_request measurement;
    sample_extent extent;
    observation_receiver receive;
    std::optional<guint> return_mode;
    gtk::weak<GtkWidget> button{};
    prepare_sample prepare{};
    bool paired = false;
    bool waiting = false;
    gtk::connection unmap{};
    std::optional<job<std::vector<observation>>> pending{};
    sample_receiver deliver{};
    GdkModifierType modifiers{};
    std::function<void ()> canceled{};
    std::optional<request_id> preview{};
    std::function<input_analysis (pixel_rect)> reduce{};
    analysis_receiver reduced{};
    std::function<void ()> cancel_input{};
    bool switching = false;
    std::optional<sample_drag> drag{};
    bool
    region () const
    {
      return extent == sample_extent::area
             && measurement.kind == measurement_kind::range;
    }
    void cancel ();
  };
  std::shared_ptr<sample_target> picker;
  std::shared_ptr<canvas_claim> sampling;
  std::optional<sample_box> selection;
  std::vector<panel_definition> definitions;
  std::unique_ptr<panel_stack> modules;
  gtk::source panel_request;
  std::unique_ptr<mask_editor> masks;
  std::array<bool, 2> sides{ true, true };
  GtkLabel *loading;
  GtkLabel *information;
  gtk::owned<GtkLabel> footer
      = gtk::hold (GTK_LABEL (gtk_label_new (nullptr)));
  std::optional<job<std::string>> info{};
  void update_information ();
  void draw_overlays (GtkSnapshot *snapshot, const canvas_frame &frame);
  std::string filename;
  int attempts = 0;
  gtk::source retry;
  struct receipt
  {
    std::promise<std::optional<version_info>> result;
    std::function<void ()> wake;
  };
  std::vector<receipt> receipts;
  void settled (std::optional<version_info> version,
                std::exception_ptr error = {});

  std::function<void (std::string)> depart;
  bool deciding = false;
  bool second_assessment = false;
  std::shared_ptr<photograph> shown; // null before the first one
  edit_events::subscription listener;
  std::string message, failure;
  gtk::source save_timer;
  gtk::connections links;

  void report (std::string text);
  void arrange ();
  void plan_save ();
  void begin_save ();
  void restore (std::optional<version_id> failed = {});
  void finish_controls ();
  void rendering_failed (screen &s, const std::string &reason);
  void show_loading (const std::string &text);
  void load_failed (const std::string &reason);
  void save_failed (std::string reason);
  void refresh_readings ();
  void update_texture (screen &s);
  void select_scope ();
  std::function<void ()> analyze (instance_id id, measurement_grid grid,
                                  input_analysis reduce,
                                  analysis_receiver receive);
  void finish_analyses ();
  void arm (picker_control control, prepare_sample prepare,
            std::function<input_analysis (pixel_rect)> reduce = {},
            analysis_receiver receive = {});
  void measure_sample (GdkModifierType modifiers = {});
  void finish_sample ();
  std::function<void ()> start_sample (measurement_request measurement,
                                       sample_extent extent,
                                       observation_receiver receive,
                                       bool restore_mode = true);
  void restore_sample_mode (const sample_target &target);
  void clear_sample ();
  void take_canvas ();
  bool pick (drag_phase phase, pointer_sample p, const canvas_frame &frame);
  void draw_selection (GtkSnapshot *snapshot, const canvas_frame &frame);
  void poll ();
  void bind (screen &s);
  void bind_panels ();
  void show_reference (std::optional<edit_session::snapshot> reference,
                       std::shared_ptr<const output_variables> variables = {});
  void second_canvas ();
  void request (screen &s);
  void decode_missing ();
  void follow_display (screen &s);
  void present_on (screen &s, const display_output &output);
  void disconnect ();
};
}
