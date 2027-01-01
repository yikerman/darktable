/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ui/gui/view_router.hpp"
#include "catalog/activity.h"
#include "catalog/library.h"
#include "ui/gui/automation.hpp"
#include "ui/gui/desktop/input.h"
#include "ui/gui/preferences_dialogs.hpp"
#include "ui/views/darkroom.hpp"
#include "ui/views/preview.hpp"

#include <algorithm>
#include <cmath>
#include <glib/gi18n.h>
#include <memory>
#include <tuple>
#include <utility>

namespace dt
{
// another window can hold the lock for its own maintenance or upgrade
static catalog_store
_open (const std::filesystem::path &catalog)
{
  for (int attempt = 0;; ++attempt)
    {
      try
        {
          return catalog_store (catalog);
        }
      catch (const catalog_error &error)
        {
          if (!error.busy () || attempt == 50)
            throw;
        }
      g_usleep (100000);
    }
}

// leave scrolling over the notice to the canvas, but consume a press
static bool
_acknowledge (GtkWidget *label, GdkEvent *event)
{
  const auto type = gdk_event_get_event_type (event);
  if ((type != GDK_BUTTON_PRESS && type != GDK_TOUCH_BEGIN)
      || !gtk_widget_get_mapped (label))
    return false;
  auto *native = gtk_widget_get_native (label);
  double x, y, dx, dy;
  if (gdk_event_get_surface (event) != gtk_native_get_surface (native)
      || !gdk_event_get_position (event, &x, &y))
    return false;
  gtk_native_get_surface_transform (native, &dx, &dy);
  if (gtk_widget_pick (GTK_WIDGET (native), x + dx, y + dy,
                       GTK_PICK_NON_TARGETABLE)
      != label)
    return false;
  gtk_widget_set_visible (label, false);
  return true;
}

void
desk::toast (const std::string &text)
{
  if (auto *label = feedback.get ())
    {
      gtk_label_set_text (GTK_LABEL (label), text.c_str ());
      gtk_widget_set_visible (label, true);
      gtk::attach<gtk::source> (
          label, gtk::after (1500, [label]
                               { gtk_widget_set_visible (label, false); }));
    }
}

desk::desk (GtkApplication *app, options options)
    : setup (std::move (options)), database (_open (setup.catalog)),
      preference (bind_target ({ DT_COLORSPACE_LIN_REC709, "",
                                 DT_INTENT_RELATIVE_COLORIMETRIC, 0,
                                 DT_HDR_REFERENCE_WHITE_NITS }))
{
  // even a hidden application window keeps GTK running
  const auto discard = [this] (GtkWindow *window)
    {
      if (shown.widget)
        unmount ();
      if (shell.center)
        let_go ();
      gtk_window_destroy (window);
    };
  std::unique_ptr<GtkWindow, decltype (discard)> opening_window (
      open_window (app, "darktable"), discard);
  host = opening_window.get ();

  report (setup.notice, severity::warning);
  auto &stored = settings ();
  if (!stored.problem ().empty ())
    report (std::string (_ ("cannot read the preferences")) + " - "
                + stored.problem (),
            severity::error);
  gtk_window_set_default_size (
      host.get (),
      std::max (640,
                std::atoi (stored.text ("layout", "width", "1236").c_str ())),
      std::max (400,
                std::atoi (stored.text ("layout", "height", "500").c_str ())));
  if (stored.text ("layout", "maximized", "1") == "1")
    gtk_window_maximize (host.get ());

  middle = GTK_BOX (gtk_box_new (GTK_ORIENTATION_VERTICAL, 0));
  auto *canvas = GTK_OVERLAY (gtk_overlay_new ());
  gtk_overlay_set_child (canvas, GTK_WIDGET (middle));
  shell = show_workspace (host.get (), GTK_WIDGET (canvas), true);
  gtk_box_append (shell.slot (panel_side::left, panel_slot::end),
                  job_list (board));
  utilities = std::make_unique<panel_host> (*this, stored, shell);
  switcher = GTK_BOX (gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 0));
  gtk_widget_add_css_class (GTK_WIDGET (switcher), "view-switcher");
  gtk_box_append (shell.slot (panel_side::header, panel_slot::end),
                  GTK_WIDGET (switcher));
  const auto append
      = [&] (action_place place, panel_side side, panel_slot slot)
    {
      auto *bar = GTK_BOX (gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 3));
      bars[unsigned (place)] = bar;
      gtk_widget_set_halign (GTK_WIDGET (bar), GTK_ALIGN_CENTER);
      if (slot == panel_slot::middle)
        gtk_widget_set_hexpand (GTK_WIDGET (bar), true);
      gtk_box_append (shell.slot (side, slot), GTK_WIDGET (bar));
    };
  append (action_place::toolbar, panel_side::top_toolbar, panel_slot::start);
  append (action_place::toolbar_end, panel_side::top_toolbar, panel_slot::end);
  append (action_place::footer, panel_side::bottom_toolbar, panel_slot::start);
  append (action_place::footer_center, panel_side::bottom_toolbar,
          panel_slot::middle);
  append (action_place::footer_end, panel_side::bottom_toolbar,
          panel_slot::end);
  auto *messages = message_bar (
      log, shell.slot (panel_side::bottom_toolbar, panel_slot::end));
  gtk_widget_add_css_class (messages, "messages");
  gtk_widget_set_valign (messages, GTK_ALIGN_END);
  gtk_widget_set_halign (messages, GTK_ALIGN_CENTER);
  gtk_overlay_add_overlay (canvas, messages);
  auto *notice = gtk_label_new (nullptr);
  feedback = notice;
  gtk_widget_set_name (notice, "shortcut-feedback");
  gtk_label_set_ellipsize (GTK_LABEL (notice), PANGO_ELLIPSIZE_MIDDLE);
  gtk_widget_set_valign (notice, GTK_ALIGN_START);
  gtk_widget_set_halign (notice, GTK_ALIGN_CENTER);
  gtk_widget_set_can_target (notice, false);
  gtk_widget_set_visible (notice, false);
  gtk_overlay_add_overlay (canvas, notice);
  for (auto side : { panel_side::left, panel_side::right, panel_side::header,
                     panel_side::bottom })
    {
      const char *action = side == panel_side::left     ? "panels/left"
                           : side == panel_side::right  ? "panels/right"
                           : side == panel_side::header ? "panels/top"
                                                        : "panels/bottom";
      shell.bind (
          side, [this, action] { run (action); },
          [this, side] { show_side (side, false); },
          [this]
            {
              report (_ (
                  "cannot expand panel: minimum visible canvas size reached"));
            });
    }

  for (const auto *p : setup.parts)
    {
      for (const auto &panel : p->panels)
        registered.push_back (utilities->add (panel));
      for (const auto &action : p->actions)
        registered.push_back (commands.add (action));
      for (const auto &view : p->views)
        {
          views.push_back (&view);
          const std::string name = view.name;
          registered.push_back (commands.add (
              { "view/" + name,
                view.label,
                [name] (const action_call &c)
                  {
                    auto &d = c.host;
                    auto &browse = d.browse ();
                    if (name == "darkroom" && d.view () == "lighttable"
                        && browse.size ())
                      {
                        const auto hover = d.settings ().get (prefer_hover)
                                               ? browse.hovering ()
                                               : std::nullopt;
                        const auto id = hover ? *hover
                                        : c.photos.versions.empty ()
                                            ? browse.page (0, 1).cell (0).id
                                            : c.photos.versions.front ();
                        d.open (id);
                      }
                    else
                      d.show (name);
                  },
                {},
                view.keys,
                {},
                view.position,
                {},
                [name] (desk &d) { return d.view () == name; } }));
        }
    }
  std::ranges::stable_sort (views, {}, &view_spec::position);
  for (const auto *p : setup.parts)
    for (const auto &group : p->settings)
      if (group.apply)
        try
          {
            group.apply (*this);
          }
        catch (const std::exception &error)
          {
            report (std::string (_ (group.label)) + " - " + error.what (),
                    severity::error);
          }
  if (!execution)
    execution = std::make_shared<render_dispatch> ();
  screen = std::make_unique<window_display> (
      host.get (), preference,
      [this] (const display_output &previous)
        {
          if (screen->output ().device != previous.device
              || screen->output ().scale != previous.scale)
            refresh_display ();
          else if (auto *room = editor ())
            room->set_monitor (preference, secondary_source);
        },
      source);

  collection.refresh (database);
  collection.observe ([this] { changed (); });
  commands.changed = [this] { toolbar (); };
  listener = notices.subscribe (
      [this] (const edit_event &event)
        {
          if (!host)
            return;
          if (std::holds_alternative<catalog_change> (event))
            refresh_collection ();
          else if (const auto *saved = std::get_if<saved_edit> (&event))
            {
              collection.revise (
                  saved->version, saved->revision,
                  read_activity (database, saved->version).edited);
              refresh_collection (true);
              // the tile of the photograph being edited waits until the editor
              // lets go
              const auto edited = editor () ? editor ()->current () : nullptr;
              if (auto *tiles = table ();
                  tiles
                  && !(edited
                       && edited->document.version ().id == saved->version))
                tiles->reload (saved->version);
              if (strip && shown.table)
                strip->reload (saved->version);
            }
        });
  // reserve the grid's selection keys and workspace traversal before GTK
  // handles them. controls elsewhere get first refusal
  bind_input (GTK_WIDGET (host.get ()),
              { .key =
                    [this] (guint key, GdkModifierType modifiers)
                  {
                    auto *focus = gtk_window_get_focus (host.get ());
                    // with no focus widget GTK targets keys at the window
                    return (!focus || key == GDK_KEY_Tab
                            || (table ()
                                && gtk_widget_is_ancestor (
                                    focus, table ()->widget ())))
                           && this->key (key, modifiers);
                  },
                .capture = true,
                .event =
                    [this] (GdkEvent *event)
                  {
                    if (_acknowledge (feedback.get (), event))
                      return true;
                    const auto capture = commands.capture;
                    return capture && capture (event);
                  } });
  bind_input (gtk_window_get_child (host.get ()),
              { .key = [this] (guint key, GdkModifierType modifiers)
                  {
                    return this->key (key, modifiers)
                           || (shown.key && shown.key (key, modifiers));
                  } });
  closer = gtk::connect (host.get (), "close-request",
                         [this]
                           {
                             leave ({});
                             return true;
                           });
  if (!views.empty ())
    show (views.front ()->name);
  gtk_window_present (host.get ());
  for (const auto *p : setup.parts)
    if (p->start)
      try
        {
          services.push_back (p->start (*this));
        }
      catch (const std::exception &error)
        {
          report (error.what (), severity::error);
        }
  if (setup.initial && setup.initial->view == opening::darkroom)
    provisional = collection.generation ();
  if (requery)
    restore_selection ();
  if (setup.bus)
    try
      {
        clients = std::make_unique<desktop_automation> (*this, *setup.bus);
      }
    catch (const std::exception &error)
      {
        report (error.what (), severity::error);
      }
  std::ignore = opening_window.release ();
}

