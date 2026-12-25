/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ui/views/slideshow.hpp"
#include "ui/gui/presenter.hpp"

#include <algorithm>
#include <cmath>
#include <glib/gi18n.h>
#include <map>
#include <stdexcept>
#include <utility>

namespace dt
{
namespace
{
void
_stop (guint &source)
{
  if (source)
    g_source_remove (std::exchange (source, 0));
}
}

struct slideshow::state
{
  const browse_page sequence;
  std::size_t index;
  work_queue &queue;
  thumb_table::loader load;
  std::function<void ()> leave;
  int delay;
  bool playing = false;
  GtkWidget *root;
  GtkPicture *picture;
  GtkLabel *message;
  GtkGesture *click;
  GdkSurface *surface = nullptr;
  int extent = 0;
  guint poll = 0, timer = 0, hide = 0;
  struct pending
  {
    std::size_t index;
    job<thumbnail_result> render;
  };
  std::optional<pending> work;
  std::map<std::size_t, std::shared_ptr<GdkTexture>> frames;

  state (const browse_session &collection, work_queue &queue,
         thumb_table::loader load, std::function<void ()> leave, int delay)
      : sequence (collection.page (0, collection.size ())), index (0),
        queue (queue), load (std::move (load)), leave (std::move (leave)),
        delay (std::clamp (delay, 1, 60))
  {
    if (sequence.rows.empty ())
      throw std::invalid_argument (
          _ ("there are no images in this collection"));
    const auto &selection = collection.selection ();
    const auto start
        = selection.size () == 1 ? *selection.begin () : *collection.anchor ();
    index = *collection.position (start);

    root = gtk_overlay_new ();
    g_object_ref_sink (root);
    gtk_widget_set_focusable (root, true);
    gtk_widget_set_hexpand (root, true);
    gtk_widget_set_vexpand (root, true);
    gtk_accessible_update_property (GTK_ACCESSIBLE (root),
                                    GTK_ACCESSIBLE_PROPERTY_LABEL,
                                    _ ("slideshow"), -1);
    picture = GTK_PICTURE (gtk_picture_new ());
    gtk_picture_set_content_fit (picture, GTK_CONTENT_FIT_CONTAIN);
    gtk_overlay_set_child (GTK_OVERLAY (root), GTK_WIDGET (picture));
    message = GTK_LABEL (gtk_label_new (nullptr));
    auto *label = GTK_WIDGET (message);
    gtk_widget_set_halign (label, GTK_ALIGN_CENTER);
    gtk_widget_set_valign (label, GTK_ALIGN_END);
    gtk_widget_set_margin_bottom (label, 20);
    gtk_widget_add_css_class (label, "osd");
    gtk_widget_set_can_target (label, false);
    gtk_overlay_add_overlay (GTK_OVERLAY (root), label);

    g_signal_connect (
        root, "map",
        G_CALLBACK (
            +[] (GtkWidget *w, state *s)
              {
                s->surface
                    = gtk_native_get_surface (gtk_widget_get_native (w));
                g_signal_connect (
                    s->surface, "layout",
                    G_CALLBACK (+[] (GdkSurface *, int, int, state *now)
                                  { now->resize (); }),
                    s);
                g_signal_connect_swapped (
                    s->surface, "notify::scale",
                    G_CALLBACK (+[] (state *now) { now->resize (); }), s);
                gtk_widget_grab_focus (w);
                gtk_widget_set_cursor_from_name (w, "none");
                s->resize ();
              }),
        this);
    g_signal_connect (root, "unmap",
                      G_CALLBACK (+[] (GtkWidget *, state *s) { s->stop (); }),
                      this);
    click = gtk_gesture_click_new ();
    gtk_gesture_single_set_button (GTK_GESTURE_SINGLE (click),
                                   GDK_BUTTON_PRIMARY);
    g_signal_connect (click, "pressed",
                      G_CALLBACK (+[] (GtkGestureClick *, int, double, double,
                                       state *s) { s->advance (1); }),
                      this);
    gtk_widget_add_controller (root, GTK_EVENT_CONTROLLER (click));
    bind_input (root,
                { .motion =
                      [this] (pointer_sample)
                    {
                      gtk_widget_set_cursor_from_name (root, "default");
                      transient ();
                    },
                  .secondary = [this] (pointer_sample) { advance (-1); },
                  .key =
                      [this] (guint key, GdkModifierType modifiers)
                    {
                      if (modifiers
                          & (GDK_CONTROL_MASK | GDK_ALT_MASK | GDK_SUPER_MASK))
                        return false;
                      switch (key)
                        {
                        case GDK_KEY_Escape:
                          {
                            auto exit = this->leave;
                            stop ();
                            exit ();
                            break;
                          }
                        case GDK_KEY_space:
                          play (!playing);
                          break;
                        case GDK_KEY_Left:
                        case GDK_KEY_Right:
                          play (false);
                          advance (key == GDK_KEY_Left ? -1 : 1);
                          break;
                        case GDK_KEY_Up:
                        case GDK_KEY_plus:
                        case GDK_KEY_KP_Add:
                          adjust (1);
                          break;
                        case GDK_KEY_Down:
                        case GDK_KEY_minus:
                        case GDK_KEY_KP_Subtract:
                          adjust (-1);
                          break;
                        default:
                          return false;
                        }
                      return true;
                    } });
  }

