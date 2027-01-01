/*
    This file is part of darktable,
    Copyright (C) 2027 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "core/work_queue.h"
#include "ui/gtk_ffi.hpp"
#include "ui/gui/presenter.hpp"

#include <memory>
#include <stdexcept>
#include <stop_token>
#include <string>
#include <vector>

using namespace dt;

struct listener
{
  std::stop_token stop;
  int &calls;

  listener (std::stop_token token, int &count) : stop (token), calls (count) {}
  listener (const listener &other) : stop (other.stop), calls (other.calls)
  {
    check_canceled (stop);
  }
  void
  operator() () const
  {
    ++calls;
  }
};

int
main ()
{
  gtk_init ();
  std::vector<std::string> errors;
  gtk::fault_sink sink ([&] (const std::string &text)
                          { errors.push_back (text); });
  auto view = std::make_shared<render_view> (session_id{ 1 }, view_id{ 1 });
  auto *canvas = image_canvas ("editor", view);
  auto *area
      = snapshot_area ("proof", 1, 1, [] (GtkSnapshot *, int, int, int) {});
  gtk::weak<GtkWidget> editor (canvas), proof (area);
  auto box = gtk::hold (gtk_box_new (GTK_ORIENTATION_VERTICAL, 0));
  for (auto *widget : { canvas, area })
    {
      g_assert_true (g_object_is_floating (widget));
      gtk_box_append (GTK_BOX (box.get ()), widget);
      g_assert_false (g_object_is_floating (widget));
    }

  std::stop_source stop;
  int ended = 0;
  auto first = claim_canvas (canvas,
                             { .ended = listener (stop.get_token (), ended) });
  stop.request_stop ();
  unbind_canvas (canvas);
  unbind_canvas (canvas);
  g_assert_false (first->active ());
  g_assert_true (canvas_free (canvas));
  g_assert_cmpint (ended, ==, 1);

  int refreshes = 0;
  bind_canvas (canvas, view, {}, [&] { ++refreshes; });
  auto withdrawn = claim_canvas (canvas, { .ended = [&] { ++ended; } });
  withdrawn.reset ();
  g_assert_true (canvas_free (canvas));
  g_assert_cmpint (ended, ==, 1);

  std::shared_ptr<canvas_claim> second;
  second = claim_canvas (canvas, { .view = [] (render_options &) {},
                                   .ended =
                                       [&]
                                     {
                                       second.reset ();
                                       check_canceled (stop.get_token ());
                                     } });
  g_assert_cmpint (refreshes, ==, 1);
  second->end ();
  g_assert_true (!second && canvas_free (canvas));
  g_assert_cmpint (refreshes, ==, 2);

  auto last = claim_canvas (
      canvas, { .ended = [] { throw std::runtime_error ("tool failed"); } });
  box.reset ();
  g_assert_false (last->active ());
  g_assert_true (!editor && !proof);
  g_assert_cmpint (view.use_count (), ==, 1);
  g_assert_true (errors.empty ());
  while (g_main_context_iteration (nullptr, false))
    {
    }
  const std::vector<std::string> expected{ "job canceled", "tool failed" };
  g_assert_true (errors == expected);
}
