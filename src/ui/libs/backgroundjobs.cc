/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ui/libs/backgroundjobs.hpp"

#include <algorithm>
#include <exception>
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
  for (auto &job : running)
    job.cancel ();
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

bool
job_board::item::terminal () const
{
  if (!task)
    return canceled;
  const auto status = task->status ();
  return status != job_status::accepted && status != job_status::running;
}

void
job_board::item::cancel ()
{
  canceled = true;
  if (task)
    task->cancel ();
}

void
job_board::submit (item &job)
{
  job.task = workers.submit (std::move (job.work), done.remote ());
  if (!job.task)
    throw std::runtime_error ("job queue closed");
}

std::uint64_t
job_board::add (item job)
{
  const auto id = ++serial;
  job.id = id;
  running.push_back (std::move (job));
  // a caller can cancel an import before returning to the main loop
  if (running.back ().ordered ())
    done ();
  else
    try
      {
        submit (running.back ());
      }
    catch (...)
      {
        running.pop_back ();
        throw;
      }
  if (changed)
    changed ();
  return id;
}

void
job_board::cancel (std::uint64_t id)
{
  const auto it = std::ranges::find (running, id, &item::id);
  if (it == running.end ())
    return;
  it->cancel ();
  if (!it->task)
    done ();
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
    result.push_back ({ job.id, job.label, job.progress->fraction,
                        job.canceled, !job.task, job.kind });
  return result;
}

void
job_board::poll ()
{
  // a finish can submit a job or start closing. while draining, wait for
  // all workers to release their catalog writers before settling any more
  delivering = true;
  while (!stopping || joined)
    {
      // only the first import or backup can own a worker. canceling a
      // running job does not imply that it has released its connection
      auto it = std::ranges::find_if (running, &item::ordered);
      if (it == running.end () || it->task)
        it = std::ranges::find_if (running, &item::terminal);
      if (it == running.end ())
        break;
      std::exception_ptr failed;
      try
        {
          if (!it->task && !it->canceled)
            {
              submit (*it);
              continue;
            }
          if (it->task)
            it->task->get ();
        }
      catch (const job_canceled &)
        {
          it->canceled = true;
        }
      catch (const std::exception &)
        {
          failed = std::current_exception ();
        }
      auto job = std::move (*it);
      running.erase (it);
      job_report report;
      try
        {
          if (failed)
            {
              if (job.scope == job_scope::catalog)
                job.finish (true);
              std::rethrow_exception (failed);
            }
          if (!stopping || job.scope == job_scope::catalog)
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
        auto text = job.label;
        if (job.canceling || job.queued)
          {
            text += " - ";
            text += job.canceling ? _ ("canceling") : _ ("queued");
          }
        gtk_progress_bar_set_text (bar, text.c_str ());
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
