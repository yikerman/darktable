/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "runtime/photo.h"
#include "session/render_view.h"
#include "ui/gui/desktop/input.h"

#include <gtk/gtk.h>

namespace dt
{
struct canvas_transform
{
  pixel_rect bounds;
  sample_grid grid;
  pixel_point origin;
  double scale;

  // global frame sample centers <-> logical widget coordinates
  pixel_point forward (point_in<space::shown> sample) const;
  point_in<space::shown> reverse (pixel_point widget) const;

  pixel_point
  extent () const
  {
    return { scale * bounds.width, scale * bounds.height };
  }
  pixel_point
  fraction (pixel_point widget) const
  {
    const auto size = extent ();
    return { (widget.x - origin.x) / size.x, (widget.y - origin.y) / size.y };
  }
};

// the geometry of the photograph on screen, which can be older than the edit
struct canvas_frame
{
  canvas_transform map; // widget <-> samples of the shown picture
  std::shared_ptr<const view_frame> image;
  std::shared_ptr<const decoded_image> original; // null without a tool

  // empty while the shown photograph lacks the instance
  std::optional<edit_projection> project (instance_id id) const;
};

enum class tool_key
{
  accept,
  cancel
};

// how far the viewport center can move from the image center, in image units
struct canvas_limits
{
  double left, right, top, bottom;
};

struct canvas_tool
{
  // begin returns whether the tool takes the drag, otherwise the canvas pans.
  // every begin it takes is followed by exactly one end or cancel
  std::function<bool (drag_phase, pointer_sample, const canvas_frame &)>
      drag{};
  // empty when the pointer leaves. silent during a drag
  std::function<void (std::optional<pointer_sample>, const canvas_frame &)>
      hover{};
  // false leaves the scroll to the zoom
  std::function<bool (pointer_sample, double dx, double dy,
                      const canvas_frame &)>
      scroll{};
  std::function<void (pointer_sample, const canvas_frame &)> secondary{};
  std::function<void (GtkSnapshot *, const canvas_frame &)> overlay{};
  // return or escape outside a drag. an unhandled cancel ends the tool
  std::function<bool (tool_key)> key{};
  // adjust what the canvas renders for the tool. region and display are the
  // canvas's own
  std::function<void (render_options &)> view{};
  // the canvas ended the tool: drop anything unfinished
  std::function<void ()> ended{};
  // a secondary drag takes precedence over a secondary click
  decltype (drag) secondary_drag{};
  std::function<void (canvas_limits &, const canvas_frame &)> extend{};
  std::function<void ()> double_click{};
  std::function<bool ()> finish_pen_stroke{};
};

// the one owner of a canvas. another claim, escape, a new photograph or the
// destruction of the canvas ends it. destroying the claim gives the canvas
// back
class canvas_claim
{
public:
  ~canvas_claim () { release (); }
  canvas_claim (const canvas_claim &) = delete;

  bool
  active () const
  {
    return canvas;
  }
  void redraw () const; // the overlay changed
  void render () const; // the view changed
  void set_cursor (const char *name) const;
  void hint (const char *markup) const;
  // visible image corners inset in preview pixels, normalized to the input
  std::optional<std::array<mask_point, 4>> corners (instance_id id,
                                                    double inset) const;
  void
  release ()
  {
    detach (false);
  }
  void
  end ()
  {
    detach (true);
  }

private:
  canvas_claim (GtkWidget *canvas, canvas_tool tool)
      : canvas (canvas),
        tool (std::make_shared<const canvas_tool> (std::move (tool)))
  {
  }
  void detach (bool notify) noexcept;

