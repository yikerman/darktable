/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "core/contract.hpp"

#include <array>
#include <cstring>
#include <format>
#include <functional>
#include <gtk/gtk.h>
#include <memory>
#include <source_location>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

// the one place where GTK and C++ meet. dev-doc/GTK_BOUNDARY.md shows how to
// use it. everything here belongs to the main thread, except wakeup::caller
namespace dt::gtk
{
// GObject references

struct unref
{
  void
  operator() (auto *object) const noexcept
  {
    g_object_unref (object);
  }
};
template <typename T> using owned = std::unique_ptr<T, unref>;

// one more reference to the object, or the first one to a new widget
template <typename T>
[[nodiscard]] owned<T>
hold (T *object)
{
  if (object)
    g_object_ref_sink (object);
  return owned<T> (object);
}

// null once the object is disposed
template <typename T> class weak
{
  gpointer object = nullptr;

  void
  set (gpointer to)
  {
    if (object)
      g_object_remove_weak_pointer (G_OBJECT (object), &object);
    object = to;
    if (object)
      g_object_add_weak_pointer (G_OBJECT (object), &object);
  }

public:
  weak () = default;
  weak (T *to) { set (to); }
  weak (const weak &other) { set (other.object); }
  weak &
  operator= (const weak &other)
  {
    set (other.object);
    return *this;
  }
  ~weak () { set (nullptr); }

  T *
  get () const
  {
    return static_cast<T *> (object);
  }
  explicit
  operator bool () const
  {
    return object;
  }
};

// failures of callbacks

namespace detail
{
struct origin
{
  std::string_view name;
  std::source_location at;
};

class source_owner
{
protected:
  GSource *raw = nullptr;

  source_owner () = default;
  explicit source_owner (GSource *made) : raw (made) {}
  source_owner (source_owner &&other) noexcept
      : raw (std::exchange (other.raw, nullptr))
  {
  }
  source_owner &
  operator= (source_owner &&other) noexcept
  {
    source_owner last (std::move (*this));
    raw = std::exchange (other.raw, nullptr);
    return *this;
  }
  ~source_owner ()
  {
    if (!raw)
      return;
    g_source_destroy (raw);
    g_source_unref (raw);
  }
};

void fault (const origin &from, const char *what) noexcept;

// no exception leaves this. a failed callback gives GTK a zero
template <typename F>
std::invoke_result_t<F &>
guarded (const origin &from, F &&run) noexcept
{
  using result = std::invoke_result_t<F &>;
  try
    {
      return run ();
    }
  catch (const std::exception &error)
    {
      fault (from, error.what ());
    }
  catch (...)
    {
      fault (from, "unknown error");
    }
  if constexpr (!std::is_void_v<result>)
    return result{};
}

// what C keeps for a callback
template <typename F> struct task
{
  F run;
  origin from;
};

template <typename T>
void
destroy (gpointer data) noexcept
{
  delete static_cast<T *> (data);
}
}

// for a destructor that calls out, and for anything else that must not throw
template <typename F>
auto
guard (const char *name, F run,
       std::source_location at = std::source_location::current ()) noexcept
{
  return detail::guarded ({ name, at }, run);
}

// a timer or an idle call. dropping it stops it, also from its own callback
class source : detail::source_owner
{
public:
  source () = default;
  // run once if it returns nothing, or until it returns false or fails
  template <typename F>
  source (GSource *made, int priority, detail::origin from, F run)
      : source_owner (made)
  {
    using task = detail::task<F>;
    using result = std::invoke_result_t<F &>;
    static_assert (std::is_void_v<result> || std::is_same_v<result, bool>);
    g_source_set_priority (raw, priority);
    g_source_set_callback (
        raw,
        [] (gpointer data) noexcept -> gboolean
          {
            auto &t = *static_cast<task *> (data);
            if constexpr (std::is_void_v<result>)
              {
                g_source_destroy (g_main_current_source ());
                detail::guarded (t.from, t.run);
                return G_SOURCE_REMOVE;
              }
            else
              return detail::guarded (t.from, t.run);
          },
        new task{ std::move (run), from }, detail::destroy<task>);
    g_source_attach (raw, nullptr);
  }

