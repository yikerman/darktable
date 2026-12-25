/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ui/gui/desktop/transfer.h"

#include <algorithm>
#include <memory>
#include <set>
#include <utility>

namespace dt
{
namespace
{
// catalog-local IDs have no wire representation. other processes can
// exchange files over the standard GDK file-list formats.
static GType
_local_type ()
{
  static const GType type = g_boxed_type_register_static (
      "DtTransferPayload",
      [] (gpointer p) -> gpointer
        {
          return new transfer_payload (*static_cast<transfer_payload *> (p));
        },
      [] (gpointer p) { delete static_cast<transfer_payload *> (p); });
  return type;
}

static bool
_valid (const transfer_payload &payload)
{
  if (const auto *v = std::get_if<version_transfer> (&payload))
    {
      if (!v->session.value || v->versions.empty ())
        return false;
      std::set<version_id> seen;
      for (auto id : v->versions)
        if (id.value <= 0 || !seen.insert (id).second)
          return false;
      return true;
    }
  if (const auto *m = std::get_if<mask_transfer> (&payload))
    return m->session.value && m->instance.value > 0 && m->mask.value > 0;
  const auto &files = std::get<local_files> (payload);
  return !files.empty ()
         && std::ranges::all_of (files,
                                 [] (const auto &path)
                                   {
                                     return path.is_absolute ()
                                            && path.native ().find ('\0')
                                                   == std::string::npos;
                                   });
}

static GdkContentProvider *
_provider (const transfer_payload &payload)
{
  if (!_valid (payload))
    return nullptr;
  const auto *paths = std::get_if<local_files> (&payload);
  if (!paths)
    return gdk_content_provider_new_typed (_local_type (), &payload);
  std::vector<GFile *> files;
  files.reserve (paths->size ());
  for (const auto &path : *paths)
    files.push_back (g_file_new_for_path (path.c_str ()));
  auto *list = gdk_file_list_new_from_array (files.data (), files.size ());
  for (auto *file : files)
    g_object_unref (file);
  auto *provider = gdk_content_provider_new_typed (GDK_TYPE_FILE_LIST, list);
  g_boxed_free (GDK_TYPE_FILE_LIST, list);
  return provider;
}

static std::optional<transfer_payload>
_payload (const GValue *value)
{
  if (!value)
    return {};
  if (G_VALUE_HOLDS (value, _local_type ()))
    return *static_cast<const transfer_payload *> (g_value_get_boxed (value));
  if (!G_VALUE_HOLDS (value, GDK_TYPE_FILE_LIST))
    return {};
  auto *list = static_cast<GdkFileList *> (g_value_get_boxed (value));
  if (!list)
    return {};
  std::unique_ptr<GSList, decltype (&g_slist_free)> files (
      gdk_file_list_get_files (list), g_slist_free);
  local_files paths;
  for (auto *item = files.get (); item; item = item->next)
    {
      const auto *path = g_file_peek_path (G_FILE (item->data));
      if (!path)
        return {};
      paths.emplace_back (path);
    }
  return paths;
}

constexpr char key[] = "dt-transfer";

struct binding
{
  transfer_receiver receive;
  drag_provider provide;
  GtkDragSource *source = nullptr;
  GtkDropTargetAsync *target = nullptr;
  gulong unmap = 0;
  GCancellable *pending = nullptr;

  void
  cancel ()
  {
    if (auto *stop = std::exchange (pending, nullptr))
      g_cancellable_cancel (stop);
  }