  GtkWidget *canvas;
  // a callback can destroy the claim
  std::shared_ptr<const canvas_tool> tool;
  friend struct canvas_state;
  friend std::shared_ptr<canvas_claim> claim_canvas (GtkWidget *canvas,
                                                     canvas_tool tool);
};

[[nodiscard]] std::shared_ptr<canvas_claim> claim_canvas (GtkWidget *canvas,
                                                          canvas_tool tool);
// tool hints use translated markup. escape any substituted labels
void bind_canvas_hints (GtkWidget *canvas, GtkLabel *label,
                        std::string fallback);
void canvas_hint (GtkWidget *canvas, const char *markup);
// apply the view of the tool to the next request. see refresh in bind_canvas
void adjust_view (GtkWidget *canvas, render_options &options);
// the host routes the keys of its whole window, so the focus can stay on a
// panel
bool canvas_key (GtkWidget *canvas, guint key, GdkModifierType modifiers);

GdkTexture *frame_texture (const render_frame &frame);
using snapshot_draw
    = std::function<void (GtkSnapshot *, int width, int height, int scale)>;
GtkWidget *snapshot_area (const char *label, int width, int height,
                          snapshot_draw draw,
                          GtkAccessibleRole role = GTK_ACCESSIBLE_ROLE_IMG);
void snapshot_raster (GtkSnapshot *snapshot, int width, int height, int scale,
                      const std::function<void (cairo_t *)> &draw);
render_frame display_rgb (const image_buffer &rgb, const bound_target &device);
GtkWidget *image_canvas (const char *label, std::shared_ptr<render_view> view,
                         std::shared_ptr<const decoded_image> original = {},
                         std::function<void ()> refresh = {});
// a tool needs the original for its projections
void bind_canvas (GtkWidget *canvas, std::shared_ptr<render_view> view,
                  std::shared_ptr<const decoded_image> original = {},
                  std::function<void ()> refresh = {});
// detach input and its coordinate map. only the last texture may stay
void unbind_canvas (GtkWidget *canvas, bool retain = false);
bool present_canvas (GtkWidget *canvas);
std::optional<canvas_transform> canvas_mapping (GtkWidget *canvas);
// device pixels per original sample. ends with the canvas binding
void on_canvas_scale (GtkWidget *canvas, std::function<void (double)> observe);
void canvas_obstruction (GtkWidget *canvas, GtkWidget *panel);
void pan_canvas (GtkWidget *canvas, double dx, double dy);
void zoom_canvas (GtkWidget *canvas, pixel_point anchor, double factor);
enum class zoom_mode
{
  fit,
  fill,
  small,
  fixed
};

struct canvas_zoom
{
  zoom_mode mode = zoom_mode::fit;
  double scale = 1; // device pixels per original sample in fixed mode
};

struct canvas_options
{
  int margin = 0;
  double border = .2, white = .4;
  bool cycle = true;
};

void configure_canvas (GtkWidget *canvas, canvas_options options);
void set_assessment (GtkWidget *canvas, bool enabled);
canvas_zoom canvas_magnification (GtkWidget *canvas);
sample_grid canvas_grid (GtkWidget *canvas, pixel_rect native);
void set_magnification (GtkWidget *canvas, canvas_zoom zoom,
                        std::optional<pixel_point> anchor = {});
void scroll_canvas (GtkWidget *canvas, bool up, bool constrained,
                    std::optional<pixel_point> anchor = {});
void pinch_canvas (GtkWidget *canvas, pixel_point anchor, double factor,
                   bool constrained);
void bypass_canvas (GtkWidget *canvas, bool bypass);
bool canvas_bypassed (GtkWidget *canvas);
bool canvas_free (GtkWidget *canvas);
void move_canvas (GtkWidget *canvas, double horizontal, double vertical);
void position_canvas (GtkWidget *canvas, pixel_point fraction);
void on_canvas_move (GtkWidget *canvas, std::function<void ()> callback);
void canvas_overlay (
    GtkWidget *canvas,
    std::function<void (GtkSnapshot *, const canvas_frame &)> draw);
void set_display_texture (GtkWidget *canvas,
                          std::shared_ptr<const render_frame> frame);
void fit_canvas (GtkWidget *canvas);
}
