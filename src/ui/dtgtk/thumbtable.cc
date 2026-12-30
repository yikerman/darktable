/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ui/dtgtk/thumbtable.hpp"
#include "ui/gtk_ffi.hpp"
#include "ui/gui/desktop/input.h"
#include "ui/gui/desktop/transfer.h"
#include "ui/gui/presenter.hpp"
#include <cmath>

#include <algorithm>
#include <glib/gi18n.h>

namespace dt
{
// a picture lays out by the size of its paintable
static GdkPaintable *
_logical (GdkTexture *texture, double density)
{
  if (density == 1)
    return GDK_PAINTABLE (g_object_ref (texture));
  graphene_rect_t area;
  graphene_rect_init (&area, 0, 0, gdk_texture_get_width (texture) / density,
                      gdk_texture_get_height (texture) / density);
  auto *snapshot = gtk_snapshot_new ();
  gtk_snapshot_append_texture (snapshot, texture, &area);
  return gtk_snapshot_free_to_paintable (snapshot, &area.size);
}

static void
_working (GtkDrawingArea *area, cairo_t *cr, int width, int height)
{
  const auto *font = pango_context_get_font_description (
      gtk_widget_get_pango_context (GTK_WIDGET (area)));
  const double size
      = double (pango_font_description_get_size (font)) / PANGO_SCALE;
  g_autoptr (PangoLayout) layout = pango_cairo_create_layout (cr);
  pango_layout_set_font_description (layout, font);
  pango_layout_set_text (layout, _ ("working..."), -1);
  PangoRectangle ink;
  pango_layout_get_pixel_extents (layout, &ink, nullptr);
  if (ink.width > .98 * width)
    {
      pango_layout_set_text (layout, "...", -1);
      pango_layout_get_pixel_extents (layout, &ink, nullptr);
    }
  cairo_move_to (cr, (width - ink.width) * .5,
                 height * .85 - 30 - 2 * size / 3);
  pango_cairo_layout_path (cr, layout);
  cairo_set_line_width (cr, 2);
  cairo_set_source_rgb (cr, .1, .1, .1);
  cairo_stroke_preserve (cr);
  GdkRGBA color;
  gtk_widget_get_color (GTK_WIDGET (area), &color);
  gdk_cairo_set_source_rgba (cr, &color);
  cairo_fill (cr);
}

struct thumb_table::state
{
  struct loaded
  {
    thumbnail_result photo;
    thumbnail_details details;
  };
  struct tile
  {
    browse_cell cell;
    GtkPicture *picture;
    std::optional<job<loaded>> result;
    int edge;
    bool deferred = false;
    bool pressed = false;
    GtkWidget *overlay = nullptr;
    thumbnail_overlay *marks = nullptr;
    GtkLabel *info = nullptr;
    tile_view viewport{};
    gtk::source timeout{};
    std::string pressed_mark{};
    bool inside = false, active_overlay = false;
    int width = 0, height = 0;
    double maximum = 1, full_edge = 0;
    std::size_t index = 0;
    void
    show_marks () const
    {
      const auto mode = marks->options.mode;
      marks->visible = mode != overlay_mode::none
                       && (inside || active_overlay
                           || (mode >= overlay_mode::always
                               && mode != overlay_mode::block));
    }

    void
    redraw () const
    {
      const auto mode = marks->options.mode;
      gtk_widget_set_visible (GTK_WIDGET (info),
                              marks->visible
                                  && (mode == overlay_mode::extended
                                      || mode == overlay_mode::extended_hover
                                      || (mode == overlay_mode::mixed
                                          && (inside || active_overlay))));
      gtk_widget_queue_draw (overlay);
    }
  };

  browse_session &session;
  work_queue &queue;
  loader load;
  activate open;
  browse_mode mode;
  gtk::source single;
  std::function<void ()> selected{};
  gtk::owned<GtkWidget> scroller;
  GtkGridView *grid;
  gtk::owned<GtkGridView> retained_grid;
  gtk::owned<GtkWidget> viewport
      = gtk::hold (gtk_viewport_new (nullptr, nullptr));
  GtkOverlay *comparison = GTK_OVERLAY (gtk_overlay_new ());
  std::vector<GtkWidget *> slots;
  std::vector<tile_placement> placement;
  std::vector<double> aspects;
  GtkStringList *model;
  GtkEventController *keys;
  browse_page page{};
  std::map<GtkWidget *, tile> bound;
  std::size_t culling = 0, strip_start = 0;
  std::optional<version_id> chosen{};
  std::optional<version_id> comparison_anchor{};
  std::set<version_id> comparison_selection{};
  std::optional<pointer_sample> cursor{};
  controls actions{};
  board_view view{};
  thumbnail_options options{};
  int width = 820, height = 684, columns = 5, row_height = 164;
  bool strip = false, force_info = false;
  int strip_height = 0;
  gtk::wakeup done{ [this] { poll (); } };
  gtk::connections links;
  // GTK can keep a list item, or a widget in it, beyond the table
  std::map<GtkWidget *, gtk::connections> item_links;

