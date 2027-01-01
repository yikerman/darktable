/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "codecs/ai/segmentation.hpp"
#include "runtime/dispatch.h"
#include "session/edit_switch.h"
#include "ui/bauhaus/controls.h"
#include "ui/gtk_ffi.hpp"
#include "ui/gui/desktop/dialogs.h"
#include "ui/gui/settings.hpp"
#include "ui/masks/layouts.h"
#include "ui/masks/options.hpp"
#include "ui/masks/resize.hpp"
#include "ui/masks/shape_tool.hpp"

namespace dt
{
class mask_editor
{
public:
  mask_editor (GtkWidget *canvas, std::shared_ptr<bound_image> image,
               edit_events &events, catalog_store &store, work_queue &workers,
               std::shared_ptr<const decoded_image> original,
               std::shared_ptr<render_view> view,
               std::shared_ptr<render_dispatch> engine,
               std::function<void ()> reveal,
               settings_store *preferences = nullptr);
  ~mask_editor ();
  mask_editor (const mask_editor &) = delete;

  bool
  displaying (instance_id id) const
  {
    return target == id && (overlay || channel);
  }

  bool
  editing (instance_id id) const
  {
    return target == id && mode != tool::pan;
  }

  void attach (GtkBox *header, GtkBox *body, instance_id id);
  void blur (instance_id id);
  void place (GtkBox *page, GtkBox *stage = nullptr,
              GtkOverlay *surface = nullptr, std::function<void ()> hide = {});
  void configure ();
  void fold_unmasked ();
  void sides (bool left, bool right);
  bool key (guint key, GdkModifierType mods);
  bool
  busy () const
  {
    return layouts || imported || picked || object.pending || resizing.busy ();
  }

private:
  using row = masks::row;
  using tree = masks::tree;
  using action = std::function<void ()>;
  enum class tool
  {
    pan,
    edit,
    brush,
    circle,
    ellipse,
    gradient,
    path,
    object,
    pick
  };
  struct strip
  {
    gtk::weak<GtkBox> body;
    std::shared_ptr<int> lifetime;
    GtkWidget *lock, *indicator, *mark, *show, *suppress, *edit, *expand,
        *toggle, *solo;
    gtk::connections links;
  };
  struct drawing
  {
    mask_point origin;
    drawn_shape shape;
    masks::handle grip;
    row at;
    set_masks changes;
    GdkModifierType mods;
    float pressure = 1;
  };
  GtkWidget *canvas;
  std::shared_ptr<bound_image> image;
  edit_session &editor;
  const std::filesystem::path database;
  work_queue &workers;
  std::shared_ptr<const decoded_image> original;
  std::shared_ptr<render_view> primary;
  std::shared_ptr<render_dispatch> engine;
  action reveal;
  settings_store *preferences;
  std::optional<instance_id> target;
  std::map<instance_id, strip> headers;
  GtkBox *page = nullptr;
  GtkBox *stage = nullptr;
  GtkOverlay *surface = nullptr;
  action hide;
  gtk::owned<GtkWidget> dock;
  GtkBox *column = nullptr, *lower = nullptr;
  GtkWidget *handle = nullptr, *title = nullptr;
  std::array<bool, 2> visible_sides{ true, true };
  gtk::owned<GtkPopover> options_popup;
  gtk::connections options_links;
  void close_options ();
  std::array<GtkWidget *, 2> pins{};
  masks::placement position = masks::placement::embedded;
  int width = 300;
  bool right = true, always = false, focused_row = true, show_handle = true;
  gtk::source place_later;
  void mount_dock ();
  void remove_dock ();
  void configure_dock ();
  void move_panel (masks::placement next);
  void fold (bool folded);
  void options (GtkWidget *button);
  gtk::owned<GtkBox> root;
  GtkBox *body = nullptr;
  GtkLabel *error;
  GtkWidget *menu = nullptr;
  gtk::connections links, controls;
  std::shared_ptr<const valid_edit> binding;
  std::optional<row> focus, dragged;
  std::set<mask_id> collapsed;
  std::vector<row> picks;
  std::int64_t last_id = 0;
  tool mode = tool::pan;
  bool overlay = false, expanded = false, solo = false, suppress = false;
  bool folded_by_reset = false;
  std::weak_ptr<const valid_edit> listing;
  std::optional<std::pair<unsigned, float>> empty_hint;
  gtk::source hide_hint;
  std::optional<gesture> token;
  std::optional<drawing> active;
  std::optional<channel_view> channel;
  bool false_color = masks::channel_display.initial;
  std::optional<pixel_point> cursor, start;
  struct
  {
    double radius, border, major, minor, fade, angle;
    double compression, curvature, opacity;
    masks::brush tip;
    bool sticky = true;
  } defaults;
  struct
  {
    gtk::weak<GtkWidget> opacity, size, hardness;
    gtk::source feedback;
    std::string text;
    bool repeat = false;
  } brush_panel;
  void brush_controls (GtkBox *box);
  void shape_settings (bool save);
  void reset_opacity ();
  bool adjust_shape (GdkModifierType modifiers, bool up);
  drawn_shape initial_shape (mask_point origin) const;
  stroke path;
  std::set<std::size_t> sharp;
  std::shared_ptr<canvas_claim> claim;
  struct pick_target
  {
    row at;
    channel_view source;
    bool operator== (const pick_target &) const = default;
  };
  struct range_result
  {
    request_id request;
    pick_target target;
    mask_band band;
  };
  struct raster_result
  {
    valid_edit root;
    instance_id target;
    std::optional<row> at;
    pinned_asset asset;
  };
  struct object_input
  {
    valid_edit root;
    instance_id id;
    interpolation_filters filters;
    ai::preferences config;
    std::optional<cache_key> prefix;
    pixel_rect native;
    int resolution;
    ai::segmentation encoding;
  };
  std::optional<object_input> encoded;
  struct object_result
  {
    object_input input;
    std::optional<row> at;
    std::size_t points;
    std::optional<image_buffer> coverage{};
    std::variant<std::monostate, pinned_asset, std::vector<masks::contour>>
        value{};
  };
  struct selection
  {
    std::optional<mask_point> press;
    std::vector<std::pair<mask_point, bool>> points;
    std::optional<job<object_result>> pending;
    std::optional<image_buffer> coverage;
    bool again = false;
    std::optional<row> selected;
    std::optional<asset_id> transient;
    bool apply = false;
    float opacity = 1;
  } object;
  void object_button (GtkBox *bar);
  void clear_object ();
  void object_point (mask_point point, GdkModifierType modifiers);
  void analyze_object ();
  void object_ready ();
  void apply_object ();
  bool object_scroll (pointer_sample p, double delta);
  void draw_object (cairo_t *cr, const canvas_frame &frame);
  std::optional<pick_target> armed;
  std::optional<job<range_result>> picked;
  std::optional<job<raster_result>> imported;
  masks::preset_library library;
  std::optional<job<masks::preset_library>> layouts;
  gtk::owned<GtkPopover> preset_menu;
  std::string default_layout = "drawn";
  std::string note;
  std::size_t note_page = 0;
  bool show_notes = true;
  bool writing_layout = false;
  gtk::wakeup done{ [this] { finish (); } };
  gtk::wakeup update{ [this] { refresh (); } };
  edit_events::subscription subscription;