  ~binding () { cancel (); }
};

using owner = std::shared_ptr<binding>;

static owner
_binding (GtkWidget *widget)
{
  auto *slot
      = static_cast<owner *> (g_object_get_data (G_OBJECT (widget), key));
  return slot ? *slot : nullptr;
}

struct incoming
{
  std::weak_ptr<binding> receiver;
  std::optional<drop_point> point;
  GCancellable *token = g_cancellable_new ();
  ~incoming () { g_object_unref (token); }
};

static void
_read (GObject *source, GAsyncResult *result, gpointer data)
{
  std::unique_ptr<incoming> read (static_cast<incoming *> (data));
  auto *drop = GDK_IS_DROP (source) ? GDK_DROP (source) : nullptr;
  const auto *value = drop ? gdk_drop_read_value_finish (drop, result, nullptr)
                           : gdk_clipboard_read_value_finish (
                                 GDK_CLIPBOARD (source), result, nullptr);
  bool accepted = false;
  if (auto state = read->receiver.lock ();
      state && state->pending == read->token)
    {
      state->pending = nullptr;
      if (auto payload = _payload (value); payload && _valid (*payload))
        accepted = state->receive (std::move (*payload), read->point);
    }
  if (drop)
    gdk_drop_finish (drop, accepted ? GDK_ACTION_COPY : GdkDragAction{});
}

static bool
_request (const owner &state, GdkClipboard *clipboard, GdkDrop *drop,
          std::optional<drop_point> point)
{
  state->cancel ();
  auto *formats = drop ? gdk_drop_get_formats (drop)
                       : gdk_clipboard_get_formats (clipboard);
  GType type;
  if (gdk_content_formats_contain_gtype (formats, _local_type ()))
    type = _local_type ();
  else if (gdk_content_formats_contain_gtype (formats, GDK_TYPE_FILE_LIST)
           || gdk_content_formats_contain_mime_type (formats, "text/uri-list"))
    type = GDK_TYPE_FILE_LIST;
  else
    return false;

  auto *read = new incoming{ state, point };
  state->pending = read->token;
  if (drop)
    gdk_drop_read_value_async (drop, type, G_PRIORITY_DEFAULT, read->token,
                               _read, read);
  else
    gdk_clipboard_read_value_async (clipboard, type, G_PRIORITY_DEFAULT,
                                    read->token, _read, read);
  return true;
}

static GdkContentProvider *
_prepare (GtkDragSource *, double, double, GtkWidget *widget)
{
  const auto state = _binding (widget);
  auto content = state->provide ();
  return content ? _provider (*content) : nullptr;
}

static gboolean
_drop (GtkDropTargetAsync *, GdkDrop *drop, double x, double y,
       GtkWidget *widget)
{
  return _request (_binding (widget), nullptr, drop, drop_point{ x, y });
}

static bool
_publish (GtkWidget *source, GdkContentProvider *content)
{
  if (!content)
    return false;
  const bool result
      = gdk_clipboard_set_content (gtk_widget_get_clipboard (source), content);
  g_object_unref (content);
  return result;
}
}

void
cancel_transfer (GtkWidget *widget)
{
  if (auto state = _binding (widget))
    state->cancel ();
}

void
unbind_transfer (GtkWidget *widget)
{
  std::unique_ptr<owner> slot (
      static_cast<owner *> (g_object_steal_data (G_OBJECT (widget), key)));
  if (!slot)
    return;
  auto &state = **slot;
  state.cancel ();
  g_signal_handler_disconnect (widget, state.unmap);
  for (auto *controller : { GTK_EVENT_CONTROLLER (state.source),
                            GTK_EVENT_CONTROLLER (state.target) })
    if (controller)
      {
        g_signal_handlers_disconnect_by_data (controller, widget);
        gtk_widget_remove_controller (widget, controller);
      }
}

void
bind_transfer (GtkWidget *widget, transfer_receiver receive,
               drag_provider provide)
{
  unbind_transfer (widget);
  auto state = std::make_shared<binding> ();
  state->receive = std::move (receive);
  state->provide = std::move (provide);
  g_object_set_data_full (G_OBJECT (widget), key, new owner (state),
                          [] (gpointer data)
                            { delete static_cast<owner *> (data); });
  state->unmap = g_signal_connect (
      widget, "unmap",
      G_CALLBACK (+[] (GtkWidget *w, gpointer) { cancel_transfer (w); }),
      nullptr);
  if (state->receive)
    {
      auto *formats = gdk_content_formats_builder_new ();
      gdk_content_formats_builder_add_gtype (formats, _local_type ());
      gdk_content_formats_builder_add_gtype (formats, GDK_TYPE_FILE_LIST);
      gdk_content_formats_builder_add_mime_type (formats, "text/uri-list");
      state->target = gtk_drop_target_async_new (
          gdk_content_formats_builder_free_to_formats (formats),
          GDK_ACTION_COPY);
      g_signal_connect_object (state->target, "drop", G_CALLBACK (_drop),
                               widget, G_CONNECT_DEFAULT);
      gtk_widget_add_controller (widget, GTK_EVENT_CONTROLLER (state->target));
    }
  if (state->provide)
    {
      state->source = gtk_drag_source_new ();
      gtk_drag_source_set_actions (state->source, GDK_ACTION_COPY);
      g_signal_connect_object (state->source, "prepare", G_CALLBACK (_prepare),
                               widget, G_CONNECT_DEFAULT);
      gtk_widget_add_controller (widget, GTK_EVENT_CONTROLLER (state->source));
    }
}

bool
paste_transfer (GtkWidget *widget)
{
  const auto state = _binding (widget);
  return state && state->receive && gtk_widget_get_mapped (widget)
         && _request (state, gtk_widget_get_clipboard (widget), nullptr, {});
}

bool
copy_transfer (GtkWidget *source, const transfer_payload &payload)
{
  return _publish (source, _provider (payload));
}

bool
copy_export (GtkWidget *source, const local_files &files,
             std::string_view mime, std::span<const std::uint8_t> encoded)
{
  if (mime.empty () && encoded.empty ())
    return copy_transfer (source, files);
  const auto valid = [] (char c)
    { return g_ascii_isalnum (c) || c == '+' || c == '-' || c == '.'; };
  if (files.size () != 1 || encoded.empty () || !mime.starts_with ("image/")
      || mime.size () == 6 || !std::ranges::all_of (mime.substr (6), valid))
    return false;
  auto *list = _provider (files);
  if (!list)
    return false;
  auto *bytes = g_bytes_new (encoded.data (), encoded.size ());
  GdkContentProvider *providers[]{ gdk_content_provider_new_for_bytes (
                                       std::string (mime).c_str (), bytes),
                                   list };
  g_bytes_unref (bytes);
  return _publish (source, gdk_content_provider_new_union (providers, 2));
}
}
