/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ui/dtgtk/thumbtable.hpp"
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
  };

  browse_session &session;
  work_queue &queue;
  loader load;
  activate open;
  GtkWidget *scroller;
  GtkGridView *grid;
  GtkStringList *model;
  GtkEventController *keys;
  browse_page page{};
  std::map<GtkListItem *, tile> bound;
  std::size_t culling = 0;
  bool strip = false;
  guint timer = 0;

  state (browse_session &session, work_queue &queue, loader load,
         activate open)
      : session (session), queue (queue), load (std::move (load)),
        open (std::move (open))
  {
    model = gtk_string_list_new (nullptr);
    auto *factory = gtk_signal_list_item_factory_new ();
    g_signal_connect (factory, "setup",
                      G_CALLBACK (+[] (GtkListItemFactory *, GtkListItem *item,
                                       state *s) { s->setup (item); }),
                      this);
    g_signal_connect (factory, "bind",
                      G_CALLBACK (+[] (GtkListItemFactory *, GtkListItem *item,
                                       state *s) { s->bind (item); }),
                      this);
    g_signal_connect (
        factory, "unbind",
        G_CALLBACK (+[] (GtkListItemFactory *, GtkListItem *item, state *s)
                      {
                        auto previous = s->bound.extract (item);
                        if (previous.empty ())
                          return;
                        auto &t = previous.mapped ();
                        if (t.result)
                          t.result->cancel ();
                        gtk_picture_set_paintable (t.picture, nullptr);
                      }),
        this);
    grid = GTK_GRID_VIEW (gtk_grid_view_new (
        GTK_SELECTION_MODEL (gtk_no_selection_new (G_LIST_MODEL (model))),
        factory));
    gtk_widget_add_css_class (GTK_WIDGET (grid), "thumbnails");
    gtk_grid_view_set_max_columns (grid, 12);
    scroller = gtk_scrolled_window_new ();
    g_object_ref_sink (scroller);
    gtk_scrolled_window_set_child (GTK_SCROLLED_WINDOW (scroller),
                                   GTK_WIDGET (grid));
    gtk_widget_set_hexpand (scroller, true);
    gtk_widget_set_vexpand (scroller, true);

    keys = gtk_event_controller_key_new ();
    gtk_event_controller_set_propagation_phase (keys, GTK_PHASE_CAPTURE);
    g_signal_connect (
        keys, "key-pressed",
        G_CALLBACK (+[] (GtkEventControllerKey *, guint key, guint,
                         GdkModifierType mods, state *s) -> gboolean
                      {
                        if (mods & (GDK_CONTROL_MASK | GDK_ALT_MASK))
                          return false;
                        if (key == GDK_KEY_Left || key == GDK_KEY_Right)
                          return s->step (key == GDK_KEY_Left ? -1 : 1);
                        if (key == GDK_KEY_Return && s->session.anchor ())
                          {
                            auto show = s->open;
                            show (*s->session.anchor ());
                            return true;
                          }
                        if (key == GDK_KEY_space && s->session.anchor ())
                          {
                            s->session.select ({ s->session.generation (),
                                                 *s->session.anchor () },
                                               selection_mode::toggle);
                            s->mark ();
                            return true;
                          }
                        return false;
                      }),
        this);
    gtk_widget_add_controller (scroller, keys);
    refresh ();
  }

  ~state ()
  {
    if (timer)
      g_source_remove (timer);
    gtk_widget_remove_controller (scroller, keys);
    gtk_grid_view_set_model (grid, nullptr);
    gtk_grid_view_set_factory (grid, nullptr);
    gtk_scrolled_window_set_child (GTK_SCROLLED_WINDOW (scroller), nullptr);
    g_object_unref (scroller);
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
    g_object_set_data (G_OBJECT (item), "dt-table", this);

    auto *click = gtk_gesture_click_new ();
    gtk_gesture_single_set_button (GTK_GESTURE_SINGLE (click),
                                   GDK_BUTTON_PRIMARY);
    g_signal_connect_object (
        click, "pressed",
        G_CALLBACK (+[] (GtkGestureClick *gesture, int presses, double, double,
                         GtkListItem *row)
                      {
                        auto *s = static_cast<state *> (
                            g_object_get_data (G_OBJECT (row), "dt-table"));
                        const auto it = s->bound.find (row);
                        if (it == s->bound.end ())
                          return;
                        const auto cell = it->second.cell;
                        const auto mods
                            = gtk_event_controller_get_current_event_state (
                                GTK_EVENT_CONTROLLER (gesture));
                        auto mode = mods & GDK_SHIFT_MASK
                                        ? selection_mode::extend
                                    : mods & GDK_CONTROL_MASK
                                        ? selection_mode::toggle
                                        : selection_mode::replace;
                        if (!s->session.select (cell, mode))
                          return;
                        s->mark ();
                        if (presses == (s->strip ? 1 : 2))
                          {
                            auto show = s->open;
                            show (cell.id);
                          }
                      }),
        item, G_CONNECT_DEFAULT);
    gtk_widget_add_controller (box, GTK_EVENT_CONTROLLER (click));

    auto *motion = gtk_event_controller_motion_new ();
    g_signal_connect_object (
        motion, "enter",
        G_CALLBACK (
            +[] (GtkEventControllerMotion *, double, double, GtkListItem *row)
              {
                auto *s = static_cast<state *> (
                    g_object_get_data (G_OBJECT (row), "dt-table"));
                if (auto it = s->bound.find (row); it != s->bound.end ())
                  s->session.hover (it->second.cell);
              }),
        item, G_CONNECT_DEFAULT);
    g_signal_connect_object (
        motion, "leave",
        G_CALLBACK (+[] (GtkEventControllerMotion *, GtkListItem *row)
                      {
                        auto *s = static_cast<state *> (
                            g_object_get_data (G_OBJECT (row), "dt-table"));
                        s->session.hover ({});
                      }),
        item, G_CONNECT_DEFAULT);
    gtk_widget_add_controller (box, motion);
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
    const int edge = strip ? 68 : culling ? 480 : 156;
    gtk_widget_set_size_request (GTK_WIDGET (picture),
                                 strip     ? 74
                                 : culling ? 100
                                           : 136,
                                 edge);
    auto *caption = GTK_LABEL (gtk_widget_get_last_child (box));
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
          });
    if (!timer)
      timer = g_timeout_add (
          12,
          [] (gpointer data) -> gboolean
            {
              auto *s = static_cast<state *> (data);
              if (s->poll ())
                return G_SOURCE_CONTINUE;
              s->timer = 0;
              return G_SOURCE_REMOVE;
            },
          this);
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
  poll ()
  {
    bool busy = false;
    for (auto &[item, t] : bound)
      {
        if (!t.result)
          continue;
        const auto status = t.result->status ();
        if (status == job_status::accepted || status == job_status::running)
          {
            busy = true;
            continue;
          }
        auto result = std::move (*t.result);
        t.result.reset ();
        if (!session.current (t.cell))
          continue;
        try
          {
            auto reply = result.get ();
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
    return busy;
  }

  void
  refresh ()
  {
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
    if (culling && session.anchor ())
      start = std::min (*session.position (*session.anchor ()),
                        session.size () - std::min (session.size (), culling));
    page = session.page (start, culling ? culling : session.size ());
    gtk_grid_view_set_max_columns (grid, culling ? culling : 12);
    std::vector<const char *> names;
    for (const auto &row : page.rows)
      names.push_back (g_utf8_validate (row.filename.c_str (), -1, nullptr)
                           ? row.filename.c_str ()
                           : "");
    names.push_back (nullptr);
    gtk_string_list_splice (model, 0,
                            g_list_model_get_n_items (G_LIST_MODEL (model)),
                            names.data ());
    if (auto anchor = session.anchor ())
      gtk_grid_view_scroll_to (grid, *session.position (*anchor) - start,
                               GTK_LIST_SCROLL_NONE, nullptr);
  }

  bool
  step (int delta)
  {
    if (!session.step (delta))
      return false;
    if (culling)
      refresh ();
    else
      {
        mark ();
        gtk_grid_view_scroll_to (grid, *session.position (*session.anchor ()),
                                 GTK_LIST_SCROLL_FOCUS, nullptr);
      }
    return true;
  }
};

thumb_table::thumb_table (browse_session &session, work_queue &queue,
                          loader load, activate open)
    : data (std::make_unique<state> (session, queue, std::move (load),
                                     std::move (open)))
{
}

thumb_table::~thumb_table () = default;

GtkWidget *
thumb_table::widget () const
{
  return data->scroller;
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
  return data->timer != 0;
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
thumb_table::filmstrip (std::size_t count)
{
  data->strip = true;
  data->culling = count;
  gtk_widget_set_vexpand (data->scroller, false);
  gtk_widget_set_size_request (data->scroller, 200, 126);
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
}
