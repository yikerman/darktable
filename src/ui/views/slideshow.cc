/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ui/views/slideshow.hpp"
#include "ui/gtk_ffi.hpp"
#include "ui/gui/presenter.hpp"

#include <algorithm>
#include <array>
#include <glib/gi18n.h>
#include <map>
#include <stdexcept>
#include <utility>

namespace dt
{
struct slideshow::state
{
  const browse_page sequence;
  std::size_t index;
  work_queue &queue;
  thumb_table::loader load;
  host callbacks;
  int delay;
  bool playing = false;
  GtkWidget *root;
  GtkPicture *picture;
  GtkLabel *message;
  GdkSurface *surface = nullptr;
  int logical_extent = 0;
  // between frames, so that a burst of events makes one request
  gtk::source next{};
  gtk::source timer{}, hide{};
  gtk::wakeup rendered{ [this] { update (); } };
  gtk::connections links{};
  gtk::connection layout{};
  struct pending
  {
    std::size_t index;
    job<thumbnail_result> render;
  };
  std::optional<pending> work;
  std::map<std::size_t, std::shared_ptr<GdkTexture>> frames;

  state (const browse_session &collection, work_queue &queue,
         thumb_table::loader load, host callbacks, int delay,
         std::function<bool (guint, GdkModifierType)> key = {})
      : sequence (collection.page (0, collection.size ())), index (0),
        queue (queue), load (std::move (load)),
        callbacks (std::move (callbacks)), delay (std::clamp (delay, 1, 60))
  {
    if (sequence.rows.empty ())
      throw std::invalid_argument (
          _ ("there are no images in this collection"));
    const auto &selection = collection.selection ();
    const auto start = selection.size () == 1
                           ? std::optional (*selection.begin ())
                           : collection.anchor ();
    if (const auto at = start ? collection.position (*start) : std::nullopt)
      index = *at;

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
    if (this->callbacks.report)
      gtk_widget_set_valign (label, GTK_ALIGN_CENTER);
    else
      {
        gtk_widget_set_valign (label, GTK_ALIGN_END);
        gtk_widget_set_margin_bottom (label, 20);
      }
    gtk_widget_add_css_class (label, "osd");
    gtk_widget_set_can_target (label, false);
    gtk_overlay_add_overlay (GTK_OVERLAY (root), label);

    links.push_back (gtk::connect (
        root, "map",
        [this]
          {
            surface = gtk_native_get_surface (gtk_widget_get_native (root));
            layout = gtk::connect (surface, "layout",
                                   [this] (GdkSurface *, int width, int height)
                                     {
                                       if (std::max (width, height)
                                           > logical_extent)
                                         reset ();
                                     });
            gtk_widget_grab_focus (root);
            gtk_widget_set_cursor_from_name (root, "none");
            reset ();
          }));
    links.push_back (gtk::connect (root, "unmap", [this] { stop (); }));
    bind_input (root, { .motion =
                            [this] (pointer_sample)
                          {
                            gtk_widget_set_cursor_from_name (root, "default");
                            transient ();
                          },
                        .key = std::move (key),
                        .any_press =
                            [this] (pointer_sample point, int)
                          {
                            if (point.button == GDK_BUTTON_PRIMARY)
                              advance (1);
                            else if (point.button == GDK_BUTTON_SECONDARY)
                              advance (-1);
                            else
                              return false;
                            return true;
                          } });
  }

  ~state ()
  {
    links.clear ();
    unbind_input (root);
    stop ();
    g_object_unref (root);
  }

  void
  stop ()
  {
    playing = false;
    hide = {};
    layout = {};
    surface = nullptr;
    reset ();
  }

  void
  cancel ()
  {
    next = {};
    if (work)
      work->render.cancel ();
    work.reset ();
  }

  void
  reset ()
  {
    cancel ();
    frames.clear ();
    logical_extent = surface ? std::max (gdk_surface_get_width (surface),
                                         gdk_surface_get_height (surface))
                             : 0;
    present ();
  }

  void
  transient ()
  {
    hide = gtk::after (1000,
                       [this]
                         {
                           gtk_widget_set_cursor_from_name (root, "none");
                           if (gtk_picture_get_paintable (picture))
                             gtk_label_set_text (message, "");
                         });
  }

  void
  notify (const char *text)
  {
    if (callbacks.report)
      return callbacks.report (text);
    gtk_label_set_text (message, text);
    transient ();
  }

