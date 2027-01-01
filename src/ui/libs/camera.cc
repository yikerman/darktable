/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ui/libs/camera.hpp"
#include "ui/gui/import_metadata.hpp"
#include "ui/gui/preferences.hpp"
#include "ui/libs/collect.hpp"
#include "ui/libs/scopes.hpp"
#include "ui/views/darkroom.hpp"
#include "ui/views/print.hpp"
#include "ui/views/tethering.hpp"

#include <algorithm>
#include <glib/gi18n.h>
#include <ranges>
#include <utility>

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
          id, std::move (printers), d.settings ().file ().parent_path (),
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

struct tether_panels
{
  std::weak_ptr<tether_view> view;
  std::weak_ptr<scopes> graph;
};

const tether_panels &
_active (desk &d)
{
  return present (gtk::attached<tether_panels> (d.view_tools ()));
}

bool
_tether (desk &owner, view_spec::enter enter)
{
  auto service = _cameras (owner);
  if (!service || !service->ready ())
    {
      owner.report (
          service && service->needs_destination ()
              ? _ ("set a valid capture destination and remount to use "
                   "tethering")
              : _ ("camera with tethering support is not connected or not "
                   "mounted in the import module"),
          severity::warning);
      return false;
    }
  return enter (
      [service] (desk &d)
        {
          if (!service->ready ())
            throw std::invalid_argument (_ ("camera disconnected"));
          auto graph = std::make_shared<scopes> (d.settings (), d.workers ());
          auto view = std::make_shared<tether_view> (
              d.opened ().catalog, d.browse (), d.workers (), d.thumbnails (),
              d.output ().device, _capture_defaults (d), *service,
              tether_view::host{
                  .open_roll =
                      [&d] (const camera::arrival &file)
                    {
                      auto collection = collections::session (d);
                      auto next = collection->current ();
                      next.rules = { { collection_test{
                          collection_property::film_roll, comparison::equal,
                          file.path.parent_path ().string () } } };
                      collection->apply (std::move (next), file.version);
                    },
                  .lost =
                      [&d]
                    {
                      d.show ("lighttable");
                      // let lighttable.cc:118-122 announce the count first
                      auto *grid = d.table ()->widget ();
                      gtk::attach<gtk::source> (
                          grid, gtk::idle (
                                    [&d, grid]
                                      {
                                        if (gtk_widget_get_root (grid))
                                          d.report (_ ("connection with "
                                                       "camera lost, exiting "
                                                       "tethering mode"),
                                                    severity::warning);
                                      }));
                    },
                  .still =
                      [&d]
                    {
                      return d.thumbnails (false,
                                           thumbnail_kind::edited_with_scope);
                    },
                  .scope = [graph] (std::shared_ptr<const render_frame> frame)
                    { graph->show (std::move (frame)); },
                  .settings = &d.settings () });
          gtk::attach<tether_panels> (view->tools (), view, graph);
          return view_instance{
            .widget = view->widget (),
            .owner = view,
            .update =
                [&d, v = view.get (), generation = d.browse ().generation (),
                 anchor = d.browse ().anchor ()] () mutable
              {
                if (auto *strip = d.table ())
                  v->watch (*strip);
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

camera::delivery_queue
_deliveries (desk &d)
{
  return {
    .shutter_refusal = [&d] () -> std::string
      {
        const auto jobs = d.jobs ().entries ();
        if (std::ranges::contains (jobs, job_kind::backup, &job_entry::kind))
          return _ (
              "capture not started - wait for the catalog backup to finish");
        if (std::ranges::contains (jobs, job_kind::import, &job_entry::kind))
          return _ ("capture not started - wait for the import to finish");
        return {};
      },
    .submit =
        [&d] (camera::delivery_kind kind, camera::delivery_work work,
              std::function<void (camera::report)> finish)
      {
        const auto id = d.jobs ().start (
            kind == camera::delivery_kind::shutter
                ? _ ("capturing photographs")
                : _ ("copy & import from camera"),
            [work = std::move (work)] (std::stop_token stop,
                                       job_progress &) mutable
              { return work (stop); },
            [kind, finish = std::move (finish)] (
                std::optional<camera::report> report, bool canceled)
              {
                auto result = report ? std::move (*report)
                                     : camera::report{ .canceled = canceled,
                                                       .completed = true };
                // a transfer can outlive its view and its connection. the
                // picker adds its own counts to the terminal message
                job_report notice;
                if (kind != camera::delivery_kind::card
                    && !result.error.empty ())
                  {
                    notice = { std::exchange (result.error, {}),
                               severity::warning };
                    result.canceled = false;
                  }
                finish (std::move (result));
                return notice;
              },
            job_scope::catalog, job_kind::import);
        return [&d, id] { d.jobs ().cancel (id); };
      }
  };
}
}

void
attach_cameras (desk &d, GtkBox *panel)
{
  if (auto service = _cameras (d); service && service->available ())
    service->import_panel (
        panel, d.settings (), [&d] { return _capture_defaults (d); },
        [&d] { d.run ("view/tethering"); });
}

part
handoff_part (printing::service printers, camera::provider cameras)
{
  std::vector<action_spec> actions;
  for (const auto &[index, control] :
       std::views::enumerate (tether_view::controls ()))
    {
      action_spec action{
        control.name,
        control.label,
        [index] (const action_call &call)
          { _active (call.host).view.lock ()->activate (index); },
        { "tethering" }
      };
      if (control.key)
        action.keys.push_back ({ control.key });
      actions.push_back (std::move (action));
    }
  actions.push_back ({ "lib/camera/capture image(s)",
                       N_ ("capture image(s)"),
                       [] (const action_call &call)
                         { _active (call.host).view.lock ()->capture (); },
                       { "tethering" } });
  actions.push_back (
      { "tethering/hide histogram",
        N_ ("hide histogram"),
        [] (const action_call &call)
          {
            auto &panels = call.host.panels ();
            for (const auto &panel : panels.entries ())
              if (std::string_view (panel.spec->name) == "camera_scope")
                panels.show ("camera_scope", !panel.shown);
          },
        { "tethering" },
        { { GDK_KEY_h,
            GdkModifierType (GDK_CONTROL_MASK | GDK_SHIFT_MASK) } } });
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
        { .name = "camera_scope",
          .label = N_ ("scopes"),
          .views = { "tethering" },
          .side = panel_side::right,
          .position = 0,
          .build = [] (desk &d)
            { return panel_instance{ _active (d).graph.lock ()->widget () }; },
          .heading = false,
          .slot = panel_slot::start,
          .help = "module-reference/utility-modules/shared/scopes/" },
        { .name = "session",
          .label = N_ ("session"),
          .views = { "tethering" },
          .side = panel_side::right,
          .position = 10,
          .build =
              [] (desk &d)
            {
              return panel_instance{
                _active (d).view.lock ()->session_panel ()
              };
            },
          .expanded = false },
        { .name = "live_view",
          .label = N_ ("live view"),
          .views = { "tethering" },
          .side = panel_side::right,
          .position = 20,
          .build =
              [] (desk &d)
            {
              return panel_instance{ _active (d).view.lock ()->live_panel () };
            },
          .expanded = false },
        { .name = "camera",
          .label = N_ ("camera settings"),
          .views = { "tethering" },
          .side = panel_side::right,
          .position = 25,
          .build = [] (desk &d) { return panel_instance{ d.view_tools () }; },
          .expanded = false } },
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
    .actions = std::move (actions),
    .start = [cameras = std::move (cameras)] (desk &d) -> std::shared_ptr<void>
      {
        _review (d);
        auto service = std::make_shared<camera_mount> (
            d.opened ().catalog, d.events (), d.workers (), d.output ().device,
            cameras, [&d] (std::string text, severity level)
              { d.report (text, level); }, [&d] (const std::string &code)
              { d.settings ().set_text ("plugins/session", "jobcode", code); },
            _deliveries (d));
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
