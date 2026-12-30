/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "session/camera_control.hpp"

#ifdef DT_CAMERA
#include <gphoto2/gphoto2-camera.h>
#include <gphoto2/gphoto2-context.h>

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <map>
#include <string_view>
#endif

namespace dt::camera
{
#ifdef DT_CAMERA
namespace
{
bool
_lost (int result)
{
  return result == GP_ERROR_IO || result == GP_ERROR_IO_READ
         || result == GP_ERROR_IO_WRITE || result == GP_ERROR_IO_USB_FIND
         || result == GP_ERROR_UNKNOWN_PORT || result == GP_ERROR_IO_USB_CLAIM;
}

int
_check (int result)
{
  if (result >= GP_OK)
    return result;
  if (result == GP_ERROR_CANCEL)
    throw job_canceled{};
  if (_lost (result))
    throw disconnected (gp_result_as_string (result));
  throw std::runtime_error (gp_result_as_string (result));
}

class context
{
  std::stop_token stop;
  std::unique_ptr<GPContext, decltype (&gp_context_unref)> ptr{
    gp_context_new (), gp_context_unref
  };

public:
  explicit context (std::stop_token stop) : stop (stop)
  {
    check_canceled (stop);
    if (!ptr)
      throw std::bad_alloc ();
    gp_context_set_cancel_func (
        ptr.get (),
        [] (GPContext *, void *data)
          {
            return static_cast<context *> (data)->stop.stop_requested ()
                       ? GP_CONTEXT_FEEDBACK_CANCEL
                       : GP_CONTEXT_FEEDBACK_OK;
          },
        this);
  }

  operator GPContext *() const { return ptr.get (); }
};

template <typename T, auto create, auto release>
auto
_make ()
{
  T *p = nullptr;
  _check (create (&p));
  return std::unique_ptr<T, decltype (release)> (p, release);
}

auto
_list ()
{
  return _make<CameraList, gp_list_new, gp_list_free> ();
}

std::string
_name (CameraList *list, int index)
{
  const char *s = nullptr;
  _check (gp_list_get_name (list, index, &s));
  return s;
}

std::vector<address>
_detect (std::stop_token stop)
{
  context ctx (stop);
  auto list = _list ();
  const int count = _check (gp_camera_autodetect (list.get (), ctx));
  std::vector<address> devices;
  for (int i = 0; i < count; ++i)
    {
      const char *port;
      _check (gp_list_get_value (list.get (), i, &port));
      devices.push_back ({ _name (list.get (), i), port });
    }
  return devices;
}

template <typename T>
T
_read (CameraWidget *w)
{
  T result{};
  _check (gp_widget_get_value (w, &result));
  return result;
}

void
_collect (CameraWidget *w, std::vector<property> &out)
{
  CameraWidgetType type{};
  _check (gp_widget_get_type (w, &type));
  if (type == GP_WIDGET_WINDOW || type == GP_WIDGET_SECTION)
    {
      const auto count = _check (gp_widget_count_children (w));
      for (int i = 0; i < count; ++i)
        {
          CameraWidget *child;
          _check (gp_widget_get_child (w, i, &child));
          _collect (child, out);
        }
      return;
    }
  const char *key, *label;
  _check (gp_widget_get_name (w, &key));
  _check (gp_widget_get_label (w, &label));
  int locked;
  _check (gp_widget_get_readonly (w, &locked));
  if (!key || !*key
      || std::ranges::find (out, key, &property::key) != out.end ())
    return;
  property p{ key, label && *label ? label : key, {}, !locked };
  switch (type)
    {
    case GP_WIDGET_RADIO:
    case GP_WIDGET_MENU:
      {
        const int n = _check (gp_widget_count_choices (w));
        for (int j = 0; j < n; ++j)
          {
            const char *choice;
            _check (gp_widget_get_choice (w, j, &choice));
            p.choices.emplace_back (choice);
          }
        if (!n)
          p.writable = false;
        [[fallthrough]];
      }
    case GP_WIDGET_TEXT:
      {
        const auto *s = _read<const char *> (w);
        p.current = std::string (s ? s : "");
        break;
      }
    case GP_WIDGET_TOGGLE:
      p.current = bool (_read<int> (w));
      break;
    case GP_WIDGET_DATE:
      p.current = _read<int> (w);
      break;
    case GP_WIDGET_RANGE:
      p.current = _read<float> (w);
      _check (gp_widget_get_range (w, &p.minimum, &p.maximum, &p.step));
      if (!(p.maximum > p.minimum && p.step > 0))
        p.writable = false;
      break;
    default:
      return;
    }
  out.push_back (std::move (p));
}

pinned_source
_file (const auto &read)
{
  auto file = _make<CameraFile, gp_file_new, gp_file_unref> ();
  _check (read (file.get ()));
  const char *data;
  unsigned long n;
  _check (gp_file_get_data_and_size (file.get (), &data, &n));
  if (!n)
    throw std::runtime_error ("empty camera file");
  return pinned_source ({ reinterpret_cast<const std::uint8_t *> (data), n });
}

class gphoto_device final : public device
{
  CameraAbilities abilities{};
  bool listen_events = true;

