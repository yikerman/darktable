/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ui/gui/desktop/transfer.h"
#include "ui/gui/workspace.hpp"

#include <cstring>

using namespace dt;

static void
_wait (int ms = 35)
{
  bool ready = false;
  g_timeout_add (
      ms,
      [] (gpointer value) -> gboolean
        {
          *static_cast<bool *> (value) = true;
          return G_SOURCE_REMOVE;
        },
      &ready);
  while (!ready)
    g_main_context_iteration (nullptr, true);
}

static void
_send (const std::string &sequence)
{
  const auto command
      = "xdotool search --onlyvisible --name ^dt-transfer$ " + sequence;
  int status;
  if (!g_spawn_command_line_sync (command.c_str (), nullptr, nullptr, &status,
                                  nullptr)
      || status)
    g_error ("could not send %s", sequence.c_str ());
  _wait ();
}

static void
_drag (GtkWidget *source, GtkWidget *target)
{
  const auto move = [] (GtkWidget *widget, int offset = 0)
    {
      graphene_rect_t r;
      if (!gtk_widget_compute_bounds (
              widget, GTK_WIDGET (gtk_widget_get_root (widget)), &r))
        g_error ("could not map widget coordinates");
      const int scale = gtk_widget_get_scale_factor (widget);
      const int x = scale * (r.origin.x + r.size.width / 2 + offset);
      const int y = scale * (r.origin.y + r.size.height / 2);
      return "mousemove --window %1 " + std::to_string (x) + " "
             + std::to_string (y);
    };
  _send (move (source) + " mousedown 1");
  _send (move (source, 30));
  _wait (180);
  _send (move (target, -12));
  _send (move (target, -6));
  _send (move (target));
  _wait (110);
  _send ("mouseup 1");
  _wait ();
}

struct image_read
{
  bool done = false;
  std::array<std::uint8_t, 4> bytes{};
};

static void
_image (GObject *clipboard, GAsyncResult *result, gpointer data)
{
  const char *mime = nullptr;
  auto *stream = gdk_clipboard_read_finish (GDK_CLIPBOARD (clipboard), result,
                                            &mime, nullptr);
  if (!stream || std::strcmp (mime, "image/tiff"))
    g_error ("no encoded TIFF data");
  auto *image = static_cast<image_read *> (data);
  g_input_stream_read_all_async (
      stream, image->bytes.data (), image->bytes.size (), G_PRIORITY_DEFAULT,
      nullptr,
      [] (GObject *input, GAsyncResult *read, gpointer owner)
        {
          auto *image = static_cast<image_read *> (owner);
          gsize length;
          if (!g_input_stream_read_all_finish (G_INPUT_STREAM (input), read,
                                               &length, nullptr)
              || length != image->bytes.size ())
            g_error ("could not read clipboard image");
          image->done = true;
        },
      image);
  g_object_unref (stream);
}