  state (browse_session &session, work_queue &queue, loader load,
         activate open, browse_mode mode)
      : session (session), queue (queue), load (std::move (load)),
        open (std::move (open)), mode (mode)
  {
    gtk_viewport_set_child (GTK_VIEWPORT (viewport.get ()),
                            GTK_WIDGET (comparison));
    gtk_widget_set_focusable (GTK_WIDGET (comparison), true);
    gtk_overlay_set_child (comparison, gtk_drawing_area_new ());
    const auto point_at = [this] (std::optional<pointer_sample> point)
      {
        cursor = point;
        refocus ();
      };
    bind_input (GTK_WIDGET (comparison),
                { .motion = point_at,
                  .leave = [point_at] { point_at ({}); },
                  .capture = true });
    links.push_back (gtk::connect (
        comparison, "get-child-position",
        [this] (GtkOverlay *, GtkWidget *child, GdkRectangle *bounds)
          {
            const auto it = bound.find (child);
            if (it == bound.end ())
              return false;
            const auto &p = placement[it->second.index];
            *bounds = { p.x, p.y, p.width, p.height };
            return true;
          }));
    model = gtk_string_list_new (nullptr);
    auto *factory = gtk_signal_list_item_factory_new ();
    links.push_back (
        gtk::connect (factory, "setup",
                      [this] (GtkListItemFactory *, GtkListItem *item)
                        {
                          gtk_list_item_set_child (item, setup (true));
                          gtk_list_item_set_activatable (item, false);
                          gtk_list_item_set_selectable (item, false);
                        }));
    links.push_back (gtk::connect (
        factory, "teardown", [this] (GtkListItemFactory *, GtkListItem *item)
          { item_links.erase (gtk_list_item_get_child (item)); }));
    links.push_back (
        gtk::connect (factory, "bind",
                      [this] (GtkListItemFactory *, GtkListItem *item)
                        {
                          bind (gtk_list_item_get_child (item),
                                gtk_list_item_get_position (item));
                        }));
    links.push_back (gtk::connect (
        factory, "unbind",
        [this] (GtkListItemFactory *, GtkListItem *item)
          {
            auto previous = bound.extract (gtk_list_item_get_child (item));
            if (previous.empty ())
              return;
            auto &t = previous.mapped ();
            clear (t);
          }));
    grid = GTK_GRID_VIEW (gtk_grid_view_new (
        GTK_SELECTION_MODEL (gtk_no_selection_new (G_LIST_MODEL (model))),
        factory));
    retained_grid = gtk::hold (grid);
    gtk_widget_add_css_class (GTK_WIDGET (grid), "thumbnails");
    gtk_grid_view_set_max_columns (grid, 12);
    scroller = gtk::hold (gtk_scrolled_window_new ());
    gtk_scrolled_window_set_child (GTK_SCROLLED_WINDOW (scroller.get ()),
                                   GTK_WIDGET (grid));
    gtk_widget_set_hexpand (scroller.get (), true);
    gtk_widget_set_vexpand (scroller.get (), true);
    links.push_back (gtk::connect (scroller.get (), "map",
                                   [this]
                                     {
                                       for (auto &[item, t] : bound)
                                         if (t.deferred
                                             && this->session.current (t.cell))
                                           render (t);
                                     }));
    links.push_back (gtk::connect (scroller.get (), "unmap",
                                   [this]
                                     {
                                       for (auto &[item, t] : bound)
                                         if (t.result)
                                           {
                                             cancel (t);
                                             t.deferred = true;
                                           }
                                     }));

    keys = gtk_event_controller_key_new ();
    gtk_event_controller_set_propagation_phase (keys, GTK_PHASE_CAPTURE);
    links.push_back (gtk::connect (
        keys, "key-pressed",
        [this] (GtkEventControllerKey *, guint key, guint,
                GdkModifierType mods)
          {
            if (mods & (GDK_CONTROL_MASK | GDK_ALT_MASK))
              return false;
            if (!view.comparing ()
                && (key == GDK_KEY_Left || key == GDK_KEY_Right))
              return step (key == GDK_KEY_Left ? -1 : 1);
            const auto anchor = this->session.anchor ();
            if (key == GDK_KEY_Return && anchor)
              {
                // it can drop this table
                const auto show = this->open;
                show (*anchor);
                return true;
              }
            if (key == GDK_KEY_space && anchor
                && this->mode != browse_mode::editing)
              {
                select ({ this->session.generation (), *anchor },
                        selection_mode::toggle);
                return true;
              }
            return false;
          }));
    gtk_widget_add_controller (scroller.get (), keys);
    bind_input (GTK_WIDGET (grid),
                { .capture = true,
                  .press = [this] (pointer_sample point)
                    {
                      if (strip || view.layout != board_layout::grid)
                        return false;
                      for (auto *widget
                           = gtk_widget_pick (GTK_WIDGET (grid), point.x,
                                              point.y, GTK_PICK_DEFAULT);
                           widget && widget != GTK_WIDGET (grid);
                           widget = gtk_widget_get_parent (widget))
                        if (bound.contains (widget))
                          return false;
                      this->session.clear_selection ();
                      return true;
                    } });

    bind_input (
        scroller.get (),
        { .scroll =
              [this] (pointer_sample point, double dx, double dy)
            {
              const bool solo = point.modifiers & GDK_SHIFT_MASK;
              const double delta
                  = std::abs (dx) > std::abs (dy) ? (solo ? dx : -dx) : dy;
              if (!delta)
                return false;
              const int direction = delta < 0 ? -1 : 1;
              if (strip)
                return strip_height ? false : step (direction);
              if (view.comparing ())
                {
                  if (point.modifiers & GDK_CONTROL_MASK)
                    zoom (-.5 * direction, solo, point.x, point.y);
                  else
                    step (direction);
                  return true;
                }
              if ((point.modifiers & GDK_CONTROL_MASK)
                  || view.layout == board_layout::zoomable)
                {
                  if (actions.size)
                    actions.size (direction);
                  return true;
                }
              if (options.smooth)
                return false;
              adjust (0, row_height * direction);
              return true;
            },
          .middle =
              [this] (pointer_sample point)
            {
              if (view.comparing ())
                zoom (0, point.modifiers & GDK_SHIFT_MASK, point.x, point.y);
            },
          .capture = true });
    refresh ();
  }

