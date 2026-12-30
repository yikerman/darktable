/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ui/gtk_ffi.hpp"
#include "ui/gui/view_router.hpp"
#include "ui/libs/geotagging.hpp"
#include "ui/views/map.hpp"
#include "ui/views/slideshow.hpp"

#include <glib/gi18n.h>

namespace dt
{
static std::shared_ptr<geotagging>
_geotagging (desk &d)
{
  using weak = std::weak_ptr<geotagging>;
  if (auto *service = gtk::attached<weak> (d.window ()))
    if (auto current = service->lock ())
      return current;
  auto current = std::make_shared<geotagging> (d.store (), d.events (),
                                               d.browse (), d.workers (),
                                               d.history (), d.settings ());
  gtk::attach<weak> (d.window (), current);
  return current;
}

map_view &
map_view::current (desk &d)
{
  return present (
             gtk::attached<std::reference_wrapper<map_view>> (d.view_tools ()))
      .get ();
}

static view_instance
_map (desk &d)
{
  auto view = std::make_shared<map_view> (
      d.store (), d.events (), d.browse (), d.workers (), d.thumbnails (),
      d.history (), *_geotagging (d),
      [&d] { d.panels ().reveal ("geotagging"); });
  gtk::attach<std::reference_wrapper<map_view>> (view->status (), *view);
  return { .widget = view->widget (),
           .owner = view,
           .update = [v = view.get ()] { v->selection_changed (); },
           .display
           = [&d, v = view.get ()] { v->set_loader (d.thumbnails ()); },
           .busy = [v = view.get ()] { return v->busy (); },
           .tools = view->status () };
}

namespace parts
{
extern const part map{
  .panels
  = { { .name = "geotagging",
        .label = N_ ("geotagging"),
        .views = { "lighttable", "map" },
        .side = panel_side::right,
        .position = 40,
        .build =
            [] (desk &d)
          {
            auto s = _geotagging (d);
            return panel_instance{ s->widget (), s, [s] { s->refresh (); },
                                   [s] { s->reset (); } };
          },
        .expanded = false,
        .resettable = true,
        .help = "module-reference/utility-modules/shared/geotagging/" },
      { .name = "location",
        .label = N_ ("find location"),
        .views = { "map" },
        .side = panel_side::right,
        .position = 5,
        .build
        = [] (desk &d) { return map_view::current (d).location_panel (); },
        .expanded = false,
        .resettable = true,
        .help = "module-reference/utility-modules/map/find-location/" },
      { .name = "map_locations",
        .label = N_ ("locations"),
        .views = { "map" },
        .side = panel_side::right,
        .position = 10,
        .build =
            [] (desk &d)
          {
            return panel_instance{ map_view::current (d).locations_panel () };
          },
        .expanded = false },
      { .name = "map_settings",
        .label = N_ ("map settings"),
        .views = { "map" },
        .side = panel_side::right,
        .position = 15,
        .build =
            [] (desk &d)
          {
            return panel_instance{ map_view::current (d).settings_panel () };
          },
        .expanded = false,
        .help = "module-reference/utility-modules/map/map-settings/" },
      { .name = "map_status",
        .label = N_ ("map"),
        .views = { "map" },
        .side = panel_side::bottom_toolbar,
        .position = 0,
        .build = [] (desk &d) { return panel_instance{ d.view_tools () }; },
        .heading = false } },
  .views = { { "map",
               N_ ("map"),
               20,
               _map,
               { { GDK_KEY_m } },
               false,
               "map/overview/" } },
  .start = _geotagging
};
}

using mounted_slideshow = std::weak_ptr<slideshow>;

static const setting<int> slideshow_delay{
  "ui", "slideshow_delay", N_ ("slideshow delay (seconds)"), 5, 1, 60
};

static view_instance
_slideshow (desk &d)
{
  auto view = std::make_shared<slideshow> (
      d.browse (), d.workers (), d.thumbnails (),
      slideshow::host{ [&d] { d.show ("lighttable"); },
                       [&d] (const std::string &text) { d.report (text); } },
      d.settings ().get (slideshow_delay));
  gtk::attach<mounted_slideshow> (d.window (), view);
  d.report (_ ("waiting to start slideshow"));
  return { .widget = view->widget (),
           .owner = view,
           .leave =
               [&d, v = view.get ()]
             {
               auto &s = d.settings ();
               s.set (slideshow_delay, v->delay ());
               return std::string ();
             },
           .display
           = [&d, v = view.get ()] { v->set_loader (d.thumbnails ()); },
           .busy = [v = view.get ()] { return v->busy (); } };
}

static std::vector<action_spec>
_slide_actions ()
{
  std::vector<action_spec> actions;
  for (const auto &entry : slideshow::commands ())
    actions.push_back ({ entry.name,
                         entry.label,
                         [run = entry.run] (const action_call &call)
                           {
                             const auto &current
                                 = present (gtk::attached<mounted_slideshow> (
                                     call.host.window ()));
                             run (*current.lock ());
                           },
                         { "slideshow" },
                         entry.keys });
  return actions;
}

namespace parts
{
extern const part slideshow{
  .views = { { "slideshow",
               N_ ("slideshow"),
               30,
               _slideshow,
               { { GDK_KEY_s } },
               true,
               "slideshow/overview/" } },
  .actions = _slide_actions (),
  .settings = { { "slideshow", N_ ("slideshow"), { &slideshow_delay } } }
};
}
}
