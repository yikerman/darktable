/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "catalog/photo_groups.h"
#include "ui/gui/view_router.hpp"
#include "ui/libs/image.hpp"
#include "ui/views/darkroom.hpp"
#include "ui/views/preview.hpp"

#include <algorithm>
#include <cmath>
#include <glib/gi18n.h>
#include <ranges>

namespace dt
{
namespace
{
constexpr int edge = 100;
const setting<int> height{ "plugins/darkroom/duplicate",
                           "windowheight",
                           N_ ("height of the duplicates view"),
                           400,
                           edge,
                           4096 };

std::vector<version_id>
_siblings (catalog_store &store, const version_info &version)
{
  if (const auto path = version_location (store, version.id))
    return location_versions (store, *path);
  auto ids = source_versions (store, version.source);
  std::erase_if (ids, [&] (version_id id)
                   { return version_location (store, id).has_value (); });
  return ids;
}

enum class version_action
{
  open,
  duplicate,
  original,
  remove
};

void
_saved (desk &d, std::function<void (const version_info &)> then)
{
  auto &room = *d.editor ();
  const auto image = room.current ();
  if (const auto drag = image->document.editor.dragging ())
    image->actions.send (drag->session, end_drag{ *drag });

  // a save can branch the active version. copy the head that was acknowledged
  room.leave (
      [&room, image, then = std::move (then)] (const std::string &error)
        {
          if (!error.empty ())
            return room.resume_saving ();
          then (image->document.version ());
        });
}

version_id
_copy (desk &d, version_id id, version_action action)
{
  auto change = duplicate_versions (d.store (), d.events (), std::array{ id },
                                    action == version_action::duplicate);
  const auto copy
      = std::ranges::find_if (
            change.places, [] (const auto &entry)
              { return !entry.second.before && entry.second.after; })
            ->first;
  d.history ().record (std::move (change));
  return copy;
}

void
_change (desk &d, version_id id, version_action action)
{
  const auto image = d.editor ()->current ();
  if (!image || d.editor ()->leaving ())
    return;
  const bool current = id == image->document.version ().id;
  if (action == version_action::open && current)
    return;
  gtk_widget_grab_focus (d.editor ()->canvas ());
  _saved (
      d,
      [&d, id, action, current] (const version_info &version)
        {
          const auto target = current ? version.id : id;
          if (std::ranges::contains (_siblings (d.store (), version), target))
            d.browse ().focus_edit (action == version_action::open
                                        ? target
                                        : _copy (d, target, action));
        });
}

void
_remove (desk &d, GtkWidget *button, const browse_row &row)
{
  const auto image = d.editor ()->current ();
  if (!image || d.editor ()->leaving ())
    return;
  const auto id = row.id;
  const auto changed = [&d]
    {
      d.report (_ ("the duplicate changed and was not deleted"),
                severity::warning);
    };
  const auto ask = [&d, id, changed, button = gtk::weak (button)] (
                       std::optional<revision_id> head)
    {
      const auto remove = [&d, id, head, changed]
        {
          const auto latest = find_version (d.store (), id);
          if (!latest || latest->head != head
              || _siblings (d.store (), *latest).size () < 2)
            return changed ();
          d.history ().record (
              remove_versions (d.store (), d.events (), std::array{ id }));
        };
      if (!d.settings ().get (ask_delete))
        return remove ();
      if (button && gtk_widget_get_mapped (button.get ()))
        confirm (button.get (), _ ("delete duplicate?"),
                 _ ("do you really want to delete the duplicate (without "
                    "deleting the source image file on disk)?"),
                 remove);
    };
  if (id != image->document.version ().id)
    return ask (row.head);
  _saved (d,
          [&d, id, changed, ask] (const version_info &version)
            {
              if (id != version.id)
                return changed ();
              const auto ids = _siblings (d.store (), version);
              if (ids.size () < 2)
                return changed ();
              const auto at = std::ranges::find (ids, id);
              // cancel keeps the neighbor open, as in libs/duplicate.c:146-168
              d.browse ().focus_edit (at + 1 == ids.end () ? at[-1] : at[1]);
              ask (version.head);
            });
}

bool
_enabled (const action_call &call)
{
  const auto *room = call.host.editor ();
  return room && room->current () && !room->leaving ();
}

action_spec
_action (const char *name, const char *label, version_action action)
{
  return { .name = name,
           .label = label,
           .run =
               [action] (const action_call &call)
             {
               auto &d = call.host;
               _change (d, d.editor ()->current ()->document.version ().id,
                        action);
             },
           .views = { "darkroom" },
           .enabled = _enabled };
}

action_spec
_filmstrip (const char *name, const char *label, version_action action,
            GdkModifierType mods)
{
  // the filmstrip commands leave the current photograph open
  return { .name = name,
           .label = label,
           .run =
               [action] (const action_call &call)
             {
               auto &d = call.host;
               const auto current
                   = d.editor ()->current ()->document.version ().id;
               const auto id = d.settings ().get (prefer_hover)
                                   ? d.browse ().hovering ().value_or (current)
                                   : current;
               if (id == current && action == version_action::duplicate)
                 _saved (d, [&d, action] (const version_info &version)
                           { _copy (d, version.id, action); });
               else
                 _copy (d, id, action);
             },
           .views = { "darkroom" },
           .keys = { { GDK_KEY_d, mods } },
           .enabled = _enabled };
}

void
_icon (const paint_context &ctx, version_action action)
{
  auto *cr = ctx.cr;
  cairo_translate (cr, (ctx.width - 16) * .5, (ctx.height - 16) * .5);
  cairo_scale (cr, 16, 16);
  cairo_set_line_width (cr, .08);
  if (action == version_action::duplicate)
    {
      cairo_rectangle (cr, .35, .35, .6, .6);
      cairo_stroke (cr);
      cairo_move_to (cr, 0, 0);
      cairo_line_to (cr, .7, 0);
      cairo_line_to (cr, .7, .22);
      cairo_line_to (cr, .22, .22);
      cairo_line_to (cr, .22, .7);
      cairo_line_to (cr, 0, .7);
      cairo_fill (cr);
      return;
    }
  if (action == version_action::original)
    cairo_arc (cr, .5, .5, .45, 0, 2 * G_PI);
  else
    cairo_rectangle (cr, .03, .03, .94, .94);
  cairo_fill (cr);
  cairo_set_source_rgb (cr, .2, .2, .2);
  cairo_translate (cr, .5, .5);
  if (action == version_action::remove)
    cairo_rotate (cr, G_PI_4);
  cairo_move_to (cr, -.25, 0);
  cairo_line_to (cr, .25, 0);
  cairo_move_to (cr, 0, -.25);
  cairo_line_to (cr, 0, .25);
  cairo_stroke (cr);
}

// match the axes at the center of the other version, as in views/view.c:2148
GdkPaintable *
_aligned (darkroom &room, const thumbnail_result &reply, GdkTexture *texture)
{
  const auto original = room.displayed_original ();
  if (!original)
    return nullptr;
  const auto frame = original_frame (*original);
  const auto projection = [&] (const edit &root, const render_options &options)
    {
      if (root.stack.empty ())
        return unchanged<space::shown> (frame.bounds);
      return edit_projection (root, root.stack.front ().id, frame, options)
          .map;
    };
  const auto request = room.view ()->accepted ()->request;
  const auto current = projection (*request->closure.root, request->options);
  const auto other = reply.ticket->root
                         ? projection (**reply.ticket->root, {})
                         : unchanged<space::shown> (frame.bounds);
  const auto &b = other.bounds;
  const auto point = [&] (double dx, double dy)
    {
      return current.forward (other.reverse (
          { b.x + (b.width - 1) * .5 + dx, b.y + (b.height - 1) * .5 + dy }));
    };
  const auto center = point (0, 0);
  const auto offset = [&] (double dx, double dy)
    {
      const auto p = point (dx, dy);
      const auto x = p.x - center.x, y = p.y - center.y;
      return pixel_point{ x, y };
    };
  auto x = offset (1, 0), y = offset (0, 1);
  if (!(std::abs (x.x * y.y - x.y * y.x) > 1e-10))
    return GDK_PAINTABLE (g_object_ref (texture));
  for (auto *axis : { &x, &y })
    {
      const auto length = std::hypot (axis->x, axis->y);
      axis->x /= length;
      axis->y /= length;
    }
  const float width = gdk_texture_get_width (texture),
              h = gdk_texture_get_height (texture);
  const auto size = GRAPHENE_SIZE_INIT (
      float (std::abs (x.x) * width + std::abs (y.x) * h),
      float (std::abs (x.y) * width + std::abs (y.y) * h));
  g_autoptr (GskTransform) transform = gsk_transform_matrix_2d (
      nullptr, x.x, x.y, y.x, y.y, size.width / 2, size.height / 2);
  auto *snapshot = gtk_snapshot_new ();
  gtk_snapshot_transform (snapshot, transform);
  const auto area = GRAPHENE_RECT_INIT (-width / 2, -h / 2, width, h);
  gtk_snapshot_append_texture (snapshot, texture, &area);
  return gtk_snapshot_free_to_paintable (snapshot, &size);
}

struct preview
{
  darkroom *room;
  gtk::owned<GtkWidget> widget = gtk::hold (gtk_picture_new ());
  std::optional<job<thumbnail_result>> pending;
  gtk::wakeup ready{
    [this]
      {
        if (auto done = take_finished (pending))
          {
            auto *picture = GTK_PICTURE (widget.get ());
            try
              {
                const auto reply = done->get ();
                g_autoptr (GdkTexture) texture = frame_texture (reply.frame);
                g_autoptr (GdkPaintable) aligned
                    = room ? _aligned (*room, reply, texture) : nullptr;
                if (room && !aligned)
                  return;
                gtk_picture_set_paintable (
                    picture, aligned ? aligned : GDK_PAINTABLE (texture));
                gtk_widget_set_visible (widget.get (), true);
              }
            catch (const std::exception &)
              {
                gtk_picture_set_alternative_text (picture, _ ("unavailable"));
              }
          }
      }
  };
  explicit preview (darkroom *room = nullptr) : room (room)
  {
    gtk_picture_set_content_fit (GTK_PICTURE (widget.get ()),
                                 GTK_CONTENT_FIT_CONTAIN);
    gtk_widget_set_can_target (widget.get (), false);
  }
  ~preview () { clear (); }