  ~state ()
  {
    unbind_input (GTK_WIDGET (comparison));
    unbind_input (scroller.get ());
    unbind_input (GTK_WIDGET (grid));
    links.clear ();
    item_links.clear ();
    for (auto &[item, t] : bound)
      clear (t);
    gtk_widget_remove_controller (scroller.get (), keys);
    gtk_grid_view_set_model (grid, nullptr);
    gtk_grid_view_set_factory (grid, nullptr);
    gtk_scrolled_window_set_child (GTK_SCROLLED_WINDOW (scroller.get ()),
                                   nullptr);
  }

  static void
  show_progress (const tile &t)
  {
    const bool waiting = t.result && !gtk_picture_get_paintable (t.picture);
    gtk_widget_set_visible (
        gtk_widget_get_prev_sibling (GTK_WIDGET (t.picture)), waiting);
    gtk_accessible_update_state (GTK_ACCESSIBLE (t.picture),
                                 GTK_ACCESSIBLE_STATE_BUSY, waiting, -1);
  }

  static void
  cancel (tile &t)
  {
    if (auto pending = std::exchange (t.result, {}))
      {
        pending->cancel ();
        show_progress (t);
      }
  }

  void
  clear (tile &t)
  {
    cancel (t);
    if (t.inside && session.hovering () == t.cell.id)
      session.hover ({});
    unbind_transfer (GTK_WIDGET (gtk_widget_get_parent (t.overlay)));
    gtk_picture_set_paintable (t.picture, nullptr);
    gtk_label_set_text (t.info, "");
    *t.marks = {};
    t.redraw ();
  }

  void
  adjust (double x, double y)
  {
    auto *window = GTK_SCROLLED_WINDOW (scroller.get ());
    const auto add = [] (GtkAdjustment *a, double d)
      { gtk_adjustment_set_value (a, gtk_adjustment_get_value (a) + d); };
    add (gtk_scrolled_window_get_hadjustment (window), x);
    add (gtk_scrolled_window_get_vadjustment (window), y);
  }

  void
  pan (double dx, double dy, bool solo)
  {
    if (view.layout == board_layout::zoomable)
      return adjust (-dx, -dy);
    for (auto &[item, t] : bound)
      if (!solo || t.cell.id == session.hovering ())
        {
          t.viewport.move (dx, dy, t.width, t.height);
          gtk_widget_queue_allocate (item);
        }
  }

  void
  zoom (double change, bool solo, double x, double y)
  {
    double u = 0, v = 0;
    bool enlarged = false;
    for (const auto &[item, t] : bound)
      if (t.cell.id == session.hovering ())
        {
          graphene_point_t start, at;
          graphene_point_init (&start, x, y);
          if (gtk_widget_compute_point (scroller.get (), t.overlay, &start,
                                        &at))
            {
              u = at.x / std::max (1, t.width) - .5;
              v = at.y / std::max (1, t.height) - .5;
            }
          enlarged = t.viewport.zoom > 1;
        }
    if (!change)
      change = enlarged ? -1e6 : 1e6;
    for (auto &[item, t] : bound)
      if (!solo || t.cell.id == session.hovering ())
        {
          t.viewport.scale (change, u, v, t.width, t.height, t.maximum);
          t.marks->scale
              = t.viewport.zoom == 1 ? 0 : t.viewport.zoom / t.maximum;
          gtk_widget_queue_allocate (item);
          t.redraw ();
          const int edge
              = std::ceil (t.viewport.zoom * std::max (t.width, t.height));
          if (edge > t.edge)
            {
              t.edge = edge;
              render (t);
            }
        }
  }

  void
  refocus ()
  {
    // loading an aspect ratio can move a tile under a stationary pointer
    if (!view.comparing ())
      return;
    const auto point = cursor.value_or (pointer_sample{});
    for (const auto &[item, t] : bound)
      {
        const auto &p = placement[t.index];
        const double x = point.x - p.x, y = point.y - p.y;
        const bool inside
            = cursor && x >= 0 && x < p.width && y >= 0 && y < p.height;
        if (inside || t.inside)
          motion (item, x, y, inside);
      }
  }

  void
  motion (GtkWidget *item, double x, double y, bool inside)
  {
    auto it = bound.find (item);
    if (it == bound.end ())
      return;
    auto &t = it->second;
    auto &marks = *t.marks;
    const bool was_inside = std::exchange (t.inside, inside);
    if (inside)
      session.hover (t.cell);
    else if (was_inside && session.hovering () == t.cell.id)
      session.hover ({});
    t.timeout = {};
    if (force_info)
      {
        marks.options.mode = overlay_mode::block;
        marks.visible = true;
        t.redraw ();
        return;
      }
    marks.options.mode = options.mode;
    const auto mode = marks.options.mode;
    if (strip_height && this->mode == browse_mode::editing
        && was_inside != inside)
      mark ();
    t.show_marks ();
    const auto action
        = inside ? marks.hit (t.width, t.height, x, y) : std::string{};
    marks.hover = inside && action.empty () ? "image" : action;
    if (inside && mode == overlay_mode::block && options.timeout >= 0)
      t.timeout = gtk::after (1000 * options.timeout,
                              [&t]
                                {
                                  t.marks->visible = false;
                                  t.redraw ();
                                });
    t.redraw ();
  }

  bool
  select (browse_cell cell, selection_mode how)
  {
    if (!session.select (cell, how, mode))
      return false;
    mark ();
    notify ();
    return true;
  }