  using clock = std::chrono::steady_clock;
  struct timer
  {
    CameraTimeoutFunc callback;
    std::chrono::seconds interval;
    clock::time_point due;
  };
  std::map<unsigned, timer> timers;
  unsigned sequence = 0;
  std::unique_ptr<Camera, decltype (&gp_camera_unref)> camera{
    _make<Camera, gp_camera_new, gp_camera_unref> ()
  };

  auto
  config (GPContext *ctx)
  {
    CameraWidget *root;
    _check (gp_camera_get_config (camera.get (), &root, ctx));
    return std::unique_ptr<CameraWidget, decltype (&gp_widget_free)> (
        root, gp_widget_free);
  }

public:
  gphoto_device (const address &where, std::stop_token stop)
  {
    context ctx (stop);
    auto drivers = _make<CameraAbilitiesList, gp_abilities_list_new,
                         gp_abilities_list_free> ();
    _check (gp_abilities_list_load (drivers.get (), ctx));
    const int model = _check (
        gp_abilities_list_lookup_model (drivers.get (), where.model.c_str ()));
    _check (
        gp_abilities_list_get_abilities (drivers.get (), model, &abilities));
    _check (gp_camera_set_abilities (camera.get (), abilities));
    auto ports = _make<GPPortInfoList, gp_port_info_list_new,
                       gp_port_info_list_free> ();
    _check (gp_port_info_list_load (ports.get ()));
    GPPortInfo port;
    const int index = _check (
        gp_port_info_list_lookup_path (ports.get (), where.port.c_str ()));
    _check (gp_port_info_list_get_info (ports.get (), index, &port));
    _check (gp_camera_set_port_info (camera.get (), port));
    // driver timeouts share the same serialized owner as capture and downloads
    gp_camera_set_timeout_funcs (
        camera.get (),
        [] (Camera *, unsigned seconds, CameraTimeoutFunc callback,
            void *data) -> unsigned
          {
            auto &self = *static_cast<gphoto_device *> (data);
            const auto interval = std::chrono::seconds (seconds);
            try
              {
                self.timers.emplace (
                    ++self.sequence,
                    timer{ callback, interval, clock::now () + interval });
              }
            catch (...)
              {
                return 0;
              }
            return self.sequence;
          },
        [] (Camera *, unsigned id, void *data)
          { static_cast<gphoto_device *> (data)->timers.erase (id); }, this);
    _check (gp_camera_init (camera.get (), ctx));
  }

  ~gphoto_device () override { gp_camera_exit (camera.get (), nullptr); }

  capabilities
  supports () const override
  {
    return { bool (abilities.operations & GP_OPERATION_CAPTURE_IMAGE),
             bool (abilities.operations & GP_OPERATION_CAPTURE_PREVIEW) };
  }

  std::vector<property>
  settings (std::stop_token stop) override
  {
    std::vector<property> out;
    if (abilities.operations & GP_OPERATION_CONFIG)
      {
        context ctx (stop);
        auto root = config (ctx);
        _collect (root.get (), out);
      }
    return out;
  }

  void
  set (const std::string &key, const value &next,
       std::stop_token stop) override
  {
    context ctx (stop);
    auto root = config (ctx);
    CameraWidget *w;
    _check (gp_widget_get_child_by_name (root.get (), key.c_str (), &w));
    CameraWidgetType type;
    int locked;
    _check (gp_widget_get_type (w, &type));
    _check (gp_widget_get_readonly (w, &locked));
    if (locked)
      throw std::runtime_error ("camera property is read only");
    switch (type)
      {
      case GP_WIDGET_TOGGLE:
      case GP_WIDGET_DATE:
        {
          const int v = type == GP_WIDGET_TOGGLE ? int (std::get<bool> (next))
                                                 : std::get<int> (next);
          _check (gp_widget_set_value (w, &v));
          break;
        }
      case GP_WIDGET_RANGE:
        _check (gp_widget_set_value (w, &std::get<float> (next)));
        break;
      case GP_WIDGET_RADIO:
      case GP_WIDGET_MENU:
      case GP_WIDGET_TEXT:
        _check (
            gp_widget_set_value (w, std::get<std::string> (next).c_str ()));
        break;
      default:
        throw std::runtime_error ("unsupported camera property");
      }
    _check (gp_camera_set_config (camera.get (), root.get (), ctx));
  }

  object
  capture (std::stop_token stop) override
  {
    context ctx (stop);
    CameraFilePath path{};
    _check (gp_camera_capture (camera.get (), GP_CAPTURE_IMAGE, &path, ctx));
    return { path.folder, path.name };
  }

