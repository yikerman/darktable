/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "catalog/edit_style.h"
#include "session/edit_switch.h"
#include "ui/gtk_ffi.hpp"
#include "ui/gui/accelerators.hpp"
#include "ui/gui/desktop/curve.h"
#include "ui/gui/desktop/dialogs.h"
#include "ui/gui/display.hpp"
#include "ui/gui/presenter.hpp"
#include "ui/libs/module_layouts.hpp"

namespace dt
{
namespace ops
{
struct harmony_panel_services;
}
namespace files
{
class profile_library;
}
struct color_panel;
class work_queue;
class settings_store;
template <typename T> struct setting;
struct picker_values;
struct observation;
struct scope_counts;
struct decoded_image;
enum class measurement_space;

enum class sample_extent
{
  point,
  area,
  whole
};

struct picker_control
{
  GtkWidget *button;
  instance_id id;
  measurement_space space;
  bool denoise = false;
  sample_extent extent = sample_extent::area;
  bool paired = false;
  measurement_grid grid = measurement_grid::native;
  std::function<void ()> canceled{};
};

struct picked_colors
{
  picker_values input;
  std::optional<picker_values> output{};
  GdkModifierType modifiers{};
};
using sample_receiver = std::function<void (const picked_colors &)>;
// each selection has a new receiver bound to the edit at release
using prepare_sample = std::function<sample_receiver ()>;
using observation_receiver = std::function<void (const observation *)>;
// one reading before an instance, or null on cancellation. area ranges
// stay armed and read the current edit at each release until canceled
// the returned function cancels only this request
using module_sample = std::function<std::function<void ()> (
    measurement_request, sample_extent, observation_receiver)>;

using analysis_receiver = std::function<void (const typed_settings *)>;

struct panel_layers
{
  const document_session *document = nullptr;
  std::function<bool (session_id, version_id)> current{};
  std::function<bound_target ()> monitor{};
  // the worker loads a pinned document. only the main thread can install it
  std::function<document_data (version_id)> load{};
  std::function<bool (valid_edit, revision_resources)> install{};
};

struct panel_context
{
  edit_session &editor;
  edit_actions &actions;
  edit_events &events;
  exposure_facts facts;
  float baseline = 0;
  // pre-operation sample in working RGB, or linear Rec.709 for Lab controls
  std::function<void (instance_id, std::function<void (std::array<float, 3>)>)>
      pick{};
  std::function<void (picker_control, prepare_sample)> pick_area{};
  void arm (picker_control control, std::shared_ptr<const valid_edit> &pending,
            sample_receiver receive) const;
  module_sample sample{};
  std::shared_ptr<const decoded_image> original{};
  // work on the photograph. unbinding the panel ends the tool
  std::function<std::shared_ptr<canvas_claim> (canvas_tool)> take_canvas{};
  work_queue *workers = nullptr;
  settings_store *preferences = nullptr;
  std::function<asset_id (pinned_asset)> own_asset{};
  std::function<pinned_asset (asset_id)> asset{};
  pixel_workflow workflow = pixel_workflow::sigmoid;
  std::function<settings (instance_id)> preferred{};
  std::function<bool (instance_id, const std::string &)> automatic{};

  panel_layers layers{};
  const ops::harmony_panel_services *harmony = nullptr;

  std::function<void ()> redraw_canvas{};
  std::function<void (GtkWidget *)> cancel_pick{};
  std::function<bool ()> force_pan{};
  std::function<bool (instance_id, const char *)> may_display_mask{};
  // only an accepted preview may publish. cancel before unbinding
  std::function<std::function<void ()> (instance_id, measurement_grid,
                                        input_analysis, analysis_receiver)>
      analyze{};
  std::function<void (GtkWidget *, instance_id, sample_extent,
                      std::function<input_analysis (pixel_rect)>,
                      analysis_receiver)>
      pick_input{};
  std::function<bool ()> canvas_free{};
  std::function<void (const std::string &)> report{};
  graph_sizing graph (const setting<int> &height) const;
  graph_sizing graph (instance_id id) const;
  bool linear_histogram () const;