  void
  release (GtkWidget *item, GtkGestureClick *gesture, int presses, double x,
           double y)
  {
    const auto it = bound.find (item);
    if (it == bound.end () || !std::exchange (it->second.pressed, false)
        || !gtk_widget_contains (item, x, y))
      return;
    const auto cell = it->second.cell;
    const auto mods = gtk_event_controller_get_current_event_state (
                          GTK_EVENT_CONTROLLER (gesture))
                      & gtk_accelerator_get_default_mod_mask ();
    auto &t = it->second;
    if (!t.pressed_mark.empty ())
      {
        const auto mark = std::exchange (t.pressed_mark, {});
        if (mark == t.marks->hit (t.width, t.height, x, y)
            && session.current (cell))
          actions.mark (item, t.marks->row, mark, GdkModifierType (mods));
        return;
      }
    if (view.comparing ())
      {
        if (!options.pointer && view.layout != board_layout::preview)
          {
            if (chosen == cell.id)
              chosen.reset ();
            else
              chosen = cell.id;
            mark ();
            notify ();
          }
        return;
      }
    if (mods == GDK_SHIFT_MASK || mods == GDK_CONTROL_MASK)
      {
        // a range in the strip does not activate its endpoint
        const auto how = mods == GDK_SHIFT_MASK ? selection_mode::extend
                                                : selection_mode::toggle;
        if (strip_height && mode == browse_mode::collection)
          session.select (cell, how, browse_mode::editing);
        else
          select (cell, how);
      }
    else if (mode != browse_mode::editing)
      select (cell, selection_mode::replace);
    else if (presses == 1 && !single)
      {
        // a double click must preserve the rest of the selection
        int delay;
        g_object_get (gtk_widget_get_settings (scroller.get ()),
                      "gtk-double-click-time", &delay, nullptr);
        single = gtk::after (delay, [this, cell]
                               { select (cell, selection_mode::replace); });
      }
  }

  GtkWidget *
  setup (bool grid_item)
  {
    auto *box = gtk_overlay_new ();
    gtk_widget_add_css_class (box, "thumbnail");
    gtk_widget_set_overflow (box, GTK_OVERFLOW_HIDDEN);
    auto *progress = gtk_drawing_area_new ();
    gtk_widget_add_css_class (progress, "thumbnail-progress");
    gtk_widget_set_can_target (progress, false);
    gtk_widget_set_visible (progress, false);
    gtk::draw (GTK_DRAWING_AREA (progress), _working);
    gtk_overlay_set_child (GTK_OVERLAY (box), progress);
    auto *image = gtk_picture_new ();
    gtk_picture_set_content_fit (GTK_PICTURE (image), GTK_CONTENT_FIT_CONTAIN);
    gtk_overlay_add_overlay (GTK_OVERLAY (box), image);
    auto *overlay = gtk_drawing_area_new ();
    gtk_widget_set_can_target (overlay, false);
    auto &marks = gtk::attach<thumbnail_overlay> (overlay);
    gtk::draw (GTK_DRAWING_AREA (overlay),
               [&marks] (GtkDrawingArea *area, cairo_t *cr, int w, int h)
                 { marks.draw (area, cr, w, h); });
    gtk_overlay_add_overlay (GTK_OVERLAY (box), overlay);
    auto *info = gtk_label_new (nullptr);
    gtk_label_set_ellipsize (GTK_LABEL (info), PANGO_ELLIPSIZE_MIDDLE);
    gtk_label_set_yalign (GTK_LABEL (info), 0);
    gtk_widget_set_overflow (info, GTK_OVERFLOW_HIDDEN);
    gtk_widget_set_can_target (info, false);
    gtk_widget_set_visible (info, false);
    gtk_overlay_add_overlay (GTK_OVERLAY (box), info);
    auto *item = box;
    auto &events = item_links[item];
    events.push_back (gtk::connect (
        box, "get-child-position",
        [this, item, image, info] (GtkOverlay *parent, GtkWidget *child,
                                   GdkRectangle *rect)
          {
            auto it = bound.find (item);
            if (it == bound.end ())
              return false;
            auto &t = it->second;
            const int w = t.width = gtk_widget_get_width (GTK_WIDGET (parent)),
                      h = t.height
                      = gtk_widget_get_height (GTK_WIDGET (parent));
            if (child == image || child == info)
              {
                const bool extended
                    = t.marks->options.mode == overlay_mode::extended;
                int text_height = 0;
                if ((extended || child == info)
                    && *gtk_label_get_text (GTK_LABEL (info)))
                  gtk_widget_measure (info, GTK_ORIENTATION_VERTICAL, -1,
                                      nullptr, &text_height, nullptr, nullptr);
                const int footer = std::min (h, int (std::min (22., w / 9.4)));
                const int above_footer = std::max (0, h - footer - 3);
                const int label_height = std::min (text_height, above_footer);
                const int label_y = above_footer - label_height;
                if (child == info)
                  {
                    const int inset = std::min (4, w / 2);
                    *rect = { inset, label_y, w - 2 * inset, label_height };
                    return true;
                  }
                const int top = extended ? std::min (footer, label_y) : 0;
                const int photo_height = extended ? label_y - top : h;
                if (t.full_edge > 0)
                  t.maximum = std::max (
                      1., t.full_edge / std::max (1, std::max (w, h)));
                const auto &v = t.viewport;
                const int sw = std::round (w * v.zoom),
                          sh = std::round (photo_height * v.zoom);
                *rect = { int ((w - sw) / 2 + v.x),
                          int (top + (photo_height - sh) / 2 + v.y), sw, sh };
              }
            else
              *rect = { 0, 0, w, h };
            return true;
          }));
    auto *click = gtk_gesture_click_new ();
    gtk_gesture_single_set_button (GTK_GESTURE_SINGLE (click),
                                   GDK_BUTTON_PRIMARY);
    events.push_back (gtk::connect (
        click, "pressed",
        [this, item] (GtkGestureClick *gesture, int presses, double x,
                      double y)
          {
            if (view.comparing ())
              gtk_widget_grab_focus (GTK_WIDGET (comparison));
            const auto it = bound.find (item);
            if (it == bound.end ())
              return;
            const auto cell = it->second.cell;
            auto &t = it->second;
            if (actions.mark
                && !(t.pressed_mark = t.marks->hit (t.width, t.height, x, y))
                        .empty ())
              {
                t.pressed = true;
                gtk_gesture_set_state (GTK_GESTURE (gesture),
                                       GTK_EVENT_SEQUENCE_CLAIMED);
                return;
              }
            if (view.comparing ()
                || (strip_height && mode == browse_mode::collection)
                || view.layout == board_layout::zoomable
                || (!strip && session.selection ().size () > 1
                    && session.selection ().contains (cell.id)))
              {
                if (presses != 2)
                  {
                    t.pressed = true;
                    return;
                  }
              }
            else if (mode == browse_mode::editing)
              {
                it->second.pressed = true;
                if (presses != 2)
                  return;
                single = {};
                if (!session.activate (cell))
                  return;
                mark ();
                notify ();
              }
            else
              {
                const auto mods
                    = gtk_event_controller_get_current_event_state (
                        GTK_EVENT_CONTROLLER (gesture));
                const auto how = mods & GDK_SHIFT_MASK ? selection_mode::extend
                                 : mods & GDK_CONTROL_MASK
                                     ? selection_mode::toggle
                                     : selection_mode::replace;
                if (!select (cell, how) || presses != (strip ? 1 : 2))
                  return;
              }
            // it can drop this table
            const auto show = this->open;
            show (cell.id);
          }));
    {
      events.push_back (gtk::connect (click, "cancel",
                                      [this, item]
                                        {
                                          if (auto it = bound.find (item);
                                              it != bound.end ())
                                            it->second.pressed = false;
                                        }));
      events.push_back (
          gtk::connect (click, "released",
                        [this, item] (GtkGestureClick *gesture, int presses,
                                      double x, double y)
                          { release (item, gesture, presses, x, y); }));
    }
    gtk_widget_add_controller (box, GTK_EVENT_CONTROLLER (click));

    if (grid_item)
      {
        auto *pointer = gtk_event_controller_motion_new ();
        for (const char *event : { "enter", "motion" })
          events.push_back (gtk::connect (
              pointer, event,
              [this, item] (GtkEventControllerMotion *, double x, double y)
                {
                  // GTK can pick a recycled tile before allocation
                  if (gtk_widget_get_width (item)
                      && gtk_widget_get_height (item))
                    motion (item, x, y, true);
                }));
        events.push_back (gtk::connect (pointer, "leave", [this, item]
                                          { motion (item, 0, 0, false); }));
        gtk_widget_add_controller (box, pointer);
      }
    auto *drag = gtk_gesture_drag_new ();
    events.push_back (gtk::connect (
        drag, "drag-update",
        [this, item] (GtkGestureDrag *gesture, double dx, double dy)
          {
            if (!view.comparing () && view.layout != board_layout::zoomable)
              return;
            const auto held = bound.find (item);
            if (held == bound.end ())
              return;
            if (std::hypot (dx, dy) > 3)
              held->second.pressed = false;
            auto &last = *gtk::attached<std::pair<double, double>> (gesture);
            const bool solo = gtk_event_controller_get_current_event_state (
                                  GTK_EVENT_CONTROLLER (gesture))
                              & GDK_SHIFT_MASK;
            pan (dx - last.first, dy - last.second, solo);
            last = { dx, dy };
          }));
    gtk::attach<std::pair<double, double>> (drag);
    events.push_back (gtk::connect (
        drag, "drag-begin",
        [drag] { *gtk::attached<std::pair<double, double>> (drag) = {}; }));
    gtk_widget_add_controller (box, GTK_EVENT_CONTROLLER (drag));
    return box;
  }