  // false in the last callback already
  explicit
  operator bool () const
  {
    return raw && !g_source_is_destroyed (raw);
  }
};

// once
template <typename F>
  requires std::is_void_v<std::invoke_result_t<F &>>
[[nodiscard]] source
after (guint ms, F run,
       std::source_location at = std::source_location::current ())
{
  return { g_timeout_source_new (ms),
           G_PRIORITY_DEFAULT,
           { "timer", at },
           std::move (run) };
}

// until it returns false or fails
template <typename F>
  requires std::is_same_v<std::invoke_result_t<F &>, bool>
[[nodiscard]] source
every (guint ms, F run,
       std::source_location at = std::source_location::current ())
{
  return { g_timeout_source_new (ms),
           G_PRIORITY_DEFAULT,
           { "timer", at },
           std::move (run) };
}

// once, when the main loop is back
template <typename F>
  requires std::is_void_v<std::invoke_result_t<F &>>
[[nodiscard]] source
idle (F run, int priority = G_PRIORITY_DEFAULT_IDLE,
      std::source_location at = std::source_location::current ())
{
  return { g_idle_source_new (), priority, { "idle", at }, std::move (run) };
}

// the failures of all callbacks go to standard error, and to the youngest of
// these for the user. later, because a widget can be drawing right now
class fault_sink
{
  std::function<void (const std::string &)> report;
  std::vector<std::string> waiting;
  source delivery;

  static inline std::vector<fault_sink *> sinks;

public:
  explicit fault_sink (std::function<void (const std::string &)> to)
      : report (std::move (to))
  {
    sinks.push_back (this);
  }
  ~fault_sink () { std::erase (sinks, this); }
  fault_sink (const fault_sink &) = delete;

  static void
  send (const char *what)
  {
    if (sinks.empty ())
      return;
    auto &to = *sinks.back ();
    if (to.waiting.empty () || to.waiting.back () != what)
      to.waiting.emplace_back (what);
    if (!to.delivery)
      to.delivery = idle (
          [&to]
            {
              for (const auto &text : std::exchange (to.waiting, {}))
                to.report (text);
            },
          G_PRIORITY_DEFAULT);
  }
};

inline void
detail::fault (const origin &from, const char *what) noexcept
{
  g_printerr ("darktable: %.*s (%s:%u): %s\n", int (from.name.size ()),
              from.name.data (), from.at.file_name (),
              unsigned (from.at.line ()), what);
  try
    {
      fault_sink::send (what);
    }
  catch (...)
    {
      g_printerr ("darktable: the message was not shown\n");
    }
}

// calls back on the main thread soon after a caller() on any other. calls in
// quick succession become one, one before the main loop runs is kept, and one
// after the end of the wakeup does nothing. publish the result, then call
class wakeup : detail::source_owner
{
public:
  class caller
  {
    std::shared_ptr<GSource> raw;

    friend class wakeup;
    explicit caller (GSource *made) : raw (g_source_ref (made), g_source_unref)
    {
    }

  public:
    void
    operator() () const noexcept
    {
      g_source_set_ready_time (raw.get (), 0);
    }
  };

  template <typename F>
    requires std::is_void_v<std::invoke_result_t<F &>>
  explicit wakeup (F run,
                   std::source_location at = std::source_location::current ())
  {
    using task = detail::task<F>;
    static GSourceFuncs functions{ nullptr,
                                   nullptr,
                                   [] (GSource *made, GSourceFunc run,
                                       gpointer data) noexcept -> gboolean
                                     {
                                       // first, so that a call during the
                                       // callback leads to another one
                                       g_source_set_ready_time (made, -1);
                                       return run (data);
                                     },
                                   nullptr,
                                   nullptr,
                                   nullptr };
    raw = g_source_new (&functions, sizeof (GSource));
    g_source_set_callback (
        raw,
        [] (gpointer data) noexcept -> gboolean
          {
            auto &t = *static_cast<task *> (data);
            detail::guarded (t.from, t.run);
            return G_SOURCE_CONTINUE;
          },
        new task{ std::move (run), { "wakeup", at } }, detail::destroy<task>);
    g_source_attach (raw, nullptr);
  }

