/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "catalog/backup.h"
#include "ui/gui/view_router.hpp"

#include <algorithm>
#include <chrono>
#include <glib/gi18n.h>

namespace dt
{
namespace fs = std::filesystem;

namespace
{
const setting<int> interval{ "backup",
                             "days",
                             N_ ("back up the catalog"),
                             7,
                             0,
                             0,
                             { { 0, N_ ("never") },
                               { 1, N_ ("every day") },
                               { 7, N_ ("every week") },
                               { 30, N_ ("every month") } },
                             {},
                             true };

const setting<int> keep{
  "backup", "keep", N_ ("backups to keep"), 10, 1, 100
};

struct schedule
{
  desk &owner;
  guint timer;

  explicit schedule (desk &d) : owner (d)
  {
    timer = g_timeout_add_seconds (
        3600,
        [] (gpointer data) -> gboolean
          {
            static_cast<schedule *> (data)->check ();
            return G_SOURCE_CONTINUE;
          },
        this);
    check ();
  }
  ~schedule () { g_source_remove (timer); }

  void
  check ()
  {
    const std::chrono::days days (owner.settings ().get (interval));
    if (days.count ()
        && !std::ranges::any_of (
            owner.jobs ().entries (), [] (const auto &j)
              { return j.label == _ ("back up the catalog"); })
        && backup_due (owner.opened ().catalog, days))
      start (owner, days);
  }

  static void
  start (desk &d, std::chrono::seconds age = {})
  {
    using copy = std::optional<fs::path>;
    d.jobs ().start (
        _ ("back up the catalog"),
        [catalog = d.opened ().catalog, age,
         count = d.settings ().get (keep)] (std::stop_token, job_progress &)
          { return back_up_catalog (catalog, age, count); },
        [] (std::optional<copy> result, bool) -> job_report
          {
            if (!result)
              return { _ ("backup canceled") };
            if (!*result)
              return { _ (
                  "the catalog has a recent backup") }; // of another window
            return { std::string (_ ("catalog backed up")) + " - "
                     + (*result)->string () };
          });
  }
};
}

namespace parts
{
extern const part backup{
  .actions = { { "backup",
                 N_ ("back up now"),
                 [] (const action_call &c) { schedule::start (c.host); },
                 {},
                 {},
                 action_place::menu,
                 86 } },
  .settings = { { "backup", N_ ("backups"), { &interval, &keep } } },
  .start = [] (desk &d) -> std::shared_ptr<void>
    { return std::make_shared<schedule> (d); }
};
}
}