void
desk::restore_selection ()
{
  try
    {
      if (!selection)
        selection.emplace (database);
      if (!loading_original ())
        selection->restore (collection);
    }
  catch (const std::exception &error)
    {
      report (std::string (_ ("cannot restore selection")) + " - "
                  + error.what (),
              severity::warning);
    }
}

desk::~desk ()
{
  if (host)
    finish ();
  board.wait ();
}

// GTK's destroy-with-parent follows finalization. a file chooser can keep
// the parent alive, leaving an open share sheet able to send
static void
_close_dialogs (GtkWindow *parent)
{
  auto *windows = gtk_window_get_toplevels ();
  std::vector<gtk::owned<GtkWindow>> children;
  for (guint i = 0; i < g_list_model_get_n_items (windows); ++i)
    {
      gtk::owned<GtkWindow> child (
          GTK_WINDOW (g_list_model_get_item (windows, i)));
      if (gtk_window_get_transient_for (child.get ()) == parent
          && gtk_window_get_destroy_with_parent (child.get ()))
        children.push_back (std::move (child));
    }
  for (auto &child : children)
    {
      _close_dialogs (child.get ());
      gtk_window_destroy (child.get ());
    }
}

// GTK can keep the window longer, for an open file dialog or a launcher
void
desk::let_go ()
{
  auto *window = host.get ();
  host = {};
  closer = {};
  switch_links.clear ();
  clear_toolbar ();
  for (const auto &r : shell.regions)
    {
      if (r.handle)
        unbind_input (r.handle);
      if (r.border)
        unbind_input (r.border);
    }
  unbind_input (gtk_window_get_child (window));
  unbind_input (GTK_WIDGET (window));
  gtk_window_set_child (window, nullptr);
}

