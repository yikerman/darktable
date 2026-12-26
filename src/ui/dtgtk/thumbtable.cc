/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ui/dtgtk/thumbtable.hpp"
#include "ui/gtk_ffi.hpp"
#include "ui/gui/presenter.hpp"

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

struct thumb_table::state
{
  struct tile
  {
    browse_cell cell;
    GtkPicture *picture;
    std::optional<job<thumbnail_result>> result;
    int edge;
    bool pressed = false;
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
  GtkStringList *model;
  GtkEventController *keys;
  browse_page page{};
  std::map<GtkListItem *, tile> bound;
  std::size_t culling = 0;
  bool strip = false;
  int strip_height = 0;
  gtk::wakeup done{ [this] { poll (); } };
  gtk::connections links;
  // GTK can keep a list item, or a widget in it, beyond the table
  std::map<GtkListItem *, gtk::connections> item_links;

  state (browse_session &session, work_queue &queue, loader load,
         activate open, browse_mode mode)
      : session (session), queue (queue), load (std::move (load)),
        open (std::move (open)), mode (mode)
  {
    model = gtk_string_list_new (nullptr);
    auto *factory = gtk_signal_list_item_factory_new ();
    links.push_back (gtk::connect (
        factory, "setup",
        [this] (GtkListItemFactory *, GtkListItem *item) { setup (item); }));
    links.push_back (gtk::connect (
        factory, "teardown", [this] (GtkListItemFactory *, GtkListItem *item)
          { item_links.erase (item); }));
    links.push_back (gtk::connect (
        factory, "bind",
        [this] (GtkListItemFactory *, GtkListItem *item) { bind (item); }));
    links.push_back (
        gtk::connect (factory, "unbind",
                      [this] (GtkListItemFactory *, GtkListItem *item)
                        {
                          auto previous = bound.extract (item);
                          if (previous.empty ())
                            return;
                          auto &t = previous.mapped ();
                          if (t.result)
                            t.result->cancel ();
                          gtk_picture_set_paintable (t.picture, nullptr);
                        }));
    grid = GTK_GRID_VIEW (gtk_grid_view_new (
        GTK_SELECTION_MODEL (gtk_no_selection_new (G_LIST_MODEL (model))),
        factory));
    gtk_widget_add_css_class (GTK_WIDGET (grid), "thumbnails");
    gtk_grid_view_set_max_columns (grid, 12);
    scroller = gtk::hold (gtk_scrolled_window_new ());
    gtk_scrolled_window_set_child (GTK_SCROLLED_WINDOW (scroller.get ()),
                                   GTK_WIDGET (grid));
    gtk_widget_set_hexpand (scroller.get (), true);
    gtk_widget_set_vexpand (scroller.get (), true);

    keys = gtk_event_controller_key_new ();
    gtk_event_controller_set_propagation_phase (keys, GTK_PHASE_CAPTURE);
    links.push_back (gtk::connect (
        keys, "key-pressed",
        [this] (GtkEventControllerKey *, guint key, guint,
                GdkModifierType mods)
          {
            if (mods & (GDK_CONTROL_MASK | GDK_ALT_MASK))
              return false;
            if (key == GDK_KEY_Left || key == GDK_KEY_Right)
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
    refresh ();
  }

  ~state ()
  {
    links.clear ();
    item_links.clear ();
    for (auto &[item, t] : bound)
      if (t.result)
        t.result->cancel ();
    gtk_widget_remove_controller (scroller.get (), keys);
    gtk_grid_view_set_model (grid, nullptr);
    gtk_grid_view_set_factory (grid, nullptr);
    gtk_scrolled_window_set_child (GTK_SCROLLED_WINDOW (scroller.get ()),
                                   nullptr);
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
  release (GtkListItem *item, GtkGestureClick *gesture, int presses, double x,
           double y)
  {
    const auto it = bound.find (item);
    if (it == bound.end () || !std::exchange (it->second.pressed, false)
        || !gtk_widget_contains (gtk_list_item_get_child (item), x, y))
      return;
    const auto cell = it->second.cell;
    const auto mods = gtk_event_controller_get_current_event_state (
                          GTK_EVENT_CONTROLLER (gesture))
                      & gtk_accelerator_get_default_mod_mask ();
    if (mods == GDK_CONTROL_MASK)
      select (cell, selection_mode::toggle);
    else if (mods == GDK_SHIFT_MASK)
      select (cell, selection_mode::extend);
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

  void
  setup (GtkListItem *item)
  {
    auto *box = gtk_box_new (GTK_ORIENTATION_VERTICAL, 4);
    gtk_widget_add_css_class (box, "thumbnail");
    auto *image = gtk_picture_new ();
    gtk_picture_set_content_fit (GTK_PICTURE (image), GTK_CONTENT_FIT_CONTAIN);
    gtk_box_append (GTK_BOX (box), image);
    auto *caption = gtk_label_new (nullptr);
    gtk_label_set_ellipsize (GTK_LABEL (caption), PANGO_ELLIPSIZE_MIDDLE);
    gtk_box_append (GTK_BOX (box), caption);
    gtk_list_item_set_child (item, box);
    gtk_list_item_set_activatable (item, false);
    gtk_list_item_set_selectable (item, false);

    auto &events = item_links[item];
    auto *click = gtk_gesture_click_new ();
    gtk_gesture_single_set_button (GTK_GESTURE_SINGLE (click),
                                   GDK_BUTTON_PRIMARY);
    events.push_back (gtk::connect (
        click, "pressed",
        [this, item] (GtkGestureClick *gesture, int presses)
          {
            const auto it = bound.find (item);
            if (it == bound.end ())
              return;
            const auto cell = it->second.cell;
            if (mode == browse_mode::editing)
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
    if (mode == browse_mode::editing)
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

    auto *motion = gtk_event_controller_motion_new ();
    events.push_back (
        gtk::connect (motion, "enter",
                      [this, item]
                        {
                          if (auto it = bound.find (item); it != bound.end ())
                            this->session.hover (it->second.cell);
                        }));
    events.push_back (
        gtk::connect (motion, "leave", [this] { this->session.hover ({}); }));
    gtk_widget_add_controller (box, motion);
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
  mark (GtkListItem *item, const tile &t)
  {
    auto *box = gtk_list_item_get_child (item);
    auto style = session.selection ().contains (t.cell.id)
                     ? gtk_widget_add_css_class
                     : gtk_widget_remove_css_class;
    style (box, "selected");
    style = session.anchor () == t.cell.id ? gtk_widget_add_css_class
                                           : gtk_widget_remove_css_class;
    style (box, "anchor");
  }

  void
  mark ()
  {
    if (strip_height)
      {
        const auto at = anchor ().value_or (0);
        if (page.offset != (at > culling / 2 ? at - culling / 2 : 0))
          {
            refresh ();
            return;
          }
        gtk_widget_queue_allocate (gtk_widget_get_parent (scroller.get ()));
      }
    for (const auto &[item, t] : bound)
      mark (item, t);
  }

  void
  bind (GtkListItem *item)
  {
    const auto i = gtk_list_item_get_position (item);
    const auto &row = page.rows.at (i);
    auto *box = gtk_list_item_get_child (item);
    auto *picture = GTK_PICTURE (gtk_widget_get_first_child (box));
    const int edge = strip_height ? strip_height
                     : strip      ? 68
                     : culling    ? 480
                                  : 156;
    gtk_widget_set_size_request (GTK_WIDGET (picture),
                                 strip_height ? 1
                                 : strip      ? 74
                                 : culling    ? 100
                                              : 1,
                                 strip_height       ? strip_height - 6
                                 : strip || culling ? edge
                                                    : 164);
    auto *caption = GTK_LABEL (gtk_widget_get_last_child (box));
    gtk_widget_set_visible (GTK_WIDGET (caption),
                            !strip_height && (strip || culling));
    std::string label = row.filename.empty () ? _ ("offline") : row.filename;
    if (!g_utf8_validate (label.c_str (), -1, nullptr))
      label = _ ("unreadable filename");
    if (row.group_size > 1)
      label += "  (" + std::to_string (row.group_size) + ")";
    if (row.rejected)
      label += std::string ("  ") + _ ("rejected");
    else if (row.rating)
      label += "  " + std::string (row.rating, '*');
    gtk_label_set_text (caption, label.c_str ());
    gtk_picture_set_alternative_text (picture, label.c_str ());
    gtk_widget_set_tooltip_text (box, label.c_str ());

    auto &t = bound.emplace (item, tile{ page.cell (i), picture, {}, edge })
                  .first->second;
    mark (item, t);
    render (i, t);
  }

  void
  render (std::size_t i, tile &t)
  {
    if (t.result)
      t.result->cancel ();
    t.result = queue.submit (
        [source
         = browse_page{ page.generation, page.offset + i, { page.rows[i] } },
         load = load, edge = t.edge] (std::stop_token stop)
          {
            check_canceled (stop);
            return load (source, edge, stop);
          },
        done.remote ());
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
        render (row - page.rows.begin (), t);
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
        if (!result || !session.current (t.cell))
          continue;
        try
          {
            auto reply = result->get ();
            if (reply.ticket->cell != t.cell)
              continue;
            g_autoptr (GdkTexture) texture = frame_texture (reply.frame);
            g_autoptr (GdkPaintable) paintable
                = _logical (texture, double (reply.ticket->extent) / t.edge);
            gtk_picture_set_paintable (t.picture, paintable);
          }
        catch (const std::exception &error)
          {
            gtk_label_set_text (GTK_LABEL (gtk_widget_get_last_child (
                                    gtk_list_item_get_child (item))),
                                _ ("unavailable"));
            gtk_widget_set_tooltip_text (gtk_list_item_get_child (item),
                                         error.what ());
          }
      }
  }

  void
  refresh ()
  {
    if (session.generation () != page.generation)
      single = {};
    // GTK may keep the old list items until its next layout. invalidate
    // their tickets immediately when the collection changes.
    for (auto &[item, t] : bound)
      {
        if (t.result)
          t.result->cancel ();
        gtk_picture_set_paintable (t.picture, nullptr);
      }
    bound.clear ();
    std::size_t start = 0;
    const auto at = anchor ();
    if (strip_height && at)
      start = *at > culling / 2 ? *at - culling / 2 : 0;
    else if (culling && at)
      start = std::min (*at,
                        session.size () - std::min (session.size (), culling));
    page = session.page (start, culling ? culling : session.size ());
    const auto columns = strip_height
                             ? std::max<std::size_t> (1, page.rows.size ())
                         : culling ? culling
                                   : 5;
    gtk_grid_view_set_min_columns (grid, 1);
    gtk_grid_view_set_max_columns (grid, columns);
    if (strip_height || !culling)
      gtk_grid_view_set_min_columns (grid, columns);
    std::vector<const char *> names;
    for (const auto &row : page.rows)
      names.push_back (g_utf8_validate (row.filename.c_str (), -1, nullptr)
                           ? row.filename.c_str ()
                           : "");
    names.push_back (nullptr);
    gtk_string_list_splice (model, 0,
                            g_list_model_get_n_items (G_LIST_MODEL (model)),
                            names.data ());
    if (at)
      gtk_grid_view_scroll_to (grid, *at - start, GTK_LIST_SCROLL_NONE,
                               nullptr);
  }

  bool
  step (int delta)
  {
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
void
thumb_table::set_loader (loader load)
{
  data->load = std::move (load);
  data->refresh ();
}

void
thumb_table::filmstrip (std::size_t count, int height)
{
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
  data->culling = count;
  data->refresh ();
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
}