  void
  adjust (int delta)
  {
    delay = std::clamp (delay + delta, 1, 60);
    g_autofree char *text = g_strdup_printf (
        ngettext ("slideshow delay set to %d second",
                  "slideshow delay set to %d seconds", delay),
        delay);
    notify (text);
    arm ();
  }

  void
  arm ()
  {
    timer = {};
    // the visible image gets its entire interval even when decoding is slow
    if (!playing || !gtk_picture_get_paintable (picture))
      return;
    timer = gtk::after (delay * 1000, [this] { advance (1); });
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
        timer = {};
        notify (_ ("slideshow paused"));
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
        playing = false;
        timer = {};
        notify (_ ("end of images"));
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
    timer = {};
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
    if (!next)
      next = gtk::idle ([this] { update (); });
  }

  void
  update ()
  {
    if (!surface)
      return;
    if (auto ready = take_finished (work, &pending::render))
      {
        auto &frame = frames[ready->index];
        try
          {
            const auto result = ready->render.get ();
            const auto &ticket = *result.ticket;
            const auto &row = sequence.rows[ready->index];
            if (ticket.cell == sequence.cell (ready->index)
                && ticket.version.id == row.id
                && ticket.version.head == row.head
                && ticket.version.source == row.source
                && ticket.kind == thumbnail_kind::edited
                && ticket.extent >= logical_extent)
              frame.reset (frame_texture (result.frame), g_object_unref);
          }
        catch (const std::exception &)
          {
          } // a failed neighbor becomes visible only when selected
        if (ready->index == index)
          present ();
      }
    if (work)
      return;
    for (int offset : { 0, 1, 2, -1, -2 })
      {
        const auto slot = std::int64_t (index) + offset;
        if (slot < 0 || std::size_t (slot) >= sequence.rows.size ()
            || frames.contains (slot))
          continue;
        const auto i = std::size_t (slot);
        auto task = queue.submit (
            [row = browse_page{ sequence.generation, i, { sequence.rows[i] } },
             load = load, size = logical_extent] (std::stop_token stop)
              {
                check_canceled (stop);
                return load (row, size, stop);
              },
            rendered.remote ());
        if (!task)
          {
            play (false);
            gtk_label_set_text (message, _ ("slideshow queue closed"));
            return;
          }
        work.emplace (i, std::move (*task));
        return;
      }
  }
};

std::span<const slideshow::command>
slideshow::commands ()
{
  static const std::array entries{
    command{ "slideshow/start_stop",
             N_ ("start and stop"),
             [] (slideshow &v) { v.data->play (!v.playing ()); },
             { { GDK_KEY_space } } },
    command{ "slideshow/exit",
             N_ ("exit slideshow"),
             [] (slideshow &v)
               {
                 auto exit = v.data->callbacks.leave;
                 v.data->stop ();
                 exit ();
               },
             { { GDK_KEY_Escape } } },
    command{ "slideshow/slow_down",
             N_ ("slow down"),
             [] (slideshow &v) { v.data->adjust (1); },
             { { GDK_KEY_Up }, { GDK_KEY_KP_Add }, { GDK_KEY_plus } } },
    command{
        "slideshow/speed_up",
        N_ ("speed up"),
        [] (slideshow &v) { v.data->adjust (-1); },
        { { GDK_KEY_Down }, { GDK_KEY_KP_Subtract }, { GDK_KEY_minus } } },
    command{ "slideshow/forward",
             N_ ("step forward"),
             [] (slideshow &v) { v.step (1); },
             { { GDK_KEY_Right } } },
    command{ "slideshow/back",
             N_ ("step back"),
             [] (slideshow &v) { v.step (-1); },
             { { GDK_KEY_Left } } }
  };
  return entries;
}

static bool
_standalone_key (slideshow &show, accelerator input)
{
  for (const auto &entry : slideshow::commands ())
    if (std::ranges::contains (entry.keys, input))
      {
        entry.run (show);
        return true;
      }
  return false;
}

slideshow::slideshow (const browse_session &collection, work_queue &queue,
                      thumb_table::loader load, std::function<void ()> leave,
                      int delay)
    : data (std::make_unique<state> (
          collection, queue, std::move (load), host{ std::move (leave), {} },
          delay, [this] (guint key, GdkModifierType mods)
            { return _standalone_key (*this, { key, mods }); }))
{
}

slideshow::slideshow (const browse_session &collection, work_queue &queue,
                      thumb_table::loader load, host callbacks, int delay)
    : data (std::make_unique<state> (collection, queue, std::move (load),
                                     std::move (callbacks), delay))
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
  return data->next || data->work;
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