// with the window still there
void
desk::finish ()
{
  closing = true;
  if (clients)
    clients->stop ();
  board.stop ();
  listener.reset ();
  collection.observe ({});
  commands.changed = {};
  log.changed = {};
  preparing.reset ();
  if (profile)
    profile->cancel ();
  profile.reset ();
  auto *window = host.get ();
  _close_dialogs (window);
  remember_sizes ();
  unmount ();
  services.clear ();
  pending = {};
  screen.reset ();
  utilities.reset ();
  let_go ();
  gtk_window_destroy (window);
  if (selection && !loading_original ())
    (void)queue.submit (
        [saved = std::move (*selection),
         selected = collection.selection ()] (std::stop_token)
          {
            try
              {
                saved.save (selected);
              }
            catch (const std::exception &error)
              {
                g_printerr ("darktable: %s - %s\n",
                            _ ("cannot save selection"), error.what ());
              }
          });
  (void)queue.submit (
      [write = settings ().final_save ()] (std::stop_token)
        {
          try
            {
              write ();
            }
          catch (const std::exception &error)
            {
              g_printerr ("darktable: %s\n", error.what ());
            }
        });
}

static const char *
_name (panel_side side)
{
  static constexpr std::array names{
    "left", "right", "bottom", "header", "top_toolbar", "bottom_toolbar"
  };
  return names[unsigned (side)];
}

void
desk::remember_sizes ()
{
  auto &s = settings ();
  if (spec && !spec->bare)
    for (auto side :
         { panel_side::left, panel_side::right, panel_side::bottom })
      s.set_text ("layout/" + current,
                  std::string (_name (side))
                      + (side == panel_side::bottom ? "_height" : "_width"),
                  std::to_string (shell.size (side)));
  const bool maximized = gtk_window_is_maximized (host.get ());
  s.set_text ("layout", "maximized", maximized ? "1" : "0");
  if (maximized || gtk_window_is_fullscreen (host.get ()))
    return;
  int width, height;
  gtk_window_get_default_size (host.get (), &width, &height);
  if (width > 0)
    s.set_text ("layout", "width", std::to_string (width));
  if (height > 0)
    s.set_text ("layout", "height", std::to_string (height));
}

