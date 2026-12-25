/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "tests/unit/DESK/probe.h"

// a fragment of another card. it names no file of the desktop but its headers
using namespace dt;

const setting<int> probe_level{ "probe", "level", "probe level", 3, 0, 9 };

static std::shared_ptr<void>
_count (int &counter)
{
  return { nullptr, [&counter] (void *) { ++counter; } };
}

static panel_instance
_panel (desk &)
{
  ++probe.built;
  return { .widget = gtk_label_new ("probe panel"),
           .owner = _count (probe.dropped),
           .update = [] { ++probe.updated; } };
}

static view_instance
_view (desk &)
{
  return { .widget = gtk_label_new ("probe view"),
           .leave = []
             { return std::string (probe.stay ? "the probe stays" : ""); } };
}

static view_instance
_refused (desk &)
{
  throw std::runtime_error ("the probe is not ready");
}

namespace dt::parts
{
extern const part probe_part{
  .panels = { { .name = "probe",
                .label = "probe",
                .views = { "lighttable", "probe" },
                .side = panel_side::left,
                .position = 5,
                .build = _panel },
              { .name = "second",
                .label = "second",
                .views = { "lighttable" },
                .side = panel_side::left,
                .position = 6,
                .build = _panel,
                .expanded = false } },
  .views = { { "probe", "probe view", 50, _view },
             { "refused", "refused view", 51, _refused } },
  .actions = { { "probe/act",
                 "probe action",
                 [] (const action_call &c)
                   { probe.photos.push_back (c.photos.versions); },
                 { "lighttable" },
                 { { GDK_KEY_j } },
                 action_place::toolbar,
                 45 },
               { "probe/module",
                 "probe module",
                 [] (const action_call &c) { probe.module = c.module; },
                 { "darkroom" },
                 {},
                 action_place::module },
               { "probe/fail", "probe failure", [] (const action_call &)
                   { throw std::runtime_error ("the probe failed"); } } },
  .settings = { { "probe",
                  "probe settings",
                  { &probe_level },
                  [] (desk &d)
                    {
                      ++probe.applied;
                      if (d.settings ().get (probe_level) == 7)
                        throw std::invalid_argument ("no seven");
                    } } },
  .start =
      [] (desk &)
    {
      ++probe.services;
      return std::shared_ptr<void> (nullptr,
                                    [] (void *) { --probe.services; });
    },
  .header = [] (desk &, GtkBox *, instance_id) { ++probe.headers; }
};
}