  ~state ()
  {
    g_signal_handlers_disconnect_by_data (root, this);
    g_signal_handlers_disconnect_by_data (click, this);
    gtk_widget_remove_controller (root, GTK_EVENT_CONTROLLER (click));
    unbind_input (root);
    stop ();
    g_object_unref (root);
  }

  void
  stop ()
  {
    playing = false;
    _stop (hide);
    if (surface)
      g_signal_handlers_disconnect_by_data (std::exchange (surface, nullptr),
                                            this);
    extent = 0;
    reset ();
  }

  void
  cancel ()
  {
    _stop (poll);
    if (work)
      work->render.cancel ();
    work.reset ();
  }

  void
  reset ()
  {
    cancel ();
    frames.clear ();
    present ();
  }

  void
  resize ()
  {
    const auto size = std::max (gdk_surface_get_width (surface),
                                gdk_surface_get_height (surface));
    const int pixels = std::ceil (size * gdk_surface_get_scale (surface));
    if (pixels <= extent)
      return;
    extent = pixels;
    reset ();
  }

  void
  transient ()
  {
    _stop (hide);
    hide = g_timeout_add (
        1000,
        [] (gpointer data) -> gboolean
          {
            auto *s = static_cast<state *> (data);
            s->hide = 0;
            gtk_widget_set_cursor_from_name (s->root, "none");
            if (gtk_picture_get_paintable (s->picture))
              gtk_label_set_text (s->message, "");
            return G_SOURCE_REMOVE;
          },
        this);
  }

  void
  adjust (int delta)
  {
    delay = std::clamp (delay + delta, 1, 60);
    g_autofree char *text = g_strdup_printf (
        ngettext ("slideshow delay set to %d second",
                  "slideshow delay set to %d seconds", delay),
        delay);
    gtk_label_set_text (message, text);
    transient ();
    arm ();
  }

  void
  arm ()
  {
    _stop (timer);
    // the visible image gets its entire interval even when decoding is slow
    if (!playing || !gtk_picture_get_paintable (picture))
      return;
    timer = g_timeout_add (
        delay * 1000,
        [] (gpointer data) -> gboolean
          {
            auto *s = static_cast<state *> (data);
            s->timer = 0;
            s->advance (1);
            return G_SOURCE_REMOVE;
          },
        this);
  }

  void
  play (bool on)
  {
    if (!surface || playing == on)
      return;
    playing = on;
    if (on)
      advance (1);
    else
      {
        _stop (timer);
        gtk_label_set_text (message, _ ("slideshow paused"));
        transient ();
      }
  }