  std::optional<std::size_t>
  anchor () const
  {
    const auto id = session.anchor ();
    return id ? session.position (*id) : std::nullopt;
  }

  void
  notify () const
  {
    if (selected)
      selected ();
  }

  void
  mark (GtkWidget *item, tile &t)
  {
    auto style = session.selection ().contains (t.cell.id)
                     ? gtk_widget_add_css_class
                     : gtk_widget_remove_css_class;
    style (item, "selected");
    style = session.anchor () == t.cell.id ? gtk_widget_add_css_class
                                           : gtk_widget_remove_css_class;
    style (item, "anchor");
    if (strip_height && mode == browse_mode::editing)
      {
        const bool active
            = session.anchor () == t.cell.id
              && !std::ranges::any_of (bound, [] (const auto &entry)
                                         { return entry.second.inside; });
        (active ? gtk_widget_add_css_class
                : gtk_widget_remove_css_class) (item, "hover");
        const auto mode = t.marks->options.mode;
        t.active_overlay = active && mode != overlay_mode::block;
        if (mode != overlay_mode::block)
          {
            t.show_marks ();
            t.redraw ();
          }
      }
    (options.pointer ? gtk_widget_add_css_class
                     : gtk_widget_remove_css_class) (item, "pointer");
    (chosen == t.cell.id && view.layout != board_layout::preview
         ? gtk_widget_add_css_class
         : gtk_widget_remove_css_class) (item, "chosen");
  }

  bool
  comparison_changed () const
  {
    return view.comparing ()
           && (comparison_anchor != session.anchor ()
               || comparison_selection != session.selection ());
  }

  void
  mark ()
  {
    if (comparison_changed ())
      {
        refresh ();
        return;
      }
    for (auto &[item, t] : bound)
      mark (item, t);
  }