  void
  clear ()
  {
    if (pending)
      pending->cancel ();
    pending.reset ();
    gtk_widget_set_visible (widget.get (), false);
    gtk_picture_set_paintable (GTK_PICTURE (widget.get ()), nullptr);
  }
  void
  load (desk &d, const browse_row &row, int extent)
  {
    clear ();
    pending = d.workers ().submit (
        [load = d.thumbnails (),
         page = browse_page{ d.browse ().generation (), 0, { row } },
         extent] (std::stop_token stop) { return load (page, extent, stop); },
        ready.remote ());
  }
};

struct entry
{
  preview thumbnail;
  gtk::owned<GtkWidget> tile = gtk::hold (gtk_overlay_new ());
  GtkEditable *caption = GTK_EDITABLE (gtk_entry_new ());
  std::string name;
  thumbnail_overlay *marks{};
  gtk::connections links;
  ~entry () { unbind_input (tile.get ()); }
};

struct duplicates
{
  desk &owner;
  gtk::owned<GtkWidget> panel
      = gtk::hold (gtk_box_new (GTK_ORIENTATION_VERTICAL, 0));
  GtkScrolledWindow *scroll = GTK_SCROLLED_WINDOW (gtk_scrolled_window_new ());
  GtkBox *list = GTK_BOX (gtk_box_new (GTK_ORIENTATION_VERTICAL, 0));
  preview comparison{ owner.editor () };
  std::map<version_id, entry> rows;
  std::optional<version_id> active, held;
  bool changed = true;
  edit_events::subscription events;
  gtk::connections links;
  GtkWidget *handle = gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 0);

