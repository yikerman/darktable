/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ui/gtk_ffi.hpp"

#include <algorithm>
#include <atomic>
#include <csignal>
#include <stdexcept>
#include <sys/wait.h>
#include <thread>
#include <unistd.h>

using namespace dt;

static void
_check (bool good, std::source_location at = std::source_location::current ())
{
  if (!good)
    g_error ("failed at %u", unsigned (at.line ()));
}

static void
_settle ()
{
  while (g_main_context_iteration (nullptr, false))
    {
    }
}

static void
_wait (auto ready, std::source_location at = std::source_location::current ())
{
  const auto deadline = g_get_monotonic_time () + 5 * G_TIME_SPAN_SECOND;
  while (!ready () && g_get_monotonic_time () < deadline)
    {
      _settle ();
      g_usleep (500);
    }
  _check (ready (), at);
}

// counts its living copies
struct counted
{
  int *alive;
  explicit counted (int &n) : alive (&n) { ++n; }
  counted (const counted &other) : alive (other.alive) { ++*alive; }
  counted &operator= (const counted &) = default;
  ~counted () { --*alive; }
};

struct fragile
{
  bool broken = false;
  fragile () = default;
  fragile (const fragile &other) : broken (other.broken)
  {
    if (broken)
      throw std::runtime_error ("boxed");
  }
};

static void
_snapshot (GtkWidget *, GtkSnapshot *)
{
  throw std::runtime_error ("function");
}

static int
_measure (int)
{
  throw 3; // not a std::exception
}

static void
_async (GCancellable *stop, GAsyncReadyCallback call, gpointer data)
{
  g_autoptr (GTask) task = g_task_new (nullptr, stop, call, data);
  g_task_return_boolean (task, true);
}

// C sees a plain return from each kind of callback, and the user a message
static void
_failures ()
{
  std::vector<std::string> told;
  gtk::fault_sink sink ([&] (const std::string &text)
                          { told.push_back (text); });
  const auto failed = [&] (const char *text)
    {
      _wait ([&] { return std::ranges::contains (told, text); });
      return std::exchange (told, {}).size () == 1;
    };

  const auto button = gtk::hold (gtk_button_new ());
  int later = 0;
  gtk::on (button.get (), "clicked",
           [] { throw std::runtime_error ("signal"); });
  gtk::on (button.get (), "clicked", [&] { ++later; });
  g_signal_emit_by_name (button.get (), "clicked");
  _check (later == 1 && told.empty ()); // not from within the callback
  _check (failed ("signal"));

  auto *keys = gtk_event_controller_key_new ();
  gtk::on (keys, "key-pressed",
           [] () -> bool { throw std::runtime_error ("answer"); });
  gtk_widget_add_controller (button.get (), keys);
  gboolean handled = true;
  g_signal_emit_by_name (keys, "key-pressed", 1u, 1u, GdkModifierType{},
                         &handled);
  _check (!handled && failed ("answer"));

  gtk::entry<_snapshot> (button.get (), nullptr);
  _check (failed ("function"));
  _check (gtk::entry<_measure> (1) == 0 && failed ("unknown error"));

  auto once = gtk::after (1, [] { throw std::runtime_error ("timer"); });
  _check (failed ("timer") && !once);
  int ticks = 0;
  auto often = gtk::every (1,
                           [&] () -> bool
                             {
                               if (++ticks == 3)
                                 throw std::runtime_error ("ticks");
                               return true;
                             });
  _check (failed ("ticks") && !often && ticks == 3);
  auto soon = gtk::idle ([] { throw std::runtime_error ("idle"); });
  _check (failed ("idle") && !soon);

  int woken = 0;
  gtk::wakeup wake (
      [&]
        {
          if (!woken++)
            throw std::runtime_error ("wakeup");
        });
  wake ();
  _check (failed ("wakeup"));
  wake (); // one failure does not end it
  _wait ([&] { return woken == 2; });

  int alive = 0;
  g_autoptr (GCancellable) stop = g_cancellable_new ();
  gtk::async (
      [held = counted (alive)] (GObject *, GAsyncResult *result)
        {
          _check (g_task_propagate_boolean (G_TASK (result), nullptr));
          throw std::runtime_error ("reply");
        },
      _async, stop);
  _check (alive == 1 && failed ("reply") && alive == 0);

  const auto type = gtk::boxed<fragile> ("DtTestFragile");
  fragile value;
  auto *copy = g_boxed_copy (type, &value);
  _check (copy && told.empty ());
  g_boxed_free (type, copy);
  value.broken = true;
  _check (!g_boxed_copy (type, &value) && failed ("boxed"));

  auto *window = GTK_WINDOW (gtk_window_new ());
  auto *area = GTK_DRAWING_AREA (gtk_drawing_area_new ());
  gtk::draw (area, [] (GtkDrawingArea *, cairo_t *, int, int)
               { throw std::runtime_error ("draw"); });
  gtk_window_set_child (window, GTK_WIDGET (area));
  gtk_window_present (window);
  _wait ([&] { return std::ranges::contains (told, "draw"); });
  told.clear ();
  gtk::each_frame (GTK_WIDGET (area),
                   [] () -> bool { throw std::runtime_error ("frame"); });
  _check (failed ("frame"));
  gtk_window_destroy (window);

  // a sink that fails, and one that is gone
  {
    gtk::fault_sink inner ([] (const std::string &)
                             { throw std::runtime_error ("again"); });
    g_signal_emit_by_name (button.get (), "clicked");
    g_main_context_iteration (nullptr, false);
  }
  _settle ();
  _check (told.empty ());
}