  void
  describe (GtkWidget *item, tile &t, const browse_row &row)
  {
    std::string label = row.filename.empty () ? _ ("offline") : row.filename;
    if (!g_utf8_validate (label.c_str (), -1, nullptr))
      label = _ ("unreadable filename");
    if (row.rejected)
      label += std::string (" ") + _ ("rejected");
    else if (row.rating)
      label += " " + std::string (row.rating, '*');
    gtk_picture_set_alternative_text (t.picture, label.c_str ());
    gtk_widget_set_tooltip_text (item, nullptr);
    t.marks->row = row;
    t.marks->options = options;
  }

  void
  bind (GtkWidget *item, std::size_t i)
  {
    const auto &row = page.rows.at (i);
    auto *picture = GTK_PICTURE (gtk_widget_get_next_sibling (
        gtk_overlay_get_child (GTK_OVERLAY (item))));
    auto *overlay = gtk_widget_get_next_sibling (GTK_WIDGET (picture));
    (strip_height ? gtk_widget_add_css_class
                  : gtk_widget_remove_css_class) (overlay, "filmstrip");
    gtk_widget_set_size_request (
        item,
        view.layout == board_layout::zoomable ? std::max (1, row_height - 6)
        : strip && !strip_height              ? 74
                                              : 1,
        view.comparing () ? 1
        : strip_height    ? row_height
                          : std::max (1, row_height - 6));
    const int w = view.comparing () ? placement[i].width
                  : strip           ? row_height
                                    : width / columns;
    const int h = view.comparing () ? placement[i].height : row_height;
    auto &t = bound
                  .try_emplace (item, page.cell (i), picture, std::nullopt,
                                view.layout == board_layout::preview
                                    ? std::max (width, height)
                                    : std::max (w, h))
                  .first->second;
    t.index = i;
    t.width = w;
    t.height = h;
    t.overlay = overlay;
    t.marks = gtk::attached<thumbnail_overlay> (overlay);
    t.info = GTK_LABEL (gtk_widget_get_next_sibling (overlay));
    describe (item, t, row);
    motion (item, 0, 0, false);
    if (actions.mark && view.layout == board_layout::grid)
      bind_transfer (
          item, {},
          [this, cell = t.cell] () -> std::optional<transfer_payload>
            {
              if (!session.current (cell))
                return {};
              auto ids = session.selection ().contains (cell.id)
                             ? session.freeze (false, false).versions
                             : std::vector{ cell.id };
              version_transfer payload{ { cell.generation }, std::move (ids) };
              for (auto id : payload.versions)
                payload.files.push_back (
                    session.page (*session.position (id), 1)
                        .rows.front ()
                        .path);
              return payload;
            });
    mark (item, t);
    render (t);
  }

  void
  render (tile &t)
  {
    t.deferred = !gtk_widget_get_mapped (scroller.get ());
    if (t.deferred)
      return;
    if (t.result)
      t.result->cancel ();
    const auto i = t.index;
    t.result = queue.submit (
        [source
         = browse_page{ page.generation, page.offset + i, { page.rows[i] } },
         load = load, edge = t.edge, details = actions.details,
         peak = options.peaking] (std::stop_token stop)
          {
            check_canceled (stop);
            auto info = details ? details (source.rows.front ())
                                : thumbnail_details{};
            auto photo = load (source, edge, stop);
            check_canceled (stop);
            auto &frame = photo.frame;
            auto &pixels
                = frame.monitor_codes ? *frame.monitor_codes : frame.pixels;
            info.regions = std::move (photo.regions);
            if (peak)
              pixels
                  = focus_peaking (pixels, frame.monitor_codes.has_value ());
            return loaded{ std::move (photo), std::move (info) };
          },
        done.remote ());
    show_progress (t);
  }

  void
  reload (version_id id)
  {
    const auto row = std::ranges::find (page.rows, id, &browse_row::id);
    const auto at = session.position (id);
    if (row == page.rows.end () || !at)
      return;
    row->head = session.page (*at, 1).rows.front ().head;
    for (auto &[item, t] : bound)
      if (t.cell.id == id)
        render (t);
  }

  bool
  busy () const
  {
    return std::ranges::any_of (
        bound,
        [] (const auto &entry) { return entry.second.result.has_value (); });
  }

  void
  poll ()
  {
    for (auto &[item, t] : bound)
      {
        auto result = take_finished (t.result);
        if (!result)
          continue;
        show_progress (t);
        if (!session.current (t.cell))
          continue;
        try
          {
            auto loaded_tile = result->get ();
            auto &reply = loaded_tile.photo;
            if (reply.ticket->cell != t.cell)
              continue;
            g_autoptr (GdkTexture) texture = frame_texture (reply.frame);
            g_autoptr (GdkPaintable) paintable
                = _logical (texture, double (reply.ticket->extent) / t.edge);
            gtk_picture_set_paintable (t.picture, paintable);
            t.marks->details = std::move (loaded_tile.details);
            const auto &info = t.marks->details;
            gtk_label_set_markup (t.info, info.text.c_str ());
            const auto area = reply.frame.pixels.bounds ();
            const auto extent = std::max (area.width, area.height)
                                / reply.frame.pixels.grid ().scale;
            const auto density = double (reply.ticket->extent) / t.edge;
            t.full_edge = extent / density;
            if (view.comparing () && t.viewport.zoom == 1)
              {
                aspects[t.index] = double (area.width) / area.height;
                placement = pack_comparison (aspects, width, height);
                refocus ();
                gtk_widget_queue_allocate (GTK_WIDGET (comparison));
              }
            gtk_widget_set_tooltip_markup (
                item, options.tooltip && !info.tooltip.empty ()
                          ? info.tooltip.c_str ()
                          : nullptr);
            t.redraw ();
          }
        catch (const std::exception &error)
          {
            gtk_picture_set_alternative_text (t.picture, _ ("unavailable"));
            gtk_widget_set_tooltip_text (item, error.what ());
          }
      }
  }