  explicit duplicates (desk &d) : owner (d)
  {
    gtk_scrolled_window_set_policy (scroll, GTK_POLICY_NEVER,
                                    GTK_POLICY_AUTOMATIC);
    gtk_scrolled_window_set_child (scroll, GTK_WIDGET (list));
    gtk_box_append (GTK_BOX (panel.get ()), GTK_WIDGET (scroll));
    gtk_widget_set_size_request (handle, -1, 5);
    gtk_widget_set_cursor_from_name (handle, "ns-resize");
    gtk_box_append (GTK_BOX (panel.get ()), handle);
    bind_input (handle,
                { .drag = [this] (drag_phase phase, pointer_sample p)
                    {
                      const auto current
                          = gtk_widget_get_height (GTK_WIDGET (scroll));
                      const auto next = std::clamp (
                          current + int (p.y), height.minimum, height.maximum);
                      if (phase == drag_phase::end)
                        owner.settings ().set (height, next);
                      if (phase != drag_phase::begin)
                        resize (phase == drag_phase::cancel
                                    ? owner.settings ().get (height)
                                    : next);
                    } });
    auto *overlay = comparison.widget.get ();
    gtk_widget_set_visible (overlay, false);
    gtk_widget_add_css_class (overlay, "comparison");
    auto *center = d.editor ()->canvas_overlay ();
    gtk_overlay_add_overlay (center, overlay);
    gtk_overlay_set_clip_overlay (center, overlay, true);
    links.push_back (gtk::connect (
        center, "get-child-position",
        [overlay, &d] (GtkOverlay *, GtkWidget *child, GdkRectangle *box)
          {
            if (child != overlay)
              return false;
            const auto map = canvas_mapping (d.editor ()->canvas ());
            if (!map)
              return false;
            *box = { int (std::round (map->origin.x)),
                     int (std::round (map->origin.y)),
                     int (std::round (map->bounds.width * map->scale)),
                     int (std::round (map->bounds.height * map->scale)) };
            return true;
          }));
    events = d.events ().subscribe (
        [this] (const edit_event &event)
          {
            if (!std::holds_alternative<live_edit> (event))
              {
                changed = true;
                owner.changed ();
              }
          });
    links.push_back (
        gtk::connect (panel.get (), "map", [this] { update (true); }));
    links.push_back (
        gtk::connect (panel.get (), "unmap", [this] { compare ({}); }));
  }

