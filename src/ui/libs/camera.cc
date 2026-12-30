/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ui/libs/camera.hpp"
#include "ui/gui/import_metadata.hpp"
#include "ui/gui/preferences.hpp"
#include "ui/libs/collect.hpp"
#include "ui/views/darkroom.hpp"
#include "ui/views/print.hpp"
#include "ui/views/tethering.hpp"

#include <algorithm>
#include <glib/gi18n.h>

namespace dt
{
namespace
{
view_instance
_print (desk &d, version_id id, printing::service device,
        std::vector<printing::printer> printers)
{
  if (!d.browse ().position (id))
    throw std::invalid_argument (_ ("photo left the current collection"));
  auto view = std::make_shared<print_view> (
      d.opened ().catalog, d.browse (), d.events (), d.workers (), d.engine (),
      d.output ().device, std::move (device),
      print_view::entry{
          id, std::move (printers),
          [&d] (version_id selected, const bound_target &printer, bool replace)
            { proof_in_darkroom (d, selected, printer, replace); } });
  return { .widget = view->widget (),
           .owner = view,
           .update =
               [&d, v = view.get (), generation = d.browse ().generation (),
                anchor = d.browse ().anchor ()] () mutable
             {
               if (d.browse ().generation () != generation)
                 {
                   generation = d.browse ().generation ();
                   v->refresh ();
                 }
               else if (auto next = d.browse ().anchor ();
                        next && next != anchor)
                 v->select (*next);
               anchor = d.browse ().anchor ();
             },
           .display
           = [&d, v = view.get ()] { v->set_monitor (d.output ().device); },
           .busy = [v = view.get ()] { return v->busy (); },
           .tools = view->tools () };
}

bool
_check_print (desk &d, const printing::service &device, view_spec::enter enter)
{
  if (!device.discover || !device.submit || !printing::pdf_available ())
    {
      d.report (_ ("printing is unavailable in this build"),
                severity::warning);
      return false;
    }
  const auto targets = d.targets ();
  const auto selected = std::ranges::find_if (
      targets.versions,
      [&d] (version_id id) { return d.browse ().position (id).has_value (); });
  if (selected == targets.versions.end ())
    {
      d.report (_ ("no image to open!"), severity::warning);
      return false;
    }
  const auto id = *selected;
  d.jobs ().start (
      _ ("finding printers"),
      [path = d.opened ().catalog, id,
       discover = device.discover] (std::stop_token stop, job_progress &)
        {
          auto db = catalog_store::read_only (path);
          const auto photo = find_version (db, id);
          if (!photo
              || !std::holds_alternative<resolved_source> (
                  resolve_source (db, photo->source)))
            throw std::invalid_argument (_ ("photo is unavailable"));
          check_canceled (stop);
          return discover (stop);
        },
      [&d, id, device, enter = std::move (enter),
       selection = d.browse ().selection (), anchor = d.browse ().anchor ()] (
          std::optional<std::vector<printing::printer>> devices, bool canceled)
        {
          if (canceled || !devices || !d.window ()
              || d.browse ().anchor () != anchor
              || d.browse ().selection () != selection
              || !d.browse ().position (id))
            return job_report{};
          if (devices->empty ())
            return job_report{ _ ("no printers found!"), severity::warning };
          enter (
              [device, id, found = std::move (*devices)] (desk &owner) mutable
                { return _print (owner, id, device, std::move (found)); });
          return job_report{};
        });
  return true;
}

using camera_link = std::weak_ptr<camera_mount>;

std::shared_ptr<camera_mount>
_cameras (desk &d)
{
  auto *service = gtk::attached<camera_link> (d.window ());
  return service ? service->lock () : nullptr;
}

import_options
_capture_defaults (desk &d)
{
  auto options = import_defaults (d.settings ());
  options.base_pattern = d.settings ().get (ingest::base);
  options.subdirectory = d.settings ().get (ingest::folder);
  options.filename = d.settings ().get (ingest::filename);
  options.jobcode = d.settings ().text ("plugins/session", "jobcode");
  return options;
}

bool
_tether (desk &owner, view_spec::enter enter)
{
  auto service = _cameras (owner);
  if (!service || !service->ready ())
    {
      owner.report (_ ("camera with tethering support is not connected or not "
                       "mounted in the import module"),
                    severity::warning);
      return false;
    }
  return enter (
      [service] (desk &d)
        {
          if (!service->ready ())
            throw std::invalid_argument (_ ("camera disconnected"));
          auto view = std::make_shared<tether_view> (
              d.opened ().catalog, d.browse (), d.workers (), d.thumbnails (),
              d.output ().device, _capture_defaults (d), *service,
              [&d] (const camera::arrival &file)
                {
                  auto collection = collections::session (d);
                  auto next = collection->current ();
                  next.rules = { { collection_test{
                      collection_property::film_roll, comparison::equal,
                      file.path.parent_path ().string () } } };
                  collection->apply (std::move (next), file.version);
                });
          return view_instance{
            .widget = view->widget (),
            .owner = view,
            .update =
                [&d, v = view.get (), generation = d.browse ().generation (),
                 anchor = d.browse ().anchor ()] () mutable
              {
                if (d.browse ().generation () != generation
                    || d.browse ().anchor () != anchor)
                  {
                    generation = d.browse ().generation ();
                    anchor = d.browse ().anchor ();
                    v->refresh ();
                  }
              },
            .display = [&d, v = view.get ()]
              { v->set_monitor (d.output ().device, d.thumbnails ()); },
            .busy = [v = view.get ()] { return v->busy (); },
            .tools = view->tools ()
          };
        });
}

void
_review (desk &d)
{
  d.jobs ().start (
      _ ("check previous deliveries"),
      [path = d.opened ().catalog] (std::stop_token stop, job_progress &)
        {
          auto db = catalog_store::read_only (path);
          std::vector<std::string> uncertain;
          for (const auto &receipt : unresolved_handoffs (db))
            {
              check_canceled (stop);
              if (receipt.status == handoff_status::unknown)
                uncertain.push_back (receipt.request.destination + " - "
                                     + receipt.request.key);
            }
          return uncertain;
        },
      [] (std::optional<std::vector<std::string>> list, bool canceled)
        {
          if (canceled || !list || list->empty ())
            return job_report{};
          return job_report{ _ ("delivery outcome unknown - check the "
                                "destination before trying again"),
                             severity::warning, std::move (*list) };
        });
}
}

void
attach_cameras (desk &d, GtkBox *panel)
{
  if (auto service = _cameras (d); service && service->available ())
    service->import_panel (
        panel, [&d] { return _capture_defaults (d); },
        [&d] { d.run ("view/tethering"); });
}

part
handoff_part (printing::service printers, camera::provider cameras)
{
  const auto tools
      = [] (desk &d) { return panel_instance{ d.view_tools () }; };
  return {
    .panels
    = { { .name = "print_settings",
          .label = N_ ("print settings"),
          .views = { "print" },
          .side = panel_side::right,
          .position = 10,
          .build = [] (desk &d)
            { return *gtk::attached<panel_instance> (d.view_tools ()); },
          .expanded = false,
          .resettable = true,
          .help = "module-reference/utility-modules/print/print-settings/" },
        { .name = "camera",
          .label = N_ ("camera settings"),
          .views = { "tethering" },
          .side = panel_side::right,
          .position = 10,
          .build = tools } },
    .views
    = { { "print",
          N_ ("print"),
          40,
          [printers = std::move (printers)] (desk &d, view_spec::enter enter)
            { return _check_print (d, printers, std::move (enter)); },
          { { GDK_KEY_p } },
          false,
          "print/overview/" },
        { "tethering",
          N_ ("tethering"),
          15,
          _tether,
          { { GDK_KEY_t } },
          false,
          "tethering/overview/" } },
    .start = [cameras = std::move (cameras)] (desk &d) -> std::shared_ptr<void>
      {
        _review (d);
        auto service = std::make_shared<camera_mount> (
            d.opened ().catalog, d.events (), d.workers (), d.output ().device,
            cameras,
            [&d] (std::string text) { d.report (text, severity::warning); },
            [&d] (const std::string &code)
              {
                d.settings ().set_text ("plugins/session", "jobcode", code);
              });
        gtk::attach<camera_link> (d.window (), service);
        if (auto *panel = d.panels ().widget ("import"))
          attach_cameras (d, GTK_BOX (panel));
        return service;
      }
  };
}

namespace parts
{
const part handoff
    = handoff_part (printing::cups_service (), camera::gphoto ());
}
}