  // null once the instance has left the edit. a change applies before its
  // event reaches the panel, so a callback of a bound panel can find it gone.
  // only build and defaults may rely on the instance. valid until the next
  // change
  const instance *
  find (instance_id id) const
  {
    return editor.control (id);
  }
  template <std::same_as<operation_values> T>
  const T *
  find (instance_id id) const
  {
    const auto *item = find (id);
    return item ? &item->params : nullptr;
  }
  template <operation_settings T>
  std::optional<T>
  find (instance_id id) const
  {
    const auto *values = find<operation_values> (id);
    return values ? std::optional (values->as<T> ()) : std::nullopt;
  }
};

// a panel is bound to one instance. release subscriptions and cancel active
// gestures in unbind, even if a child widget has an independent reference.
struct panel_content
{
  GtkWidget *widget;
  std::function<void ()> unbind{};
  std::function<void (const instance &)> refresh{};
  GtkWidget *primary = nullptr;
  std::function<void ()> reset{};
  std::function<void (const scope_counts *)> input_histogram{};
  std::function<void (const typed_settings *)> reading{};
  std::function<void (double)> zoom{};
  std::function<void (std::span<const picker_values>,
                      std::span<const picker_values>)>
      samples{};
  std::function<void (const slider_profile &)> display{};
  std::function<void (bool)> focus{};
  std::function<void (const view_frame *)> preview{};
  bool draws_guides = false;
};

void draw_input_histogram (const paint_context &ctx,
                           const scope_counts &counts, bool linear,
                           std::optional<int> channel = {}, bool lab = false,
                           double base = 0);

struct panel_definition
{
  const char *name;
  const char *label;
  panel_content (*build) (const panel_context &, instance_id);
  settings (*defaults) (const panel_context &, instance_id) = nullptr;
  panel_content (*quick) (const panel_context &, instance_id) = nullptr;
};

std::span<const panel_definition> editor_panels ();

enum class panel_page
{
  modules,
  quick,
  history,
  masks
};

// additions of the application to the header of every module
struct module_hooks
{
  std::function<std::vector<menu_action> (instance_id)> menu{};
  // once per header, which is built again after a structural change
  std::function<void (GtkBox *header, instance_id)> header{};
  std::function<void (GtkBox *header, GtkBox *body, instance_id)> blend{};
  settings_store *preferences = nullptr;
  std::shared_ptr<files::profile_library> installed{};
  module_sample sample{};
  decltype (panel_layers::current) current_photo{};
  decltype (panel_layers::monitor) monitor{};
  std::function<void ()> request_readings{};
  std::function<void ()> redraw_canvas{};
  const ops::harmony_panel_services *harmony = nullptr;
  decltype (panel_context::cancel_pick) cancel_pick{};
  decltype (panel_context::force_pan) force_pan{};
  decltype (panel_context::may_display_mask) may_display_mask{};
  std::function<bool (instance_id)> editing_mask{};
  decltype (panel_context::analyze) analyze{};
  decltype (panel_context::pick_input) pick_input{};
  decltype (panel_context::canvas_free) canvas_free{};
  std::function<void (instance_id)> blur{};
  module_layouts *layouts = nullptr;
  std::function<void (GtkWidget *)> layout_menu{};
  std::function<void (GtkWidget *, GtkWidget *,
                      std::function<bool (GtkWidget *, double)>)>
      bind_move{};
  std::function<void (const std::string &)> report{};
  std::function<void (const std::string &)> toast{};
  std::function<bool ()> saving{};
  std::function<void (std::function<void ()>)> after_save{};
  std::function<void ()> create_style{};
  std::function<void (GtkBox *)> history_layout{};
  std::function<GtkToggleButton *(GtkBox *, const valid_edit &)>
      history_compare{};
};

class module_groups
{
public:
  module_groups (GtkBox *parent, module_layouts &layouts,
                 std::function<void (GtkWidget *)> menu,
                 std::function<void ()> filter,
                 std::function<void ()> blur_hidden,
                 std::function<void ()> activate,
                 std::function<bool ()> allow_quick);
  ~module_groups ();
  module_groups (const module_groups &) = delete;
  void rebuild ();
  void show (module_tab tab);
  void manage ();
  void search ();
  bool quick () const;
  bool visible (std::string_view name, bool enabled, bool in_history,
                const std::string &label = {}) const;
  void reveal (std::string_view operation);

private:
  module_layouts &layouts;
  GtkBox *tabs;
  GtkWidget *entry;
  GtkWidget *presets;
  std::function<void ()> filter;
  std::function<bool ()> allow_quick;
  std::string query, forced;
  std::map<module_tab, GtkToggleButton *> buttons;
  gtk::connections links, group_links;
  void sync ();
};

enum class field_lookup
{
  any,
  active,
  reveal
};

GtkWidget *module_field (GtkWidget *root, std::string_view key,
                         field_lookup lookup = field_lookup::any);

class panel_stack
{
public:
  panel_stack (GtkBox *parent, catalog_store &store,
               std::shared_ptr<bound_image> image, edit_events &events,
               exposure_facts facts, float baseline,
               std::span<const panel_definition> definitions,
               std::function<void (edit_session::snapshot)> compare,
               decltype (panel_context::pick) pick = {},
               decltype (panel_context::pick_area) pick_area = {},
               std::shared_ptr<const decoded_image> original = {},
               decltype (panel_context::take_canvas) take_canvas = {},
               module_hooks hooks = {}, work_queue *workers = nullptr);
  ~panel_stack ();
  panel_stack (const panel_stack &) = delete;

  GtkWidget *control (instance_id id) const;
  GtkWidget *field (instance_id id, std::string_view key,
                    field_lookup lookup = field_lookup::any) const;
  // prepare a dormant panel without showing it or adding a history entry
  std::optional<instance_id> prepare (std::string_view operation);
  std::optional<instance_id> focused () const;
  bool frame_guides () const;
  void refresh_guides ();
  bool expanded (instance_id id) const;
  void publish (const operation_readings &readings,
                const view_frame *frame = nullptr);
  void zoom (double scale);
  void display (const bound_target &device);
  void samples (std::span<const picker_values> working,
                std::span<const picker_values> lab);
  GtkBox *mask_tools () const;
  void show (panel_page page);
  // move the pages out of the tabs, by panel_page. reveal then answers show
  // and focus
  void place (const std::array<GtkBox *, 4> &boxes,
              std::function<void (panel_page)> reveal);
  module_groups &groups ();
  void refresh ();
  settings initial (std::string_view operation) const;
  bool available (std::string_view operation) const;
  bool toggle (std::string_view operation, std::optional<instance_id> target);
  bool focus (instance_id id);
  bool reset (instance_id id);
  bool preset (instance_id id, const std::string &name);
  bool apply_recipe (valid_edit next, revision_resources resources,
                     std::function<void (edit_session::snapshot)> preview
                     = {});
  bool loading_recipe () const;
  void resume_presets ();
  void cancel_recipe ();
  GtkPopover *menu (instance_id id);
  // of input_colors and output_colors. a preset that does not fit throws
  bool focus (const color_panel &panel);
  bool reset (const color_panel &panel);
  void preset (const color_panel &panel, const std::string &name);
  GtkPopover *menu (const color_panel &panel);

private:
  struct state;
  std::shared_ptr<state> binding;
};
}