void
desk::arrange_sides ()
{
  if (shown.editor && !alone)
    shown.editor->mask_sides (side_visible (panel_side::left),
                              side_visible (panel_side::right));
  for (auto side : panel_sides)
    shell.show (side, side_visible (side));
  shell.controls (spec && !spec->bare
                  && settings ().text ("layout/" + current, "borders", "1")
                         == "1");
}

bool
desk::side_visible (panel_side side) const
{
  return spec && !spec->bare && !alone
         && settings ().text ("layout/" + current, _name (side), "1") == "1";
}

void
desk::show_side (panel_side side, bool visible)
{
  if (!spec || spec->bare || visible == side_visible (side))
    return;
  const auto group = "layout/" + current;
  if (!visible
      && std::ranges::none_of (
          panel_sides,
          [&] (auto other) { return other != side && side_visible (other); }))
    {
      hide_all (true);
      return;
    }
  if (alone)
    {
      // showing one panel while collapsed starts a new arrangement
      for (auto other : panel_sides)
        settings ().set_text (group, _name (other), "0");
      settings ().set_text (group, "collapsed", "0");
      alone = false;
    }
  settings ().set_text (group, _name (side), visible ? "1" : "0");
  if (side == panel_side::top_toolbar)
    changed ();
  arrange_sides ();
  toolbar_state ();
}

void
desk::toggle_border (panel_side outer)
{
  auto side = outer;
  if (outer == panel_side::header || outer == panel_side::bottom)
    {
      const auto inner = outer == panel_side::header
                             ? panel_side::top_toolbar
                             : panel_side::bottom_toolbar;
      if (side_visible (outer) == side_visible (inner))
        side = inner;
    }
  show_side (side, !side_visible (side));
}

void
desk::toggle_controls ()
{
  const auto group = "layout/" + current;
  settings ().set_text (group, "borders",
                        settings ().text (group, "borders", "1") == "1" ? "0"
                                                                        : "1");
  arrange_sides ();
}

void
desk::hide_all (bool hidden)
{
  if (!spec || spec->bare || alone == hidden)
    return;
  settings ().set_text ("layout/" + current, "collapsed", hidden ? "1" : "0");
  alone = hidden;
  arrange_sides ();
}

void
desk::leave (std::function<void ()> then)
{
  if (!host || std::exchange (closing, true))
    return;
  leave_view (
      [this, then = std::move (then)]
        {
          // the last window can disappear before a worker publishes its result
          auto *app = G_APPLICATION (gtk_window_get_application (host.get ()));
          g_application_hold (app);
          auto keep
              = std::shared_ptr<GApplication> (app, g_application_release);
          finish ();
          auto release = [keep, then]
            {
              if (then)
                then ();
            };
          board.drain (
              [this, release]
                {
                  if (clients)
                    clients->drain (release);
                  else
                    release ();
                });
        });
}

void
desk::leave_view (std::function<void ()> then)
{
  preparing.reset ();
  if (commands.cancel)
    commands.cancel ();
  if (shown.editor)
    return shown.editor->leave (
        [this, then = std::move (then)] (const std::string &reason)
          { finish_leave (reason, then); });
  finish_leave (shown.leave ? shown.leave () : std::string (),
                std::move (then));
}

void
desk::finish_leave (const std::string &reason, std::function<void ()> then)
{
  if (reason.empty ())
    return then ();
  // a job can ask a separate question on the window while we wait
  ask (shown.widget,
       (reason + "\n\n" + _ ("the last changes are not in the catalog"))
           .c_str (),
       { { _ ("leave without saving"), then },
         { _ ("try again"), [this, then] { leave_view (then); } } },
       [this]
         {
           closing = false;
           if (shown.editor)
             shown.editor->resume_saving ();
         });
}

bool
desk::show (std::string_view name)
{
  preparing.reset ();
  if (!host || closing || name == current)
    return host && !closing;
  const auto next = std::ranges::find_if (views, [&] (const auto *v)
                                            { return name == v->name; });
  if (next == views.end ())
    return false;
  const auto *view = *next;
  auto enter = [this, view] (view_spec::builder build)
    {
      leave_view (
          [this, view, build = std::move (build)]
            {
              try
                {
                  mount (build (*this), *view);
                }
              catch (const std::exception &error)
                {
                  if (shown.editor)
                    shown.editor->resume_saving ();
                  report (error.what (), severity::warning);
                }
            });
      return current == view->name
             || (shown.editor && shown.editor->leaving ());
    };
  if (const auto *build = std::get_if<view_spec::builder> (&view->build))
    return enter (*build);
  preparing = std::make_shared<view_spec::enter> (std::move (enter));
  return std::get<view_spec::preflight> (view->build) (
      *this,
      [weak = std::weak_ptr (preparing)] (view_spec::builder build)
        {
          const auto open = weak.lock ();
          return open && (*open) (std::move (build));
        });
}