int
main ()
{
  auto *app = gtk_application_new ("org.darktable.test.transfer",
                                   G_APPLICATION_NON_UNIQUE);
  if (!g_application_register (G_APPLICATION (app), nullptr, nullptr))
    return 1;
  auto *window = open_window (app, "dt-transfer");
  gtk_window_set_decorated (window, false);
  gtk_window_set_default_size (window, 420, 180);
  auto *box = GTK_BOX (gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 0));
  auto *source = gtk_label_new ("source"), *target = gtk_label_new ("target");
  gtk_box_set_homogeneous (box, true);
  gtk_box_append (box, source);
  gtk_box_append (box, target);
  gtk_window_set_child (window, GTK_WIDGET (box));
  gtk_window_present (window);
  gtk_test_widget_wait_for_draw (target);
  _send ("windowfocus --sync");

  const version_transfer selection{ session_id{ 6 },
                                    { version_id{ 9 }, version_id{ 12 } } };
  transfer_payload offered = selection;
  int prepared = 0;
  bind_transfer (source, {},
                 [&] () -> std::optional<transfer_payload>
                   {
                     ++prepared;
                     return offered;
                   });
  std::vector<transfer_payload> received;
  std::vector<int> destinations;
  int drops = 0;
  auto listen = [&] (int id)
    {
      bind_transfer (
          target,
          [&, id] (transfer_payload payload, std::optional<drop_point> point)
            {
              if (point)
                {
                  if (point->x <= 0
                      || point->x >= gtk_widget_get_width (target)
                      || point->y <= 0)
                    g_error ("invalid drop position");
                  ++drops;
                }
              destinations.push_back (id);
              received.push_back (std::move (payload));
              return true;
            });
    };
  listen (1);
  _drag (source, target);
  if (prepared != 1 || drops != 1 || received.size () != 1
      || received.front () != offered)
    return 2;
  // cancel between accepting GTK's drop and receiving its asynchronous data
  bool canceled = false;
  struct cancel_probe
  {
    GtkWidget *widget;
    bool &canceled;
  } probe{ target, canceled };
  g_signal_add_emission_hook (
      g_signal_lookup ("drop", GTK_TYPE_DROP_TARGET_ASYNC), 0,
      [] (GSignalInvocationHint *, guint, const GValue *,
          gpointer data) -> gboolean
        {
          g_idle_add_full (
              G_PRIORITY_HIGH,
              [] (gpointer owner) -> gboolean
                {
                  auto *probe = static_cast<cancel_probe *> (owner);
                  cancel_transfer (probe->widget);
                  probe->canceled = true;
                  return G_SOURCE_REMOVE;
                },
              data, nullptr);
          return false;
        },
      &probe, nullptr);
  _drag (source, target);
  if (!canceled || prepared != 2 || drops != 1 || received.size () != 1)
    return 3;

  if (!copy_transfer (source, offered) || !paste_transfer (target))
    return 4;
  offered = mask_transfer{ session_id{ 6 }, instance_id{ 1 }, mask_id{ 2 } };
  listen (2);
  _wait ();
  if (received.size () != 1)
    return 5;

  if (!paste_transfer (target))
    return 6;
  cancel_transfer (target);
  _wait ();
  if (received.size () != 1)
    return 7;
  if (!paste_transfer (target) || !paste_transfer (target))
    return 8;
  _wait ();
  if (received.size () != 2 || destinations.back () != 2
      || received.back () != transfer_payload (selection))
    return 9;
  if (!copy_transfer (source, offered) || !paste_transfer (target))
    return 10;
  _wait ();
  if (received.size () != 3 || received.back () != offered)
    return 11;

  if (copy_transfer (source, local_files{ "relative/path" })
      || copy_transfer (source, version_transfer{ { 1 }, { { 2 }, { 2 } } })
      || copy_transfer (source, mask_transfer{ { 0 }, { 9 }, { 2 } }))
    return 12;
  auto *clipboard = gtk_widget_get_clipboard (target);
  auto *remote = g_file_new_for_uri ("https://example.invalid/nonlocal");
  auto *list = gdk_file_list_new_from_array (&remote, 1);
  gdk_clipboard_set (clipboard, GDK_TYPE_FILE_LIST, list);
  g_boxed_free (GDK_TYPE_FILE_LIST, list);
  g_object_unref (remote);
  if (!paste_transfer (target))
    return 13;
  _wait ();
  if (received.size () != 3)
    return 14;
  gdk_clipboard_set_text (clipboard, "9 12");
  if (paste_transfer (target))
    return 15;

  const local_files files{ "/tmp/test photo.tif" };
  image_read encoded;
  const std::array<std::uint8_t, 4> header{ 'I', 'I', 42, 0 };
  auto borrowed = header;
  if (!copy_export (source, files, "image/tiff", borrowed)
      || !paste_transfer (target))
    return 16;
  borrowed.fill (0);
  const char *mime[]{ "image/tiff", nullptr };
  gdk_clipboard_read_async (clipboard, mime, G_PRIORITY_DEFAULT, nullptr,
                            _image, &encoded);
  gtk_box_remove (box, source);
  while (!encoded.done)
    g_main_context_iteration (nullptr, true);
  _wait ();
  if (received.size () != 4 || received.back () != transfer_payload (files)
      || encoded.bytes != header)
    return 17;

  if (!paste_transfer (target))
    return 18;
  gtk_widget_set_visible (target, false);
  _wait ();
  if (received.size () != 4 || paste_transfer (target))
    return 19;
  gtk_widget_set_visible (target, true);
  if (!paste_transfer (target))
    return 20;
  gtk_window_destroy (window);
  _wait ();
  if (received.size () != 4)
    return 21;
  g_object_unref (app);
}