  const instance *item () const;
  void activate (instance_id id);
  void refresh ();
  void relocate ();
  bool send (edit_command change);
  bool change (std::function<void (tree &)> modify);
  bool begin ();
  void end (bool cancel);
  bool enable_mask (bool display);
  void focus_one (std::optional<row> at);
  void select (std::optional<row> next);
  action bound_action (action run) const;
  void reset_mask ();
  std::optional<row> selected_group () const;
  bool has_elements (std::optional<mask_id> root) const;
  mask_id destination (tree &t) const;
  void add (mask form, float opacity = 1);
  void remove ();
  GtkWidget *button (GtkBox *box, const char *icon, const char *label,
                     action run);
  void slider (GtkBox *box, const char *label, bauhaus::limits limits,
               double value, std::function<void (double)> apply);
  void blending (const instance &op);
  void branch (GtkBox *box, masks::entry node);
  void toolbar (GtkBox *box);
  void settings (GtkBox *box, row at, const mask &part);
  void parametric_panel (GtkBox *box, row at, const parametric &band);
  void range (row at, guide side, mask_band band);
  masks::path_resize resizing;
  masks::resize_options resize_options;
  void resize (const stroke &shape, pixel_rect bounds, int value,
               bool relative);
  void shape_controls (GtkBox *box, const drawn_shape &shape);
  void sources (GtkWidget *button);
  void external (GtkWidget *button);
  void presets ();
  void close_presets ();
  void read_layouts (std::string name = {},
                     std::optional<std::string> data = {});
  void show_presets ();
  void save_layout (std::string name);
  void apply_preset (const masks::preset &preset, masks::apply_mode mode);
  void preset_notes (GtkBox *box, const mask_group &group);
  row default_group (tree &t) const;
  void finish ();
  void use (tool next);
  void take_canvas ();
  void hint (const canvas_frame &frame) const;
  void cancel ();
  std::optional<masks::coordinates> drawing_view (const canvas_frame &frame,
                                                  instance_id producer) const;
  bool drag (drag_phase phase, pointer_sample p, const canvas_frame &frame);
  bool scroll (pointer_sample p, double dy, const canvas_frame &frame);
  void secondary (pointer_sample p, const canvas_frame &frame);
  void empty_notice (GtkSnapshot *snapshot, const canvas_frame &frame);
  void notice (GtkSnapshot *snapshot, const char *text);
  void draw (GtkSnapshot *snapshot, const canvas_frame &frame);
  void close_path ();
  void pick (pixel_point end, const canvas_frame &frame);
};
}
