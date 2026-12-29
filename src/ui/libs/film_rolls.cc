/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ui/libs/collect.hpp"
#include <glib/gi18n.h>

namespace dt::collections
{
void
film_menu (desk &d, GtkWidget *anchor, const std::string &folder,
           bool recursive)
{
  auto roll = read_roll (d.store (), folder, recursive);
  if (roll.versions.empty ())
    return;
  popup_menu (
      anchor,
      { { _ ("update path to files..."),
          [anchor, &d, roll]
            {
              choose_files (
                  anchor, file_choice::folder,
                  _ ("select the new location of the film roll"),
                  [&d, roll] (file_reply reply)
                    {
                      if (!reply.error.empty ())
                        d.report (reply.error, severity::error);
                      if (reply.paths.empty ())
                        return;
                      const auto next = reply.paths.front ();
                      d.jobs ().start (
                          _ ("search film roll"),
                          [file = d.store ().file (), roll,
                           next] (std::stop_token stop, job_progress &)
                            {
                              check_canceled (stop);
                              auto store = catalog_store::existing (file);
                              edit_events events;
                              return relink_roll (store, events, roll, next);
                            },
                          [&d, roll, next] (std::optional<bool> done,
                                            bool) -> job_report
                            {
                              if (!done.value_or (false))
                                return { _ ("could not relink film roll"),
                                         severity::warning };
                              d.events ().publish (
                                  catalog_change{ roll.versions });
                              if (!d.window ())
                                return { _ ("film roll updated") };
                              auto q = session (d)->current ();
                              for (auto &r : q.filters)
                                if (auto *t = std::get_if<collection_test> (
                                        &r.condition))
                                  *t = parse_rule (t->property, "", t->key);
                              for (auto &r : q.rules)
                                if (auto *t = std::get_if<collection_test> (
                                        &r.condition);
                                    t
                                    && (t->property == property::film_roll
                                        || t->property == property::folder)
                                    && (t->value == roll.folder.string ()
                                        || (roll.recursive
                                            && t->value.starts_with (
                                                (roll.folder / "")
                                                    .native ()))))
                                  t->value
                                      = next.string ()
                                        + t->value.substr (
                                            roll.folder.string ().size ());
                              session (d)->apply (std::move (q));
                              return { _ ("film roll updated") };
                            });
                    });
            } },
        { _ ("remove..."), [anchor, &d, roll]
            {
              confirm (anchor, _ ("remove film roll"),
                       _ ("remove these images from the library?"),
                       [&d, roll]
                         {
                           facts_change removed;
                           if (remove_roll (d.store (), d.events (), roll,
                                            &removed))
                             d.history ().record (std::move (removed));
                           else
                             d.report (_ ("film roll changed, try again"),
                                       severity::warning);
                         });
            } } });
}
}