static void
_connections ()
{
  int calls = 0, alive = 0;
  auto button = gtk::hold (gtk_button_new ());
  const auto click = [&] { g_signal_emit_by_name (button.get (), "clicked"); };

  // the widget outlives the connection
  auto link = gtk::connect (button.get (), "clicked",
                            [&, held = counted (alive)] { ++calls; });
  click ();
  _check (calls == 1 && alive == 1);
  link = {};
  _check (alive == 0);
  click ();
  _check (calls == 1);

  // moving it keeps one handler
  gtk::connections links;
  for (int i = 0; i < 20; ++i)
    links.push_back (
        gtk::connect (button.get (), "clicked", [&] { ++calls; }));
  links.erase (links.begin (), links.begin () + 19);
  click ();
  _check (calls == 2);
  links.clear ();

  // it can end itself, and what it holds stays until it returns
  link = gtk::connect (
      button.get (), "clicked",
      [&, text = std::string (100, 'x'), held = counted (alive)]
        {
          link = {};
          _check (alive == 1 && text.size () == 100);
          calls += 10;
        });
  click ();
  click ();
  _check (calls == 12 && alive == 0);

  // or another one that the same signal would call next
  auto next = gtk::connection{};
  link = gtk::connect (button.get (), "clicked", [&] { next = {}; });
  next = gtk::connect (button.get (), "clicked", [&] { ++calls; });
  click ();
  _check (calls == 12);

  // the connection outlives the widget
  link = gtk::connect (button.get (), "clicked", [held = counted (alive)] {});
  gtk::on (button.get (), "clicked", [held = counted (alive)] {});
  _check (alive == 2);
  button.reset ();
  _check (alive == 1);
  link = {};
  _check (alive == 0);

  // arguments arrive as C has them, and a handler can take fewer
  auto *drag = gtk_gesture_drag_new ();
  double sum = 0;
  gtk::on (drag, "drag-begin", [&] (GtkGestureDrag *from, double x, double y)
             { sum += from == GTK_GESTURE_DRAG (drag) ? x + y : -100; });
  gtk::on (drag, "drag-begin",
           [&] (GtkEventController *, double x) { sum += x; });
  gtk::on (drag, "drag-begin", [&] { sum += 100; });
  g_signal_emit_by_name (drag, "drag-begin", 1.5, 2.25);
  _check (sum == 105.25);
  g_object_unref (drag);
}

static void
_attachments ()
{
  struct note
  {
    counted held;
    int value;
  };
  struct other
  {
    counted held;
  };
  int alive = 0;
  auto button = gtk::hold (gtk_button_new ());
  gtk::attach<note> (button.get (), counted (alive), 1);
  gtk::attach<other> (button.get (), counted (alive));
  _check (alive == 2 && gtk::attached<note> (button.get ())->value == 1);
  gtk::attach<note> (button.get (), counted (alive), 2);
  _check (alive == 2 && gtk::attached<note> (button.get ())->value == 2);
  auto taken = gtk::detach<note> (button.get ());
  _check (alive == 2 && taken->value == 2
          && !gtk::attached<note> (button.get ())
          && !gtk::detach<note> (button.get ()));
  taken.reset ();
  _check (alive == 1);

  // a signal of the last moment still finds the state
  bool seen = false;
  gtk::on (button.get (), "destroy", [&] (GtkWidget *self)
             { seen = gtk::attached<other> (self) && alive == 1; });
  button.reset ();
  _check (seen && alive == 0);
}

static void
_references ()
{
  auto button = gtk::hold (gtk_button_new ());
  auto first = std::make_unique<gtk::weak<GtkWidget>> (button.get ());
  gtk::weak<GtkWidget> second = *first, third;
  third = second;
  first.reset ();
  auto moved = std::vector<gtk::weak<GtkWidget>> (3, second);
  moved.reserve (100);
  _check (third.get () == button.get () && moved[2]);
  g_object_run_dispose (G_OBJECT (button.get ()));
  _check (!second && !third.get () && !moved[2]);
}