  void
  synchronize (const browse_page &next, bool moved)
  {
    if (comparison_selection != session.selection ())
      view.follow = false;
    if (next.rows.empty ())
      view.first.reset ();
    else
      {
        const auto head = next.cell (0);
        view.first = head.id;
        const auto &selected = session.selection ();
        const bool replace
            = view.follow
              && (next.rows.size () != selected.size ()
                  || !std::ranges::all_of (
                      next.rows, [&] (const browse_row &row)
                        { return selected.contains (row.id); }));
        if (replace)
          {
            // the last displayed photo is the pivot for a subsequent Shift
            // range
            session.select (head);
            for (std::size_t i = 1; i < next.rows.size (); ++i)
              session.select (next.cell (i), selection_mode::toggle);
          }
        if (moved || replace)
          session.focus (head);
      }
    comparison_anchor = session.anchor ();
    comparison_selection = session.selection ();
  }

  bool
  refresh (int delta = 0)
  {
    if (session.generation () != page.generation)
      single = {};
    const auto at = anchor ();
    std::size_t start = 0;
    if (strip_height)
      start = strip_start;
    else if (strip && at)
      start = std::min (*at,
                        session.size () - std::min (session.size (), culling));
    auto actual = view;
    if (comparison_anchor != session.anchor ())
      actual.first.reset ();
    if (view.layout == board_layout::dynamic
        && session.selection ().size () > 1)
      actual.size = std::min<int> (session.selection ().size (), 25);
    if (view.comparing ())
      culling = actual.size;
    auto next
        = view.comparing ()
              ? comparison_page (session, actual, delta)
              : session.page (start, culling ? culling : session.size ());
    if (delta
        && (next.rows.empty ()
            || (delta < 0 ? next.offset >= page.offset
                          : next.offset <= page.offset)))
      return false;
    if (view.comparing ())
      synchronize (next, delta != 0);
    // updating facts revokes render tickets, not the comparison geometry
    if (view.comparing () && next.generation != page.generation
        && std::ranges::equal (page.rows, next.rows, {}, &browse_row::id,
                               &browse_row::id))
      {
        page = std::move (next);
        for (auto &[item, t] : bound)
          {
            t.cell = page.cell (t.index);
            t.pressed = false;
            t.pressed_mark.clear ();
            if (t.inside)
              session.hover (t.cell);
            describe (item, t, page.rows[t.index]);
            mark (item, t);
            t.redraw ();
            render (t);
          }
        return true;
      }
    // GTK may keep the old list items until its next layout. invalidate
    // their tickets immediately when the collection changes.
    for (auto &[item, t] : bound)
      clear (t);
    bound.clear ();
    page = std::move (next);
    const int count = page.rows.size ();
    auto *window = GTK_SCROLLED_WINDOW (scroller.get ());
    if (view.comparing ())
      {
        if (view.layout != board_layout::preview && chosen
            && !std::ranges::contains (page.rows, *chosen, &browse_row::id))
          chosen.reset ();
        if (gtk_scrolled_window_get_child (window) != viewport.get ())
          {
            gtk_string_list_splice (
                model, 0, g_list_model_get_n_items (G_LIST_MODEL (model)),
                nullptr);
            gtk_scrolled_window_set_child (window, viewport.get ());
            gtk_scrolled_window_set_policy (window, GTK_POLICY_EXTERNAL,
                                            GTK_POLICY_EXTERNAL);
            gtk_widget_add_css_class (scroller.get (), "comparison");
          }
        aspects.assign (count, 1.);
        placement = pack_comparison (aspects, width, height);
        while (slots.size () < page.rows.size ())
          {
            auto *box = setup (false);
            gtk_overlay_add_overlay (comparison, box);
            slots.push_back (box);
          }
        for (std::size_t i = 0; i < slots.size (); ++i)
          {
            const bool visible = i < page.rows.size ();
            gtk_widget_set_visible (slots[i], visible);
            if (visible)
              bind (slots[i], i);
          }
        if (delta)
          session.hover (page.cell (0));
        refocus ();
        gtk_widget_queue_allocate (GTK_WIDGET (comparison));
        return true;
      }
    if (gtk_scrolled_window_get_child (window) != GTK_WIDGET (grid))
      {
        gtk_scrolled_window_set_child (window, GTK_WIDGET (grid));
        gtk_widget_remove_css_class (scroller.get (), "comparison");
      }
    columns = strip                                   ? std::max (1, count)
              : view.layout == board_layout::zoomable ? 13
                                                      : view.size;
    row_height
        = strip ? (strip_height ? strip_height : 94) : width / view.size;
    gtk_grid_view_set_min_columns (grid, 1);
    gtk_grid_view_set_max_columns (grid, columns);
    gtk_grid_view_set_min_columns (grid, columns);
    if (!strip)
      {
        const auto policy
            = options.scrollbars ? GTK_POLICY_AUTOMATIC : GTK_POLICY_EXTERNAL;
        gtk_scrolled_window_set_policy (GTK_SCROLLED_WINDOW (scroller.get ()),
                                        view.layout == board_layout::zoomable
                                            ? policy
                                            : GTK_POLICY_EXTERNAL,
                                        policy);
      }
    std::vector<const char *> names;
    for (const auto &row : page.rows)
      names.push_back (g_utf8_validate (row.filename.c_str (), -1, nullptr)
                           ? row.filename.c_str ()
                           : "");
    names.push_back (nullptr);
    gtk_string_list_splice (model, 0,
                            g_list_model_get_n_items (G_LIST_MODEL (model)),
                            names.data ());
    if (at && *at >= start && *at < start + page.rows.size ())
      gtk_grid_view_scroll_to (grid, *at - start, GTK_LIST_SCROLL_NONE,
                               nullptr);
    return true;
  }