  [[nodiscard]] caller
  remote () const
  {
    return caller (raw);
  }
  void
  operator() () const noexcept
  {
    g_source_set_ready_time (raw, 0);
  }
};

// signals

namespace detail
{
template <typename F> struct signature : signature<decltype (&F::operator())>
{
};
template <typename R, typename C, bool N, typename... A>
struct signature<R (C::*) (A...) noexcept (N)> : signature<R (*) (A...)>
{
};
template <typename R, typename C, bool N, typename... A>
struct signature<R (C::*) (A...) const noexcept (N)> : signature<R (*) (A...)>
{
};
template <typename R, typename... A> struct signature<R (*) (A...)>
{
  using result = R;
  template <template <typename...> typename L> using arguments = L<A...>;
};

// "GtkButton" for GtkButton *, whose structure is called _GtkButton
template <typename T>
std::string
c_name ()
{
  std::string_view text = __PRETTY_FUNCTION__;
  text.remove_prefix (text.find ("T = ") + 4);
  text = text.substr (0, text.find_first_of (";]"));
  return std::string (text.substr (text.starts_with ("_")));
}

template <typename T> struct is_owned : std::false_type
{
};
template <typename T> struct is_owned<owned<T>> : std::true_type
{
};

template <typename P>
bool
matches (GType type)
{
  type &= ~G_SIGNAL_TYPE_STATIC_SCOPE;
  const auto kind = G_TYPE_FUNDAMENTAL (type);
  if constexpr (std::is_void_v<P>)
    return kind == G_TYPE_NONE;
  else if constexpr (std::is_same_v<P, const char *>)
    return kind == G_TYPE_STRING;
  else if constexpr (is_owned<P>::value)
    return kind == G_TYPE_OBJECT;
  else if constexpr (std::is_pointer_v<P>)
    {
      if (kind == G_TYPE_POINTER)
        return true;
      if (kind == G_TYPE_NONE
          || (kind >= G_TYPE_CHAR && kind <= G_TYPE_STRING))
        return false;
      // a class that nothing has registered yet cannot be checked
      const auto wanted = g_type_from_name (
          c_name<std::remove_cv_t<std::remove_pointer_t<P>>> ().c_str ());
      return !wanted || g_type_is_a (type, wanted)
             || g_type_is_a (wanted, type);
    }
  else if constexpr (std::is_floating_point_v<P>)
    return kind == G_TYPE_DOUBLE || kind == G_TYPE_FLOAT;
  else
    {
      static_assert (std::is_integral_v<P> || std::is_enum_v<P>);
      return kind == G_TYPE_BOOLEAN || kind == G_TYPE_INT
             || kind == G_TYPE_UINT || kind == G_TYPE_ENUM
             || kind == G_TYPE_FLAGS;
    }
}

template <typename P>
P
read (const GValue &value)
{
  if constexpr (std::is_same_v<P, const char *>)
    return g_value_get_string (&value);
  else if constexpr (std::is_pointer_v<P>)
    return static_cast<P> (g_value_peek_pointer (&value));
  else
    switch (G_TYPE_FUNDAMENTAL (G_VALUE_TYPE (&value)))
      {
      case G_TYPE_DOUBLE:
        return static_cast<P> (g_value_get_double (&value));
      case G_TYPE_FLOAT:
        return static_cast<P> (g_value_get_float (&value));
      case G_TYPE_BOOLEAN:
        return static_cast<P> (g_value_get_boolean (&value));
      case G_TYPE_INT:
        return static_cast<P> (g_value_get_int (&value));
      case G_TYPE_ENUM:
        return static_cast<P> (g_value_get_enum (&value));
      case G_TYPE_FLAGS:
        return static_cast<P> (g_value_get_flags (&value));
      default:
        return static_cast<P> (g_value_get_uint (&value));
      }
}

template <typename R>
void
write (GValue &value, R result)
{
  if constexpr (is_owned<R>::value)
    g_value_take_object (&value, result.release ());
  else if (G_VALUE_HOLDS_BOOLEAN (&value))
    g_value_set_boolean (&value, bool (result));
  else
    g_value_set_int (&value, int (result));
}

template <typename... A> struct arguments
{
  // a handler takes as many of them as it needs, the emitter first
  static bool
  match (GType emitter, const GSignalQuery &signal)
  {
    if (sizeof...(A) > signal.n_params + 1)
      return false;
    std::size_t i = 0;
    return (matches<A> (i++ ? signal.param_types[i - 2] : emitter) && ...);
  }
  static auto
  call (auto &run, const GValue *values)
  {
    return [&]<std::size_t... I> (std::index_sequence<I...>)
      {
        return run (read<A> (values[I])...);
      }(std::index_sequence_for<A...>{});
  }
};

template <typename F>
GClosure *
connect (gpointer object, const char *name, F run, std::source_location at)
{
  using handler = signature<F>;
  using taken = handler::template arguments<arguments>;
  using result = handler::result;
  using task = detail::task<F>;

  guint id;
  GQuark detail;
  GSignalQuery signal;
  const auto type = G_TYPE_FROM_INSTANCE (object);
  if (!g_signal_parse_name (name, type, &id, &detail, true))
    broken_contract (
        std::format ("{} has no signal {}", g_type_name (type), name), at);
  g_signal_query (id, &signal);
  if (!matches<result> (signal.return_type) || !taken::match (type, signal))
    broken_contract (std::format ("wrong types in a handler for {} of {}",
                                  name, g_type_name (type)),
                     at);

  auto *t = new task{ std::move (run), { name, at } };
  auto *closure = g_closure_new_simple (sizeof (GClosure), t);
  g_closure_add_finalize_notifier (closure, t,
                                   [] (gpointer data, GClosure *) noexcept
                                     { destroy<task> (data); });
  g_closure_set_marshal (
      closure,
      [] (GClosure *self, GValue *value, guint, const GValue *values, gpointer,
          gpointer) noexcept
        {
          auto &t = *static_cast<task *> (self->data);
          guarded (t.from,
                   [&]
                     {
                       if constexpr (std::is_void_v<result>)
                         taken::call (t.run, values);
                       else if (auto answer = taken::call (t.run, values);
                                value)
                         write (*value, std::move (answer));
                     });
        });
  g_closure_ref (closure);
  g_closure_sink (closure);
  g_signal_connect_closure_by_id (object, id, detail, closure, false);
  return closure;
}
}

// a handler that ends with this object or with the emitter, whichever is
// first, also while it runs. what it holds goes with this object
class connection
{
  GClosure *handler = nullptr;

public:
  connection () = default;
  explicit connection (GClosure *closure) : handler (closure) {}
  connection (connection &&other) noexcept
      : handler (std::exchange (other.handler, nullptr))
  {
  }
  connection &
  operator= (connection &&other) noexcept
  {
    connection last (std::move (*this));
    handler = std::exchange (other.handler, nullptr);
    return *this;
  }
  ~connection ()
  {
    if (!handler)
      return;
    // this disconnects it, if the emitter is still there
    g_closure_invalidate (handler);
    g_closure_unref (handler);
  }
};
using connections = std::vector<connection>;

// for a handler that refers to anything which can go before the emitter. its
// parameters are those of the C handler without the user data, and can end
// early. a wrong signal or type ends the program here, not when it is emitted
template <typename F>
[[nodiscard]] connection
connect (auto *emitter, const char *signal, F run,
         std::source_location at = std::source_location::current ())
{
  return connection (detail::connect (emitter, signal, std::move (run), at));
}

// the handler lives as long as the emitter
template <typename F>
void
on (auto *emitter, const char *signal, F run,
    std::source_location at = std::source_location::current ())
{
  g_closure_unref (detail::connect (emitter, signal, std::move (run), at));
}

// observe a signal on all widgets while this object lives
class widget_hook
{
  const guint signal;
  gulong id;

public:
  widget_hook (const char *name, auto run,
               std::source_location at = std::source_location::current ())
      : signal (g_signal_lookup (name, GTK_TYPE_WIDGET))
  {
    if (!signal)
      broken_contract (std::format ("GtkWidget has no signal {}", name), at);
    using task = detail::task<decltype (run)>;
    id = g_signal_add_emission_hook (
        signal, 0,
        [] (GSignalInvocationHint *, guint, const GValue *args,
            gpointer data) noexcept -> gboolean
          {
            auto &t = *static_cast<task *> (data);
            detail::guarded (
                t.from,
                [&] { t.run (GTK_WIDGET (g_value_get_object (args))); });
            return true;
          },
        new task{ std::move (run), { name, at } }, detail::destroy<task>);
  }
  widget_hook (const widget_hook &) = delete;
  ~widget_hook () { g_signal_remove_emission_hook (signal, id); }
};

// C++ state that ends with an object. one for each type

namespace detail
{
template <typename T>
GQuark
key ()
{
  static char address;
  static const auto quark = []
    {
      std::array<char, 32> name;
      g_snprintf (name.data (), name.size (), "dt-%p",
                  static_cast<void *> (&address));
      return g_quark_from_string (name.data ());
    }();
  return quark;
}
}

template <typename T, typename... A>
T &
attach (auto *object, A &&...arguments)
{
  auto *state = new T{ std::forward<A> (arguments)... };
  g_object_set_qdata_full (G_OBJECT (object), detail::key<T> (), state,
                           detail::destroy<T>);
  return *state;
}

// null without one
template <typename T>
T *
attached (auto *object)
{
  return static_cast<T *> (
      g_object_get_qdata (G_OBJECT (object), detail::key<T> ()));
}

template <typename T>
std::unique_ptr<T>
detach (auto *object)
{
  return std::unique_ptr<T> (static_cast<T *> (
      g_object_steal_qdata (G_OBJECT (object), detail::key<T> ())));
}

// other callbacks

// run (area, cr, width, height)
template <typename F>
void
draw (GtkDrawingArea *area, F run,
      std::source_location at = std::source_location::current ())
{
  using task = detail::task<F>;
  gtk_drawing_area_set_draw_func (
      area,
      [] (GtkDrawingArea *self, cairo_t *cr, int width, int height,
          gpointer data) noexcept
        {
          auto &t = *static_cast<task *> (data);
          detail::guarded (t.from, [&] { t.run (self, cr, width, height); });
        },
      new task{ std::move (run), { "draw", at } }, detail::destroy<task>);
}

// before each frame while the widget is mapped, until it returns false
template <typename F>
  requires std::is_same_v<std::invoke_result_t<F &>, bool>
void
each_frame (GtkWidget *widget, F run,
            std::source_location at = std::source_location::current ())
{
  using task = detail::task<F>;
  gtk_widget_add_tick_callback (
      widget,
      [] (GtkWidget *, GdkFrameClock *, gpointer data) noexcept -> gboolean
        {
          auto &t = *static_cast<task *> (data);
          return detail::guarded (t.from, t.run);
        },
      new task{ std::move (run), { "frame", at } }, detail::destroy<task>);
}

namespace detail
{
template <typename First, typename...> struct first
{
  using type = First;
};

template <auto function> struct entry;
template <typename R, typename... A, bool N, R (*function) (A...) noexcept (N)>
struct entry<function>
{
  static R
  call (A... arguments) noexcept
  {
    // the last of the template parameters it ends with
    std::string_view name = __PRETTY_FUNCTION__;
    name.remove_prefix (name.rfind ("= ") + 2);
    name.remove_suffix (1);
    return guarded ({ name, {} }, [&] { return function (arguments...); });
  }
};
}

// start (arguments..., callback, data), which calls run (source, result) once
template <typename F>
void
async (F run, auto start, auto... arguments)
{
  using task = detail::task<F>;
  using source =
      typename detail::signature<F>::template arguments<detail::first>::type;
  start (
      arguments...,
      [] (GObject *from, GAsyncResult *result, gpointer data) noexcept
        {
          const std::unique_ptr<task> t (static_cast<task *> (data));
          detail::guarded (
              t->from,
              [&]
                {
                  t->run (static_cast<source> (static_cast<gpointer> (from)),
                          result);
                });
        },
      new task{ std::move (run), { "reply", {} } });
}

// a function of C++ as C may call it: of a class, a listener or an interface
template <auto function>
inline constexpr auto entry = &detail::entry<function>::call;

// the type of a boxed C++ value. keep the result, it registers a new one
template <typename T>
GType
boxed (const char *name)
{
  return g_boxed_type_register_static (
      name,
      [] (gpointer p) noexcept -> gpointer
        {
          return detail::guarded (
              { "copy", {} },
              [&] { return new T (*static_cast<const T *> (p)); });
        },
      detail::destroy<T>);
}

// data that belongs to owner, for as long as GTK needs it
template <typename T>
[[nodiscard]] GBytes *
bytes (gconstpointer data, gsize size, T owner)
{
  return g_bytes_new_with_free_func (data, size, detail::destroy<T>,
                                     new T (std::move (owner)));
}
}
