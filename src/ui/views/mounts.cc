/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "catalog/catalog_source.h"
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
      d.history (), *_geotagging (d), d.settings (),
      [&d] { d.panels ().reveal ("geotagging"); },
      [&d] (version_id id)
        {
          if (d.browse ().position (id))
            {
              d.open (id);
              return;
            }
          const auto path = version_location (d.store (), id);
          d.browse ().focus_edit (id, path ? path->filename ().string ()
                                           : std::string{});
          if (!d.show ("darkroom"))
            d.browse ().leave_editor ();
        });
  gtk::attach<std::reference_wrapper<map_view>> (view->status (), *view);
  return { .widget = view->widget (),
           .owner = view,
           .leave =
               [v = view.get ()]
             {
               v->save_settings ();
               return std::string ();
             },
           .update = [v = view.get ()] { v->selection_changed (); },
           .display
           = [&d, v = view.get ()] { v->set_loader (d.thumbnails ()); },
           .busy = [v = view.get ()] { return v->busy (); },
           .tools = view->status () };
}

static action_spec
_pan (const char *name, const char *label, accelerator key, int dx, int dy)
{
  return { name,
           label,
           [dx, dy] (const action_call &c)
             { map_view::current (c.host).pan (dx, dy); },
           { "map" },
           { key } };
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
            return panel_instance{
              .widget = map_view::current (d).settings_panel (),
              .reset = [&d] { map_view::current (d).reset_settings (); }
            };
          },
        .expanded = false,
        .resettable = true,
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
  .actions
  = { { "map/markers",
        N_ ("thumbnail display"),
        [] (const action_call &c)
          { map_view::current (c.host).choose_markers (); },
        { "map" },
        { { GDK_KEY_s, GDK_SHIFT_MASK } } },
      { "map/filter",
        N_ ("filtered images"),
        [] (const action_call &c)
          { map_view::current (c.host).toggle_filter (); },
        { "map" },
        { { GDK_KEY_s, GDK_CONTROL_MASK } } },
      _pan ("map/right", N_ ("scroll right"), { GDK_KEY_Right }, -10, 0),
      _pan ("map/left", N_ ("scroll left"), { GDK_KEY_Left }, 10, 0),
      _pan ("map/up", N_ ("scroll up"), { GDK_KEY_Up }, 0, 10),
      _pan ("map/down", N_ ("scroll down"), { GDK_KEY_Down }, 0, -10),
      _pan ("map/right-wide", N_ ("scroll right wide"),
            { GDK_KEY_Right, GDK_CONTROL_MASK }, -100, 0),
      _pan ("map/left-wide", N_ ("scroll left wide"),
            { GDK_KEY_Left, GDK_CONTROL_MASK }, 100, 0),
      _pan ("map/up-wide", N_ ("scroll up wide"),
            { GDK_KEY_Up, GDK_CONTROL_MASK }, 0, 100),
      _pan ("map/down-wide", N_ ("scroll down wide"),
            { GDK_KEY_Down, GDK_CONTROL_MASK }, 0, -100) },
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