void
desk::mount (view_instance next, const view_spec &view)
{
  cancel_dialog (GTK_WIDGET (host.get ()));
  remember_sizes ();
  const bool left_editor = shown.editor != nullptr;
  unmount ();
  spec = &view;
  current = view.name;
  shown = std::move (next);
  if (clients)
    clients->show_view ();
  if (left_editor)
    {
      collection.leave_editor ();
      refresh_collection (true);
    }
  gtk_widget_set_vexpand (shown.widget, true);
  gtk_box_append (middle, shown.widget);
  const auto group = "layout/" + current;
  alone = settings ().text (group, "collapsed") == "1";
  const bool dark = current == "darkroom";
  const auto restore = [&] (panel_side side, const char *key, int initial)
    {
      const auto value = settings ().text (group, key);
      shell.set_size (side, std::atoi (value.c_str ()), initial);
    };
  restore (panel_side::left, "left_width", dark ? 296 : 295);
  restore (panel_side::right, "right_width", dark ? 289 : 271);
  restore (panel_side::bottom, "bottom_height", 120);
  if (view.bare)
    arrange_sides ();
  else
    utilities->open (current);
  switch_views ();
  toolbar ();
  if (!gtk_widget_grab_focus (shown.widget))
    gtk_widget_grab_focus (shell.center);
  changed ();
}

// the panels can refer to the view, so they go first
void
desk::unmount ()
{
  clear_toolbar ();
  utilities->close ();
  collection.hover ({});
  strip = nullptr;
  auto last = std::exchange (shown, {});
  if (last.widget)
    gtk_box_remove (middle, last.widget);
}

bool
desk::open (version_id photo)
{
  if (!host || closing
      || !collection.focus ({ collection.generation (), photo })
      || !show ("darkroom"))
    return false;
  if (shown.update)
    shown.update ();
  return collection.anchor () == photo;
}

browse_targets
desk::targets (bool include_group) const
{
  const auto image = shown.editor ? shown.editor->current () : nullptr;
  const bool pointer = setup.settings.get (prefer_hover);
  if (shown.table && shown.table->view ().comparing ())
    {
      const auto generation = collection.generation ();
      if (pointer && collection.hovering ())
        return collection.target ({ generation, *collection.hovering () },
                                  include_group);
      if (shown.table->view ().layout == board_layout::preview
          && !shown.table->rows ().empty ())
        return collection.target (
            { generation, shown.table->rows ().front ().id }, include_group);
      if (!pointer)
        {
          if (const auto id = shown.table->culling_selection ())
            return collection.target ({ generation, *id }, include_group);
          return { generation, {} };
        }
      browse_targets current{ generation, {} };
      for (const auto &row : shown.table->rows ())
        current.versions.append_range (
            collection.target ({ generation, row.id }, include_group)
                .versions);
      return current;
    }
  if (pointer && collection.hovering ())
    return collection.freeze (include_group);
  if (image)
    return { collection.generation (), { image->document.version ().id } };
  if (shown.editor
      || (current == "lighttable" && collection.selection ().empty ()))
    return { collection.generation (), {} };
  return collection.freeze (include_group, pointer);
}

bool
desk::run (const action_spec &action, std::optional<instance_id> module)
{
  if (!host)
    return false;
  const action_call call{ *this, targets (), module };
  if (!action.available (current)
      || (action.enabled && !action.enabled (call)))
    return false;
  // an action can close its own view
  const auto work = action.run;
  try
    {
      work (call);
    }
  catch (const std::exception &error)
    {
      report (error.what (), severity::error);
    }
  if (host)
    toolbar_state ();
  return true;
}

bool
desk::run (std::string_view name)
{
  const auto action = commands.find (name);
  return action && run (*action);
}

bool
desk::key (guint key, GdkModifierType modifiers)
{
  auto *focus = gtk_window_get_focus (host.get ());
  if (GTK_IS_EDITABLE (focus) || GTK_IS_TEXT_VIEW (focus))
    return false;
  const bool center = !focus || focus == shell.center
                      || gtk_widget_is_ancestor (focus, shell.center);
  if (!center
      && (key == GDK_KEY_Tab
          || ((key == GDK_KEY_Return || key == GDK_KEY_space)
              && !(table ()
                   && gtk_widget_is_ancestor (focus, table ()->widget ())))))
    return false;
  return shortcut (key, modifiers);
}

bool
desk::shortcut (guint key, GdkModifierType modifiers)
{
  if (const auto dispatch = commands.dispatch)
    return dispatch ({ { inputs::kind::key, key, 0, unsigned (modifiers) },
                       inputs::phase::press });
  const auto action = commands.match ({ key, modifiers }, current);
  return action && run (*action);
}

