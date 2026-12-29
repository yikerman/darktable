/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ui/libs/backgroundjobs.hpp"

#include <algorithm>
#include <glib/gi18n.h>
#include <system_error>

namespace dt
{
job_board::~job_board () { stop (); }

void
job_board::stop ()
{
  if (std::exchange (stopping, true))
    return;
  for (const auto &job : running)
    job.stop ();
  // the display can outlive the board
  if (auto clear = std::exchange (changed, {}))
    clear ();
}

void
job_board::drain (std::function<void ()> ready)
{
  workers.close ();
  settled = std::move (ready);
  const auto join = [this, wake = done.remote ()]
    {
      workers.drain ();
      joined = true;
      wake ();
    };
  try
    {
      joining = std::jthread (join);
    }
  catch (const std::system_error &)
    {
      // even when thread creation fails we must release the application hold
      join ();
    }
}

void
job_board::wait ()
{
  // a directly destroyed desk has no further main-loop turns
  settled = {};
  if (joining.joinable ())
    joining.join ();
  else
    workers.drain ();
  joined = true;
  if (!running.empty ())
    poll ();
}

std::uint64_t
job_board::add (item job)
{
  job.id = ++serial;
  running.push_back (std::move (job));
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
  if (stopping)
    return result;
  for (const auto &job : running)
    result.push_back (
        { job.id, job.label, job.progress->fraction, job.canceled });
  return result;
}

void
job_board::poll ()
{
  // a finish can submit a job or start closing. while draining, wait for
  // all workers to release their catalog writers before settling any more
  const auto terminal = [] (const item &job)
    {
      const auto status = job.status ();
      return status != job_status::accepted && status != job_status::running;
    };
  delivering = true;
  while (!stopping || joined)
    {
      auto it = std::ranges::find_if (running, terminal);
      if (it == running.end ())
        break;
      auto job = std::move (*it);
      running.erase (it);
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
  delivering = false;
  if (changed)
    changed ();
  // only this non-recursive source delivers results. even a close from a
  // finish must let the outermost callback return before deleting the desk
  if (settled && joined && running.empty ())
    std::exchange (settled, {}) ();
}

namespace
{
struct list
{
  job_board &board;
  GtkBox *rows;
  std::map<std::uint64_t, GtkProgressBar *> bars{};
  gtk::connections cancel{};
  gtk::source animation{};

  void
  refresh ()
  {
    const auto entries = board.entries ();
    if (!std::ranges::equal (entries, bars, {}, &job_entry::id,
                             [] (const auto &bar) { return bar.first; }))
      {
        cancel.clear ();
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
            auto *button = gtk_button_new_with_label (_ ("cancel"));
            cancel.push_back (gtk::connect (button, "clicked",
                                            [this, id = job.id]
                                              { board.cancel (id); }));
            gtk_box_append (row, button);
            gtk_box_append (rows, GTK_WIDGET (row));
            bars.emplace (job.id, bar);
          }
        gtk_widget_set_visible (GTK_WIDGET (rows), !entries.empty ());
      }
    if (entries.empty ())
      animation = {};
    else if (!animation)
      animation = gtk::every (32,
                              [this]
                                {
                                  draw (board.entries ());
                                  return true;
                                });
    draw (entries);
  }

  void
  draw (const std::vector<job_entry> &entries)
  {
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
  // the rows can outlive the board, and the board the rows
  auto l = std::make_shared<list> (
      board, GTK_BOX (gtk_box_new (GTK_ORIENTATION_VERTICAL, 3)));
  auto *rows = GTK_WIDGET (l->rows);
  board.changed = [weak = std::weak_ptr (l)]
    {
      if (const auto shown = weak.lock ())
        shown->refresh ();
    };
  gtk_widget_set_visible (rows, false);
  l->refresh ();
  gtk::attach<std::shared_ptr<list>> (rows, std::move (l));
  return rows;
}
}
