/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ui/gui/view_router.hpp"
#include "ui/views/map.hpp"
#include "ui/views/slideshow.hpp"

#include <glib/gi18n.h>

namespace dt
{
static view_instance
_map (desk &d)
{
  auto view = std::make_shared<map_view> (d.store (), d.events (), d.browse (),
                                          d.workers (), d.thumbnails (),
                                          d.history ());
  return { .widget = view->widget (),
           .owner = view,
           .busy = [v = view.get ()] { return v->busy (); } };
}

namespace parts
{
extern const part map{ .views = { { "map",
                                    N_ ("map"),
                                    20,
                                    _map,
                                    { { GDK_KEY_m } },
                                    false,
                                    "map/overview/" } } };
}

static const setting<int> slideshow_delay{
  "ui", "slideshow_delay", N_ ("slideshow delay (seconds)"), 5, 1, 60
};

static view_instance
_slideshow (desk &d)
{
  auto view = std::make_shared<slideshow> (
      d.browse (), d.workers (), d.thumbnails (),
      [&d] { d.show ("lighttable"); }, d.settings ().get (slideshow_delay));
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
  .settings = { { "slideshow", N_ ("slideshow"), { &slideshow_delay } } }
};
}
}