static void
_clear (GtkBox *box)
{
  while (auto *child = gtk_widget_get_first_child (GTK_WIDGET (box)))
    gtk_box_remove (box, child);
}

void
desk::switch_views ()
{
  switch_links.clear ();
  _clear (switcher);
  std::vector<menu_action> others;
  const char *label = _ ("other");
  bool selected = false;
  for (const auto *view : views)
    {
      const std::string name = view->name;
      const auto activate = [this, name] { run ("view/" + name); };
      if (name == "lighttable" || name == "darkroom")
        {
          auto *button = gtk_button_new_with_label (_ (view->label));
          gtk_box_append (switcher, button);
          switch_links.push_back (gtk::connect (button, "clicked", activate));
          gtk_widget_set_focus_on_click (button, false);
          gtk_label_set_ellipsize (
              GTK_LABEL (gtk_button_get_child (GTK_BUTTON (button))),
              PANGO_ELLIPSIZE_END);
          if (current == name)
            gtk_widget_add_css_class (button, "current");
          gtk_box_append (switcher, gtk_label_new ("|"));
        }
      else
        {
          others.push_back ({ _ (view->label), activate });
          if (name == current)
            {
              label = _ (view->label);
              selected = true;
            }
        }
    }
  if (others.empty ())
    {
      if (auto *child = gtk_widget_get_last_child (GTK_WIDGET (switcher)))
        gtk_box_remove (switcher, child);
      return;
    }
  auto *button = gtk_button_new ();
  auto *row = GTK_BOX (gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 4));
  auto *title = gtk_label_new (label);
  gtk_label_set_ellipsize (GTK_LABEL (title), PANGO_ELLIPSIZE_END);
  gtk_widget_set_size_request (GTK_WIDGET (row), 126, -1);
  gtk_widget_set_hexpand (title, true);
  gtk_widget_set_hexpand (button, false);
  gtk_label_set_xalign (GTK_LABEL (title), 0);
  gtk_box_append (row, title);
  gtk_box_append (row, gtk_image_new_from_icon_name ("pan-down-symbolic"));
  gtk_button_set_child (GTK_BUTTON (button), GTK_WIDGET (row));
  gtk_widget_set_focus_on_click (button, false);
  if (selected)
    gtk_widget_add_css_class (button, "current");
  switch_links.push_back (gtk::connect (button, "clicked",
                                        [button, others = std::move (others)]
                                          { popup_menu (button, others); }));
  gtk_box_append (switcher, button);
}

void
desk::show_options (std::string_view name)
{
  for (const auto &[action, button] : buttons)
    if (action->name == name && action->options)
      {
        const auto build = action->options;
        const gtk::weak<GtkWidget> anchor = button;
        close_options ();
        auto *launcher = anchor.get ();
        if (!host || closing || action_options.popup || !launcher
            || gtk_widget_get_root (launcher) != GTK_ROOT (host.get ()))
          return;
        auto *content = build (*this);
        if (!content)
          return;
        auto *popup = GTK_POPOVER (gtk_popover_new ());
        action_options.popup = gtk::hold (popup);
        action_options.previous_focus = gtk_window_get_focus (host.get ());
        gtk_popover_set_position (popup, GTK_POS_TOP);
        gtk_popover_set_child (popup, content);
        gtk_widget_set_parent (GTK_WIDGET (popup), launcher);
        bind_input (GTK_WIDGET (popup),
                    { .key = [this] (guint key, GdkModifierType mods)
                        { return this->key (key, mods); } });
        action_options.links.push_back (
            gtk::connect (popup, "closed", [this] { close_options (); }));
        action_options.links.push_back (
            gtk::connect (launcher, "unmap", [this] { close_options (); }));
        gtk_popover_popup (popup);
        return;
      }
}

void
desk::close_options ()
{
  auto [popup, previous_focus, links] = std::exchange (action_options, {});
  if (!popup)
    return;
  links.clear ();
  auto *widget = GTK_WIDGET (popup.get ());
  const gtk::weak<GtkWidget> launcher = gtk_widget_get_parent (widget);
  unbind_input (widget);
  gtk_popover_popdown (popup.get ());
  if (gtk_widget_get_parent (widget))
    gtk_widget_unparent (widget);

  auto *window = host.get ();
  if (!window || closing || action_options.popup)
    return;
  // GTK can still report the detached child or its launcher during dismissal
  if (auto *focus = gtk_window_get_focus (window);
      focus && focus != launcher.get ()
      && gtk_widget_get_root (focus) == GTK_ROOT (window)
      && gtk_widget_get_mapped (focus))
    return;
  auto *prior = previous_focus.get ();
  if (prior && gtk_widget_get_root (prior) == GTK_ROOT (window)
      && gtk_widget_get_mapped (prior) && gtk_widget_is_sensitive (prior)
      && gtk_widget_grab_focus (prior))
    return;
  gtk_widget_grab_focus (shell.center);
}