  ~duplicates ()
  {
    links.clear ();
    unbind_input (handle);
    gtk_overlay_remove_overlay (owner.editor ()->canvas_overlay (),
                                comparison.widget.get ());
  }

  void
  resize (int limit)
  {
    // the outer sidebar can otherwise shrink this scroller to a few pixels
    int natural;
    gtk_widget_measure (GTK_WIDGET (list), GTK_ORIENTATION_VERTICAL, -1,
                        nullptr, &natural, nullptr, nullptr);
    gtk_scrolled_window_set_min_content_height (scroll,
                                                std::min (limit, natural));
  }

  void
  compare (std::optional<version_id> target)
  {
    held = target;
    if (!target)
      return comparison.clear ();
    const auto map = canvas_mapping (owner.editor ()->canvas ());
    if (map)
      comparison.load (
          owner, rows.at (*target).marks->row,
          std::ceil (map->scale
                     * std::max (map->bounds.width, map->bounds.height)));
  }

  void
  add (entry &item, version_id id, int number, bool single)
  {
    auto *grid = GTK_GRID (gtk_grid_new ());
    gtk_widget_set_margin_start (GTK_WIDGET (grid), 12);
    gtk_widget_set_margin_end (GTK_WIDGET (grid), 12);
    gtk_widget_set_margin_top (GTK_WIDGET (grid), 4);
    gtk_widget_set_margin_bottom (GTK_WIDGET (grid), 4);
    gtk_box_append (list, GTK_WIDGET (grid));
    auto *tile = item.tile.get ();
    gtk_widget_set_size_request (tile, edge, edge);
    gtk_widget_add_css_class (tile, "thumbnail");
    gtk_grid_attach (grid, tile, 0, 0, 1, 2);
    gtk_overlay_set_child (GTK_OVERLAY (tile), gtk_drawing_area_new ());
    gtk_overlay_add_overlay (GTK_OVERLAY (tile), item.thumbnail.widget.get ());
    auto *marks = gtk_drawing_area_new ();
    gtk_widget_set_can_target (marks, false);
    item.marks = &gtk::attach<thumbnail_overlay> (marks);
    item.marks->visible = true;
    item.marks->options.mode = overlay_mode::always;
    gtk::draw (GTK_DRAWING_AREA (marks),
               [m = item.marks] (GtkDrawingArea *area, cairo_t *cr, int w,
                                 int h) { m->draw (area, cr, w, h); });
    gtk_overlay_add_overlay (GTK_OVERLAY (tile), marks);
    bind_input (tile, { .drag =
                            [this, id] (drag_phase phase, pointer_sample)
                          {
                            if (phase == drag_phase::begin && id != active)
                              compare (id);
                            if (phase == drag_phase::end
                                || phase == drag_phase::cancel)
                              compare ({});
                          },
                        .double_click = [this, id] (pointer_sample)
                          { _change (owner, id, version_action::open); } });

    auto *buttons = GTK_BOX (gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 0));
    gtk_grid_attach (grid, GTK_WIDGET (buttons), 1, 0, 1, 1);
    auto *label = gtk_label_new (std::to_string (number).c_str ());
    gtk_widget_set_hexpand (label, true);
    gtk_box_append (buttons, label);
    const auto button = [&] (const char *tooltip, version_action action)
      {
        auto *b = icon_button (tooltip, [action] (const paint_context &ctx)
                                 { _icon (ctx, action); });
        gtk_widget_add_css_class (b, "flat");
        gtk_box_append (buttons, b);
        item.links.push_back (
            gtk::connect (b, "clicked",
                          [this, b, id, action]
                            {
                              if (action == version_action::remove)
                                _remove (owner, b, rows.at (id).marks->row);
                              else
                                _change (owner, id, action);
                            }));
        return b;
      };
    auto *remove
        = button (_ ("delete this duplicate"), version_action::remove);
    gtk_widget_set_margin_end (remove, 6);
    if (single)
      {
        gtk_widget_set_sensitive (remove, false);
        gtk_widget_set_opacity (remove, 0);
      }
    button (_ ("create a duplicate of this image with same history stack"),
            version_action::duplicate);
    button (
        _ ("create a 'virgin' duplicate, discarding the source history stack"),
        version_action::original);