  bool
  advance (int delta)
  {
    if (!surface)
      return false;
    const auto next = std::int64_t (index) + delta;
    if (next < 0 || std::size_t (next) >= sequence.rows.size ())
      {
        play (false);
        gtk_label_set_text (message, _ ("end of images"));
        transient ();
        return false;
      }
    index = next;
    const auto outside
        = [this] (std::size_t i) { return i + 2 < index || i > index + 2; };
    if (work && work->index != index
        && (!frames.contains (index) || outside (work->index)))
      cancel ();
    std::erase_if (frames,
                   [&] (const auto &pair) { return outside (pair.first); });
    present ();
    return true;
  }

  void
  present ()
  {
    _stop (timer);
    const auto it = frames.find (index);
    auto *texture = it == frames.end () ? nullptr : it->second.get ();
    gtk_picture_set_paintable (picture,
                               texture ? GDK_PAINTABLE (texture) : nullptr);
    if (!surface)
      return;
    const auto &row = sequence.rows[index];
    g_autofree char *name
        = g_utf8_make_valid (row.filename.c_str (), row.filename.size ());
    gtk_picture_set_alternative_text (picture, name);
    if (!texture && it != frames.end ())
      {
        play (false);
        gtk_label_set_text (message, _ ("photograph unavailable"));
      }
    else
      {
        gtk_label_set_text (message, texture ? "" : _ ("loading photograph"));
        arm ();
      }
    // issue at most one request per tick when navigation events arrive in
    // bursts
    if (!poll)
      poll = g_timeout_add (
          12,
          [] (gpointer data) -> gboolean
            {
              auto *s = static_cast<state *> (data);
              if (s->update ())
                return G_SOURCE_CONTINUE;
              s->poll = 0;
              return G_SOURCE_REMOVE;
            },
          this);
  }

  bool
  update ()
  {
    if (work)
      {
        const auto status = work->render.status ();
        if (status == job_status::accepted || status == job_status::running)
          return true;
        auto ready = std::move (*work);
        work.reset ();
        auto &frame = frames[ready.index];
        try
          {
            const auto result = ready.render.get ();
            const auto &ticket = *result.ticket;
            const auto &row = sequence.rows[ready.index];
            if (ticket.cell == sequence.cell (ready.index)
                && ticket.version.id == row.id
                && ticket.version.head == row.head
                && ticket.version.source == row.source
                && ticket.kind == thumbnail_kind::edited
                && ticket.extent == extent)
              frame.reset (frame_texture (result.frame), g_object_unref);
          }
        catch (const std::exception &)
          {
          } // a failed neighbor becomes visible only when selected
        if (ready.index == index)
          present ();
      }
    for (int offset : { 0, 1, 2, -1, -2 })
      {
        const auto slot = std::int64_t (index) + offset;
        if (slot < 0 || std::size_t (slot) >= sequence.rows.size ()
            || frames.contains (slot))
          continue;
        const auto i = std::size_t (slot);
        auto task = queue.submit (
            [row = browse_page{ sequence.generation, i, { sequence.rows[i] } },
             load = load, size = extent] (std::stop_token stop)
              {
                check_canceled (stop);
                return load (row, size, stop);
              });
        if (!task)
          {
            play (false);
            gtk_label_set_text (message, _ ("slideshow queue closed"));
            return false;
          }
        work.emplace (i, std::move (*task));
        return true;
      }
    return false;
  }
};

slideshow::slideshow (const browse_session &collection, work_queue &queue,
                      thumb_table::loader load, std::function<void ()> leave,
                      int delay)
    : data (std::make_unique<state> (collection, queue, std::move (load),
                                     std::move (leave), delay))
{
}
slideshow::~slideshow () = default;
GtkWidget *
slideshow::widget () const
{
  return data->root;
}
version_id
slideshow::current () const
{
  return data->sequence.rows[data->index].id;
}
bool
slideshow::busy () const
{
  return data->poll != 0;
}
bool
slideshow::playing () const
{
  return data->playing;
}
int
slideshow::delay () const
{
  return data->delay;
}
void
slideshow::play ()
{
  data->play (true);
}
void
slideshow::pause ()
{
  data->play (false);
}
bool
slideshow::step (int delta)
{
  pause ();
  return data->advance (delta);
}

void
slideshow::set_loader (thumb_table::loader load)
{
  data->load = std::move (load);
  data->reset ();
}
}