void
desk::clear_toolbar ()
{
  close_options ();
  for (const auto &[action, button] : buttons)
    if (action->options)
      unbind_input (button);
  bar_links.clear ();
  buttons.clear ();
}

void
desk::toolbar ()
{
  if (!host)
    return;
  clear_toolbar ();
  for (auto *bar : bars)
    _clear (bar);
  for (const auto &action : commands.list (current))
    {
      if (!action->place || unsigned (*action->place) >= bars.size ())
        continue;
      const auto start = [this, weak = std::weak_ptr (action)]
        {
          if (const auto a = weak.lock ())
            run (*a);
        };
      const auto *label = _ (action->label.c_str ());
      GtkWidget *button;
      if (action->icon)
        button = (action->active ? toggle_button : icon_button) (
            label,
            [paint = action->icon] (const paint_context &ctx)
              {
                const double size = std::min (ctx.width, ctx.height) * .66;
                cairo_translate (ctx.cr, (ctx.width - size) / 2,
                                 (ctx.height - size) / 2);
                cairo_scale (ctx.cr, size, size);
                cairo_set_line_width (ctx.cr, 1.2 / size);
                paint (ctx);
              });
      else
        button = action->active ? gtk_toggle_button_new_with_label (label)
                                : gtk_button_new_with_label (label);
      gtk_widget_set_focus_on_click (button, false);
      gtk::attach<shortcut_target> (button, action->name);
      if (const auto key = commands.first_key (action->name, current))
        {
          g_autofree char *keys
              = gtk_accelerator_get_label (key->key, key->modifiers);
          gtk_widget_set_tooltip_text (
              button,
              (std::string (_ (action->label.c_str ())) + " (" + keys + ")")
                  .c_str ());
        }
      if (action->options)
        bind_input (button,
                    { .secondary = [this, name = action->name] (pointer_sample)
                        { show_options (name); } });
      bar_links.push_back (gtk::connect (button, "clicked", start));
      gtk_box_append (bars[unsigned (*action->place)], button);
      buttons.emplace_back (action, button);
    }
  auto *more = gtk_button_new_from_icon_name ("open-menu-symbolic");
  gtk_widget_set_tooltip_text (more, _ ("menu"));
  bar_links.push_back (gtk::connect (
      more, "clicked",
      [this, more]
        {
          std::vector<menu_action> entries;
          for (const auto &action :
               commands.list (current, action_place::menu))
            {
              if (action->enabled && !action->enabled ({ *this, targets () }))
                continue;
              std::string label = _ (action->label.c_str ());
              if (action->active && action->active (*this))
                label = "✓ " + label;
              entries.push_back ({ std::move (label),
                                   [this, weak = std::weak_ptr (action)]
                                     {
                                       if (const auto a = weak.lock ())
                                         run (*a);
                                     } });
            }
          popup_menu (more, std::move (entries));
        }));
  gtk_widget_set_focus_on_click (more, false);
  gtk_box_append (bars[unsigned (action_place::toolbar_end)], more);
  toolbar_state ();
}

void
desk::toolbar_state ()
{
  for (const auto &[action, button] : buttons)
    {
      if (action->active)
        gtk_toggle_button_set_active (GTK_TOGGLE_BUTTON (button),
                                      action->active (*this));
      if (action->enabled)
        gtk_widget_set_sensitive (button,
                                  action->enabled ({ *this, targets () }));
    }
}

void
desk::changed ()
{
  if (pending || !host)
    return;
  pending = gtk::idle (
      [this]
        {
          if (!host)
            return;
          if (auto *tiles = table ())
            tiles->mark ();
          if (strip && shown.table)
            strip->mark ();
          // the update can move to another view
          if (const auto update = shown.update)
            update ();
          utilities->update ();
          toolbar_state ();
          if (clients)
            clients->update ();
        },
      G_PRIORITY_DEFAULT);
}

void
desk::filter (browse_query next)
{
  auto rows = collect (database, next, decode_edit);
  filter (std::move (next), std::move (rows), {});
}

void
desk::filter (browse_query next, std::vector<browse_row> rows,
              std::optional<version_id> anchor)
{
  auto mode = browse_mode::collection;
  if (const auto target = collection.edit_target ();
      editor () && target && !anchor
      && (std::ranges::find (rows, *target, &browse_row::id) != rows.end ()
          || find_version (database, *target)))
    mode = browse_mode::editing;
  collection.accept (std::move (next), std::move (rows), anchor, mode);
  if (auto *tiles = table ())
    tiles->refresh ();
  if (strip && shown.table)
    strip->refresh ();
}

void
desk::refresh_collection (bool saved)
{
  if (requery && requery (saved))
    return;
  if (!saved)
    filter (collection.filter ());
}