    auto *caption = item.caption;
    gtk_editable_set_width_chars (caption, 1);
    gtk_widget_set_hexpand (GTK_WIDGET (caption), true);
    gtk_widget_set_size_request (GTK_WIDGET (caption), -1, 36);
    gtk_widget_set_margin_start (GTK_WIDGET (caption), 6);
    gtk_widget_set_valign (GTK_WIDGET (caption), GTK_ALIGN_CENTER);
    gtk_grid_attach (grid, GTK_WIDGET (caption), 1, 1, 1, 1);
    auto *focus = gtk_event_controller_focus_new ();
    gtk_widget_add_controller (GTK_WIDGET (caption), focus);
    const auto save = [&d = owner, &item, id, caption]
      {
        const std::string text = gtk_editable_get_text (caption);
        if (item.name == text)
          return;
        d.history ().record (
            change_facts (d.store (), d.events (), std::array{ id },
                          { .metadata = { { "version_name", text } } }));
        item.name = text;
      };
    item.links.push_back (gtk::connect (focus, "leave", save));
    item.links.push_back (gtk::connect (caption, "activate", save));
  }

  void
  update (bool display = false)
  {
    if (!gtk_widget_get_mapped (panel.get ()))
      return;
    const auto image = owner.editor ()->current ();
    gtk_widget_set_sensitive (panel.get (), bool (image));
    if (!image)
      return compare ({});
    const auto &version = image->document.version ();
    if (!changed && active == version.id && !display)
      return;
    auto &store = owner.store ();
    const auto path = version_location (store, version.id)
                          .value_or (std::filesystem::path{});
    const auto ids = _siblings (store, version);
    const auto rebuild = !std::ranges::equal (ids, rows | std::views::keys);
    if (rebuild || active != version.id)
      compare ({});
    active = version.id;
    if (rebuild)
      {
        rows.clear ();
        while (auto *row = gtk_widget_get_first_child (GTK_WIDGET (list)))
          gtk_box_remove (list, row);
      }
    changed = false;
    int number = 0;
    for (const auto id : ids)
      {
        auto &item = rows[id];
        if (rebuild)
          add (item, id, number, ids.size () == 1);
        ++number;
        auto facts = read_facts (store, id);
        const auto name = facts.metadata["version_name"];
        if (name != item.name)
          {
            item.name = name;
            gtk_editable_set_text (item.caption, name.c_str ());
          }
        auto *tile = item.tile.get ();
        (id == active ? gtk_widget_add_css_class
                      : gtk_widget_remove_css_class) (tile, "selected");
        auto &row = item.marks->row;
        const auto head = find_version (store, id)->head;
        const bool reload = rebuild || display || row.head != head;
        row = { .id = id,
                .source = version.source,
                .head = head,
                .rating = facts.rating,
                .rejected = facts.rejected,
                .path = path,
                .labels = std::move (facts.labels) };
        gtk_widget_queue_draw (tile);
        if (reload)
          {
            item.thumbnail.load (owner, row, edge);
            if (held == id)
              compare (id);
          }
      }
    resize (owner.settings ().get (height));
  }
};

panel_instance
_build (desk &d)
{
  auto panel = std::make_shared<duplicates> (d);
  return { .widget = panel->panel.get (),
           .owner = panel,
           .update = [p = panel.get ()] { p->update (); },
           .display = [p = panel.get ()] { p->update (true); } };
}
}

namespace parts
{
extern const part duplicate{
  .panels
  = { { .name = "duplicate",
        .label = N_ ("duplicate manager"),
        .views = { "darkroom" },
        .side = panel_side::left,
        .position = 12,
        .build = _build,
        .expanded = false,
        .help
        = "module-reference/utility-modules/darkroom/duplicate-manager/" } },
  .actions
  = { _action ("duplicate/duplicate", N_ ("duplicate"),
               version_action::duplicate),
      _action ("duplicate/original", N_ ("original"),
               version_action::original),
      _filmstrip ("thumbtable/duplicate", N_ ("duplicate image"),
                  version_action::duplicate, GDK_CONTROL_MASK),
      _filmstrip ("thumbtable/original", N_ ("duplicate image virgin"),
                  version_action::original,
                  GdkModifierType (GDK_CONTROL_MASK | GDK_SHIFT_MASK)) }
};
}
}
