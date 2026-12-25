/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ui/libs/backgroundjobs.hpp"
#include "ui/gui/preferences_dialogs.hpp"

#include <algorithm>
#include <glib/gi18n.h>

namespace dt
{
job_board::~job_board ()
{
  if (timer)
    g_source_remove (timer);
  for (const auto &job : running)
    job.stop ();
}

std::uint64_t
job_board::add (item job)
{
  job.id = ++serial;
  running.push_back (std::move (job));
  if (!timer)
    timer = g_timeout_add (
        32,
        [] (gpointer data) -> gboolean
          {
            auto *board = static_cast<job_board *> (data);
            board->poll ();
            if (board->busy ())
              return G_SOURCE_CONTINUE;
            board->timer = 0;
            return G_SOURCE_REMOVE;
          },
        this);
  if (changed)
    changed ();
  return serial;
}

void
job_board::cancel (std::uint64_t id)
{
  const auto it = std::ranges::find (running, id, &item::id);
  if (it == running.end ())
    return;
  it->canceled = true;
  it->stop ();
  if (changed)
    changed ();
}

std::vector<job_entry>
job_board::entries () const
{
  std::vector<job_entry> result;
  for (const auto &job : running)
    result.push_back (
        { job.id, job.label, job.progress->fraction, job.canceled });
  return result;
}

void
job_board::poll ()
{
  // a finished job can start another one
  std::vector<item> done;
  for (auto it = running.begin (); it != running.end ();)
    {
      const auto status = it->status ();
      if (status == job_status::accepted || status == job_status::running)
        {
          ++it;
          continue;
        }
      done.push_back (std::move (*it));
      it = running.erase (it);
    }
  for (auto &job : done)
    {
      job_report report;
      try
        {
          report = job.finish (job.canceled);
        }
      catch (const std::exception &error)
        {
          report = { job.label + " - " + error.what (), severity::error };
        }
      for (auto &line : report.details)
        log.post (std::move (line), report.level);
      log.post (std::move (report.summary), report.level);
    }
  if (changed)
    changed ();
}

namespace
{
struct list
{
  job_board &board;
  GtkBox *rows;
  std::map<std::uint64_t, GtkProgressBar *> bars{};

  void
  refresh ()
  {
    const auto entries = board.entries ();
    if (!std::ranges::equal (entries, bars, {}, &job_entry::id,
                             [] (const auto &bar) { return bar.first; }))
      {
        bars.clear ();
        while (auto *child = gtk_widget_get_first_child (GTK_WIDGET (rows)))
          gtk_box_remove (rows, child);
        for (const auto &job : entries)
          {
            auto *row = GTK_BOX (gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 6));
            auto *bar = GTK_PROGRESS_BAR (gtk_progress_bar_new ());
            gtk_progress_bar_set_show_text (bar, true);
            gtk_progress_bar_set_ellipsize (bar, PANGO_ELLIPSIZE_END);
            gtk_widget_set_hexpand (GTK_WIDGET (bar), true);
            gtk_box_append (row, GTK_WIDGET (bar));
            files::button (row, _ ("cancel"),
                           [this, id = job.id] { board.cancel (id); });
            gtk_box_append (rows, GTK_WIDGET (row));
            bars.emplace (job.id, bar);
          }
        gtk_widget_set_visible (GTK_WIDGET (rows), !entries.empty ());
      }
    for (const auto &job : entries)
      {
        auto *bar = bars.at (job.id);
        gtk_progress_bar_set_text (
            bar,
            (job.canceling ? job.label + " - " + _ ("canceling") : job.label)
                .c_str ());
        gtk_widget_set_sensitive (
            gtk_widget_get_next_sibling (GTK_WIDGET (bar)), !job.canceling);
        if (job.fraction < 0)
          gtk_progress_bar_pulse (bar);
        else
          gtk_progress_bar_set_fraction (bar, job.fraction);
      }
  }
};
}

GtkWidget *
job_list (job_board &board)
{
  auto *l
      = new list{ board, GTK_BOX (gtk_box_new (GTK_ORIENTATION_VERTICAL, 3)) };
  board.changed = [l] { l->refresh (); };
  g_signal_connect (l->rows, "destroy",
                    G_CALLBACK (+[] (GtkWidget *, list *shown)
                                  {
                                    shown->board.changed = {};
                                    delete shown;
                                  }),
                    l);
  gtk_widget_set_visible (GTK_WIDGET (l->rows), false);
  l->refresh ();
  return GTK_WIDGET (l->rows);
}
}