  bool
  step (int delta)
  {
    if (view.comparing ())
      {
        if (comparison_changed ())
          refresh ();
        if (!refresh (delta))
          return false;
        notify ();
        return true;
      }
    if (!session.step (delta, mode))
      return false;
    if (culling)
      refresh ();
    else
      {
        mark ();
        if (const auto at = anchor ())
          gtk_grid_view_scroll_to (grid, *at, GTK_LIST_SCROLL_FOCUS, nullptr);
      }
    notify ();
    return true;
  }
};

thumb_table::thumb_table (browse_session &session, work_queue &queue,
                          loader load, activate open, browse_mode mode)
    : data (std::make_unique<state> (session, queue, std::move (load),
                                     std::move (open), mode))
{
}

thumb_table::~thumb_table () = default;

GtkWidget *
thumb_table::widget () const
{
  return data->scroller.get ();
}

GtkPicture *
thumb_table::picture (version_id id) const
{
  for (const auto &[item, tile] : data->bound)
    if (tile.cell.id == id)
      return tile.picture;
  return nullptr;
}

bool
thumb_table::busy () const
{
  return data->busy ();
}
void
thumb_table::refresh ()
{
  data->refresh ();
}
void
thumb_table::mark ()
{
  data->mark ();
}
void
thumb_table::reload (version_id id)
{
  data->reload (id);
}
std::size_t
thumb_table::culling () const
{
  return data->culling;
}
std::optional<version_id>
thumb_table::culling_selection () const
{
  return data->chosen;
}
void
thumb_table::set_loader (loader load)
{
  data->load = std::move (load);
  data->refresh ();
}

void
thumb_table::filmstrip (std::size_t count, int height, std::size_t first)
{
  if (data->strip && data->strip_height == height && data->culling == count
      && data->strip_start == first
      && data->page.generation == data->session.generation ())
    return;
  data->strip_start = first;
  data->strip = true;
  data->strip_height = height;
  data->culling = count;
  gtk_widget_set_vexpand (data->scroller.get (), false);
  if (height)
    {
      gtk_widget_add_css_class (data->scroller.get (), "filmstrip");
      gtk_scrolled_window_set_policy (
          GTK_SCROLLED_WINDOW (data->scroller.get ()), GTK_POLICY_EXTERNAL,
          GTK_POLICY_EXTERNAL);
    }
  else
    gtk_widget_set_size_request (data->scroller.get (), 200, 126);
  data->refresh ();
}

void
thumb_table::cull (std::size_t count)
{
  show (count ? board_view{ board_layout::fixed, int (count) } : board_view{});
}
bool
thumb_table::step (int delta)
{
  return data->step (delta);
}
std::span<const browse_row>
thumb_table::rows () const
{
  return data->page.rows;
}

void
thumb_table::observe (std::function<void ()> selected)
{
  data->selected = std::move (selected);
}

board_view
thumb_table::view () const
{
  auto result = data->view;
  if (result.comparing ())
    result.size = data->culling;
  return result;
}
void
thumb_table::show (board_view view, loader load)
{
  if (load)
    data->load = std::move (load);
  data->force_info = false;
  if (data->view.comparing ())
    data->session.hover ({});
  if (!view.comparing ())
    {
      data->chosen.reset ();
      data->cursor.reset ();
    }
  if (view.layout != data->view.layout)
    {
      data->comparison_anchor = data->session.anchor ();
      data->comparison_selection = view.comparing ()
                                       ? data->session.selection ()
                                       : std::set<version_id>{};
    }
  data->view = view;
  data->culling = view.comparing () ? view.size : 0;
  data->refresh ();
}
void
thumb_table::toggle_restriction ()
{
  auto &view = data->view;
  if (view.layout == board_layout::fixed
      || view.layout == board_layout::preview)
    view.restricted = !view.restricted;
}
void
thumb_table::resize (int width, int height)
{
  if (width > 0 && height > 0
      && (width != data->width || height != data->height))
    {
      data->width = width;
      data->height = height;
      data->refresh ();
    }
}
int
thumb_table::edge () const
{
  return data->row_height;
}
void
thumb_table::configure (thumbnail_options options)
{
  if (std::exchange (data->options.pointer, options.pointer)
      != options.pointer)
    {
      data->chosen.reset ();
      data->mark ();
    }
  if (options != data->options)
    {
      data->options = options;
      data->refresh ();
    }
}
void
thumb_table::bind (controls actions)
{
  data->actions = std::move (actions);
  data->refresh ();
}
void
thumb_table::zoom (double change, bool single, double x, double y)
{
  data->zoom (change, single, x, y);
}
void
thumb_table::show_info (bool enabled)
{
  if (!data->view.comparing () || data->force_info == enabled
      || (data->options.mode != overlay_mode::none
          && data->options.mode != overlay_mode::block))
    return;
  data->force_info = enabled;
  for (auto &[item, t] : data->bound)
    data->motion (item, 0, 0, t.inside);
}
std::optional<version_id>
thumb_table::before (double x, double y) const
{
  for (const auto &[item, t] : data->bound)
    {
      graphene_rect_t box;
      if (gtk_widget_compute_bounds (t.overlay, widget (), &box)
          && x >= box.origin.x && y >= box.origin.y
          && x < box.origin.x + box.size.width
          && y < box.origin.y + box.size.height)
        {
          const auto i = t.index + (x > box.origin.x + box.size.width * .5);
          if (i < data->page.rows.size ())
            return data->page.rows[i].id;
        }
    }
  return {};
}
}