  void
  keep_alive (std::stop_token stop) override
  {
    const auto now = clock::now ();
    std::vector<unsigned> due;
    for (auto &[id, t] : timers)
      if (now >= t.due)
        due.push_back (id);
    for (auto id : due)
      if (auto it = timers.find (id); it != timers.end ())
        {
          context ctx (stop);
          it->second.due = now + it->second.interval;
          _check (it->second.callback (camera.get (), ctx));
        }
  }

  event
  listen (std::stop_token stop) override
  {
    keep_alive (stop);
    if (!listen_events)
      return {};
    context ctx (stop);
    CameraEventType type;
    void *raw = nullptr;
    const int status
        = gp_camera_wait_for_event (camera.get (), 5, &type, &raw, ctx);
    std::unique_ptr<void, decltype (&std::free)> owner (raw, std::free);
    if (status == GP_ERROR_NOT_SUPPORTED)
      listen_events = false;
    if (!listen_events || status == GP_ERROR_TIMEOUT
        || status == GP_ERROR_CAMERA_BUSY)
      return {};
    _check (status);
    if (type == GP_EVENT_FILE_ADDED && raw)
      {
        const auto *path = static_cast<const CameraFilePath *> (raw);
        return object{ path->folder, path->name };
      }
    if (type == GP_EVENT_UNKNOWN && raw
        && std::string_view (static_cast<const char *> (raw))
                   .find ("PTP Property")
               != std::string_view::npos)
      return settings_changed{};
    return {};
  }

  std::vector<card_file>
  files (std::stop_token stop) override
  {
    context ctx (stop);
    std::vector<card_file> results;
    std::vector<std::string> pending{ "/" };
    while (!pending.empty ())
      {
        check_canceled (stop);
        const auto path = std::move (pending.back ());
        pending.pop_back ();
        auto entries = _list ();
        _check (gp_camera_folder_list_files (camera.get (), path.c_str (),
                                             entries.get (), ctx));
        const auto files = _check (gp_list_count (entries.get ()));
        for (int i = 0; i < files; ++i)
          {
            check_canceled (stop);
            auto &file = results.emplace_back (
                object{ path, _name (entries.get (), i) });
            CameraFileInfo info{};
            const auto result = gp_camera_file_get_info (
                camera.get (), path.c_str (), file.remote.name.c_str (), &info,
                ctx);
            if (result == GP_ERROR_CANCEL || _lost (result))
              _check (result);
            if (result >= GP_OK && (info.file.fields & GP_FILE_INFO_MTIME)
                && info.file.mtime)
              file.modified = info.file.mtime;
          }
        auto children = _list ();
        _check (gp_camera_folder_list_folders (camera.get (), path.c_str (),
                                               children.get (), ctx));
        const auto n = _check (gp_list_count (children.get ()));
        for (int i = 0; i < n; ++i)
          {
            const auto name = _name (children.get (), i);
            if (name.empty () || name == "." || name == ".."
                || name.find ('/') != std::string::npos)
              throw std::runtime_error ("invalid camera folder");
            pending.push_back (path == "/" ? path + name : path + "/" + name);
          }
      }
    std::ranges::sort (results, {}, &card_file::path);
    return results;
  }

  pinned_source
  download (const object &f, bool thumbnail, std::stop_token stop) override
  {
    context ctx (stop);
    return _file (
        [&] (CameraFile *output)
          {
            const auto get = [&] (CameraFileType type)
              {
                check_canceled (stop);
                return gp_camera_file_get (camera.get (), f.folder.c_str (),
                                           f.name.c_str (), type, output, ctx);
              };
            if (thumbnail)
              {
                const int result = get (GP_FILE_TYPE_PREVIEW);
                if (result >= GP_OK || result == GP_ERROR_CANCEL
                    || _lost (result))
                  return result;
                check_canceled (stop);
                CameraFileInfo info{};
                _check (gp_camera_file_get_info (camera.get (),
                                                 f.folder.c_str (),
                                                 f.name.c_str (), &info, ctx));
                // match the small-file fallback in 568e41788a
                // camera_control.c:1649
                if (!(info.file.fields & GP_FILE_INFO_SIZE) || !info.file.size
                    || info.file.size >= 512000)
                  return result;
              }
            return get (GP_FILE_TYPE_NORMAL);
          });
  }

  pinned_source
  preview (std::stop_token stop) override
  {
    context ctx (stop);
    return _file (
        [&] (CameraFile *output)
          { return gp_camera_capture_preview (camera.get (), output, ctx); });
  }
};
}

provider
gphoto ()
{
  return { _detect, [] (const auto &where, auto stop)
             { return std::make_unique<gphoto_device> (where, stop); } };
}
#else
provider
gphoto ()
{
  return {};
}
#endif
}