static void
_wakeups ()
{
  int calls = 0;
  std::atomic<int> work = 0;
  int seen = 0;
  std::function<void ()> late;
  {
    gtk::wakeup wake (
        [&]
          {
            ++calls;
            seen = work;
          });
    // before the loop runs, and many at once
    for (int i = 0; i < 10; ++i)
      std::thread ([call = wake.remote ()] { call (); }).join ();
    _check (calls == 0);
    _settle ();
    _check (calls == 1);
    _settle ();
    _check (calls == 1);

    // whatever is published before a call is seen after the last one
    std::vector<std::jthread> threads;
    for (int i = 0; i < 4; ++i)
      threads.emplace_back (
          [&, call = wake.remote ()]
            {
              for (int n = 0; n < 5000; ++n)
                {
                  ++work;
                  call ();
                }
            });
    _wait ([&] { return seen == 20000; });
    threads.clear ();
    _settle ();

    late = wake.remote ();
    late ();
  }
  calls = 0;
  late (); // the receiver is gone
  std::thread ([&] { late (); }).join ();
  _settle ();
  _check (calls == 0);

  // a call from the callback itself leads to one more
  int left = 3;
  std::function<void ()> again;
  gtk::wakeup repeated (
      [&]
        {
          if (--left)
            again ();
        });
  again = repeated.remote ();
  again ();
  _wait ([&] { return !left; });

  // the callback can end the wakeup
  int alive = 0;
  std::unique_ptr<gtk::wakeup> last;
  last = std::make_unique<gtk::wakeup> (
      [&, held = counted (alive)]
        {
          last.reset ();
          _check (alive == 1);
          left = -1;
        });
  (*last) ();
  _wait ([&] { return left == -1; });
  _check (alive == 0);

  // threads that race with the end
  for (int i = 0; i < 200; ++i)
    {
      auto brief = std::make_unique<gtk::wakeup> ([&] { ++calls; });
      std::jthread thread (
          [call = brief->remote ()]
            {
              for (int n = 0; n < 20; ++n)
                call ();
            });
      if (i % 2)
        _settle ();
      brief.reset ();
    }
}

static void
_timers ()
{
  int calls = 0, alive = 0;
  gtk::source timer;
  _check (!timer);
  timer = gtk::after (1,
                      [&, held = counted (alive)]
                        {
                          _check (!timer); // so it can be planned again
                          ++calls;
                          timer = gtk::after (1, [&] { ++calls; });
                          _check (alive == 1);
                        });
  _check (timer && alive == 1);
  _wait ([&] { return calls == 2; });
  _check (!timer && alive == 0);

  timer = gtk::every (1, [&] { return ++calls < 5; });
  _wait ([&] { return !timer; });
  _check (calls == 5);
  timer = gtk::every (1,
                      [&]
                        {
                          timer = {};
                          ++calls;
                          return true;
                        });
  _wait ([&] { return !timer; });
  {
    const auto dropped = gtk::after (0, [&] { calls = 100; });
    const auto never = gtk::idle ([&] { calls = 100; });
  }
  g_usleep (3000);
  _settle ();
  _check (calls == 6);
}

// a handler of the wrong type ends the program where it is connected
static void
_types ()
{
  const auto button = gtk::hold (gtk_button_new_with_label (""));
  const auto refused = [] (auto connect)
    {
      const auto child = fork ();
      if (!child)
        {
          std::signal (SIGILL, SIG_DFL);
          std::signal (SIGTRAP, SIG_DFL);
          std::fclose (stderr);
          connect ();
          _exit (0);
        }
      int status;
      waitpid (child, &status, 0);
      return !WIFEXITED (status) || WEXITSTATUS (status);
    };
  auto *w = button.get ();
  _check (!refused ([&] { gtk::on (w, "clicked", [] (GtkButton *) {}); }));
  _check (!refused ([&] { gtk::on (w, "clicked", [] (GtkWidget *) {}); }));
  _check (refused ([&] { gtk::on (w, "clicked", [] (GtkLabel *) {}); }));
  _check (refused ([&] { gtk::on (w, "clicked", [] (GtkButton *, int) {}); }));
  _check (refused ([&] { gtk::on (w, "clicked", [] { return true; }); }));
  _check (refused ([&] { gtk::on (w, "clicks", [] {}); }));
  _check (refused (
      [&] { gtk::on (w, "notify", [] (GtkWidget *, const char *) {}); }));
}

int
main ()
{
  gtk_init ();
  _types ();
  _failures ();
  _connections ();
  _attachments ();
  _references ();
  _wakeups ();
  _timers ();
}
