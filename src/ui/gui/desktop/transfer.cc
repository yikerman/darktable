/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ui/gui/desktop/transfer.h"
#include "ui/gtk_ffi.hpp"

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
  static const GType type = gtk::boxed<transfer_payload> ("DtTransferPayload");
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
  if (const auto *v = std::get_if<version_transfer> (&payload);
      v && !v->files.empty ())
    {
      auto *files = _provider (v->files);
      if (!files)
        return nullptr;
      std::array providers{
        gdk_content_provider_new_typed (_local_type (), &payload), files
      };
      return gdk_content_provider_new_union (providers.data (),
                                             providers.size ());
    }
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

struct binding
{
  transfer_receiver receive;
  drag_provider provide;
  GtkDragSource *source = nullptr;
  GtkDropTargetAsync *target = nullptr;
  gtk::connections links{};
  gtk::owned<GCancellable> pending{};

  void
  cancel ()
  {
    if (const auto stop = std::move (pending))
      g_cancellable_cancel (stop.get ());
  }

  ~binding () { cancel (); }
};

using owner = std::shared_ptr<binding>;

static owner
_binding (GtkWidget *widget)
{
  auto *slot = gtk::attached<owner> (widget);
  return slot ? *slot : nullptr;
}

// the source of a drop waits for the answer, also if the receiver fails
struct answer
{
  GdkDrop *drop;
  bool accepted = false;

  ~answer ()
  {
    if (drop)
      gdk_drop_finish (drop, accepted ? GDK_ACTION_COPY : GdkDragAction{});
  }
};

static void
_receive (binding *state, const GCancellable *token, const GValue *value,
          std::optional<drop_point> point, answer &reply)
{
  if (!state || state->pending.get () != token)
    return;
  state->pending.reset ();
  if (auto payload = _payload (value); payload && _valid (*payload))
    reply.accepted = state->receive (std::move (*payload), point);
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

  state->pending.reset (g_cancellable_new ());
  auto *stop = state->pending.get ();
  if (drop)
    gtk::async (
        [receiver = std::weak_ptr (state), point,
         token = gtk::hold (stop)] (GdkDrop *from, GAsyncResult *result)
          {
            answer reply{ from };
            _receive (receiver.lock ().get (), token.get (),
                      gdk_drop_read_value_finish (from, result, nullptr),
                      point, reply);
          },
        gdk_drop_read_value_async, drop, type, G_PRIORITY_DEFAULT, stop);
  else
    gtk::async (
        [receiver = std::weak_ptr (state),
         token = gtk::hold (stop)] (GdkClipboard *from, GAsyncResult *result)
          {
            answer reply{ nullptr };
            _receive (receiver.lock ().get (), token.get (),
                      gdk_clipboard_read_value_finish (from, result, nullptr),
                      {}, reply);
          },
        gdk_clipboard_read_value_async, clipboard, type, G_PRIORITY_DEFAULT,
        stop);
  return true;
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
  const auto slot = gtk::detach<owner> (widget);
  if (!slot)
    return;
  auto &state = **slot;
  state.cancel ();
  state.links.clear ();
  for (auto *controller : { GTK_EVENT_CONTROLLER (state.source),
                            GTK_EVENT_CONTROLLER (state.target) })
    if (controller)
      gtk_widget_remove_controller (widget, controller);
}

void
bind_transfer (GtkWidget *widget, transfer_receiver receive,
               drag_provider provide)
{
  unbind_transfer (widget);
  auto state = std::make_shared<binding> ();
  state->receive = std::move (receive);
  state->provide = std::move (provide);
  gtk::attach<owner> (widget, state);
  state->links.push_back (
      gtk::connect (widget, "unmap", [widget] { cancel_transfer (widget); }));
  if (state->receive)
    {
      auto *formats = gdk_content_formats_builder_new ();
      gdk_content_formats_builder_add_gtype (formats, _local_type ());
      gdk_content_formats_builder_add_gtype (formats, GDK_TYPE_FILE_LIST);
      gdk_content_formats_builder_add_mime_type (formats, "text/uri-list");
      state->target = gtk_drop_target_async_new (
          gdk_content_formats_builder_free_to_formats (formats),
          GDK_ACTION_COPY);
      state->links.push_back (gtk::connect (
          state->target, "drop",
          [widget] (GtkDropTargetAsync *, GdkDrop *drop, double x, double y)
            {
              return _request (_binding (widget), nullptr, drop,
                               drop_point{ x, y });
            }));
      gtk_widget_add_controller (widget, GTK_EVENT_CONTROLLER (state->target));
    }
  if (state->provide)
    {
      state->source = gtk_drag_source_new ();
      gtk_drag_source_set_actions (state->source, GDK_ACTION_COPY);
      state->links.push_back (
          gtk::connect (state->source, "prepare",
                        [widget]
                          {
                            const auto held = _binding (widget);
                            const auto content = held->provide ();
                            return gtk::owned<GdkContentProvider> (
                                content ? _provider (*content) : nullptr);
                          }));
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