thumb_table::loader
desk::thumbnails (bool detect, thumbnail_kind kind) const
{
  return [path = setup.catalog, engine = execution, output = screen->output (),
          detect, kind, filters = preferred_filters (settings ())] (
             const browse_page &row, int size, std::stop_token stop)
    {
      auto store = catalog_store::read_only (path);
      auto ticket = capture_thumbnail (store, row, 0, kind,
                                       std::ceil (size * output.scale),
                                       output.device, detect, filters);
      return render_thumbnail (std::move (ticket), stop, engine);
    };
}

void
desk::refresh_display ()
{
  if (auto *tiles = table ())
    tiles->set_loader (thumbnails (tiles->view ().detect));
  if (strip && shown.table)
    strip->set_loader (thumbnails ());
  if (shown.display)
    shown.display ();
  utilities->display ();
}

void
desk::set_engine (std::shared_ptr<render_dispatch> next)
{
  execution = std::move (next);
  if (clients)
    clients->set_engine ();
  if (auto *room = editor ())
    room->set_engine (execution);
  if (screen)
    refresh_display ();
}

void
desk::set_monitor (bound_target next, display_profile_source primary,
                   display_profile_source secondary, const std::string &file)
{
  if (profile)
    profile->cancel ();
  profile.reset ();
  source = primary;
  secondary_source = secondary;
  prefer (std::move (next));
  if (file.empty ())
    return;
  profile = queue.submit (
      [file, settings = preference.settings] (
          std::stop_token) mutable -> std::optional<bound_target>
        {
          settings.type = DT_COLORSPACE_FILE;
          try
            {
              auto target = files::bind_profile (settings, file);
              if (target.model == color_model::rgb)
                return target;
            }
          catch (const std::invalid_argument &)
            {
            }
          return {};
        },
      loaded_profile.remote ());
}

void
desk::accept_profile ()
{
  auto ready = take_finished (profile);
  if (!ready || !host)
    return;
  if (auto target = ready->get ())
    prefer (std::move (*target));
  else
    {
      g_autofree char *text = g_strdup_printf (
          _ ("display profile file `%s' is unusable, using the system's "
             "display profile"),
          settings ().text ("ui_last", "display_profile_file").c_str ());
      report (text, severity::warning);
    }
}

void
desk::prefer (bound_target next)
{
  preference = std::move (next);
  if (!screen)
    return;
  const auto previous = screen->output ();
  screen->prefer (preference, source);
  // the second window can still need a new preference on a managed primary
  if (previous == screen->output () && editor ())
    editor ()->set_monitor (preference, secondary_source);
}

module_hooks
desk::modules ()
{
  module_hooks hooks{
    [this] (instance_id id)
      {
        std::vector<menu_action> entries;
        for (const auto &action :
             commands.list (current, action_place::module))
          if (!action->enabled || action->enabled ({ *this, targets (), id }))
            entries.push_back ({ _ (action->label.c_str ()),
                                 [this, id, weak = std::weak_ptr (action)]
                                   {
                                     if (const auto a = weak.lock ())
                                       run (*a, id);
                                   } });
        return entries;
      },
    [this] (GtkBox *header, instance_id id)
      {
        for (const auto *p : setup.parts)
          if (p->header)
            p->header (*this, header, id);
      }
  };
  hooks.current_photo = [this] (session_id session, version_id id)
    { return collection.current ({ session.value, id }); };
  hooks.monitor = [this] { return output ().device; };
  hooks.toast = [this] (const auto &text) { toast (text); };
  return hooks;
}

void
desk::change_settings (const std::function<void (settings_store &)> &edit)
{
  auto &s = settings ();
  const auto before = s.capture ();
  const auto read = [&] (const settings_spec &group)
    {
      std::vector<std::string> values;
      for (const auto &any : group.values)
        std::visit ([&] (const auto *v)
                      { values.push_back (s.text (v->group, v->key)); }, any);
      return values;
    };
  std::vector<std::pair<const settings_spec *, std::vector<std::string>>>
      groups;
  for (const auto *p : setup.parts)
    for (const auto &group : p->settings)
      groups.emplace_back (&group, read (group));
  std::vector<const settings_spec *> applied;
  try
    {
      edit (s);
      for (const auto &[group, values] : groups)
        if (group->apply && read (*group) != values)
          {
            applied.push_back (group);
            group->apply (*this);
          }
      s.save ();
    }
  catch (...)
    {
      s.restore (*before);
      for (const auto *group : applied)
        try
          {
            group->apply (*this);
          }
        catch (const std::exception &error)
          {
            report (error.what (), severity::error);
          }
      throw;
    }
  changed ();
}

void
desk::help (const char *page) const
{
  auto *launcher = gtk_uri_launcher_new (
      (std::string (manual_url) + (page ? page : "")).c_str ());
  gtk_uri_launcher_launch (launcher, host.get (), nullptr, nullptr, nullptr);
  g_object_unref (launcher);
}

void
desk::close ()
{
  if (host)
    gtk_window_close (host.get ());
}

bool
desk::busy () const
{
  return pending || profile || board.busy ()
         || (clients && clients->draining ()) || (shown.busy && shown.busy ())
         || (table () && table ()->busy ());
}
}
