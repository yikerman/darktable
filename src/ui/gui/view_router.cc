/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ui/gui/view_router.hpp"
#include "catalog/library.h"
#include "ui/gui/desktop/input.h"
#include "ui/gui/preferences_dialogs.hpp"
#include "ui/views/darkroom.hpp"

#include <algorithm>
#include <cmath>
#include <glib/gi18n.h>
#include <utility>

namespace dt
{
constexpr char manual[]
    = "https://docs.darktable.org/usermanual/development/en/";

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

desk::desk (GtkApplication *app, options options)
    : setup (std::move (options)), database (_open (setup.catalog)),
      preference (bind_target ({ DT_COLORSPACE_LIN_REC709, "",
                                 DT_INTENT_RELATIVE_COLORIMETRIC, 0,
                                 DT_HDR_REFERENCE_WHITE_NITS })),
      host (open_window (app, "darktable"))
{
  g_object_add_weak_pointer (G_OBJECT (host),
                             reinterpret_cast<gpointer *> (&host));
  report (setup.notice, severity::warning);
  auto &stored = settings ();
  if (!stored.problem ().empty ())
    report (std::string (_ ("cannot read the preferences")) + " - "
                + stored.problem (),
            severity::error);
  gtk_window_set_default_size (
      host,
      std::max (640,
                std::atoi (stored.text ("layout", "width", "1160").c_str ())),
      std::max (400,
                std::atoi (stored.text ("layout", "height", "760").c_str ())));
  if (stored.text ("layout", "maximized") == "1")
    gtk_window_maximize (host);

  middle = GTK_BOX (gtk_box_new (GTK_ORIENTATION_VERTICAL, 0));
  shell = show_workspace (host, GTK_WIDGET (middle));
  strips = GTK_BOX (
      g_object_ref_sink (gtk_box_new (GTK_ORIENTATION_VERTICAL, 0)));
  auto *status = GTK_BOX (gtk_box_new (GTK_ORIENTATION_VERTICAL, 3));
  gtk_widget_set_hexpand (GTK_WIDGET (status), true);
  gtk_box_append (status, job_list (board));
  gtk_box_append (status, message_bar (log));
  gtk_box_append (shell.bottom, GTK_WIDGET (status));
  utilities = std::make_unique<panel_host> (
      *this, stored, std::array{ shell.left, shell.right, strips });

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
                [name] (const action_call &c) { c.host.show (name); },
                {},
                view.keys,
                action_place::toolbar,
                -1000 + view.position,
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
      host, preference,
      [this] (const display_output &previous)
        {
          const auto &next = screen->output ();
          if (next.device != previous.device || next.scale != previous.scale)
            refresh_display ();
        });

  if (!recover_file_ops (database, notices).empty ())
    report (_ ("file operations need attention"), severity::warning);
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
              collection.revise (saved->version, saved->revision);
              // the tile of the photograph being edited waits until the editor
              // lets go
              const auto edited = editor () ? editor ()->current () : nullptr;
              if (auto *tiles = table ();
                  tiles
                  && !(edited
                       && edited->document.version ().id == saved->version))
                tiles->reload (saved->version);
            }
        });
  bind_input (GTK_WIDGET (host),
              { .key = [this] (guint key, GdkModifierType modifiers)
                  { return this->key (key, modifiers); } });
  g_signal_connect (host, "close-request",
                    G_CALLBACK (+[] (GtkWindow *window, desk *d) -> gboolean
                                  {
                                    if (!d->closing)
                                      {
                                        // GTK ignores a close within this
                                        // signal, so only a late answer closes
                                        // again
                                        const auto late
                                            = std::make_shared<bool> (false);
                                        d->leave (
                                            [d, window, late]
                                              {
                                                d->closing = true;
                                                if (*late)
                                                  gtk_window_close (window);
                                              });
                                        *late = true;
                                        if (!d->closing)
                                          return true;
                                      }
                                    d->finish ();
                                    return false;
                                  }),
                    this);
  if (!views.empty ())
    show (views.front ()->name);
  gtk_window_present (host);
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
}

desk::~desk ()
{
  listener.reset ();
  collection.observe ({});
  commands.changed = {};
  if (host)
    finish ();
  if (pending)
    g_source_remove (pending);
  screen.reset ();
  utilities.reset ();
  if (host)
    {
      unbind_input (GTK_WIDGET (host));
      g_signal_handlers_disconnect_by_data (host, this);
      g_object_remove_weak_pointer (G_OBJECT (host),
                                    reinterpret_cast<gpointer *> (&host));
      gtk_window_destroy (host);
    }
  g_object_unref (strips);
}

// with the window still there
void
desk::finish ()
{
  services.clear ();
  remember_sizes ();
  unmount ();
  try
    {
      settings ().save ();
    }
  catch (const std::exception &error)
    {
      g_printerr ("darktable: %s\n", error.what ());
    }
}

static const char *
_name (panel_side side)
{
  static constexpr const char *names[]{ "left", "right", "bottom" };
  return names[unsigned (side)];
}

// widths and visibility belong to the view, the size of the window to all of
// them
void
desk::remember_sizes ()
{
  if (!spec || spec->bare || alone)
    return;
  auto &s = settings ();
  for (const auto side : { panel_side::left, panel_side::right })
    {
      auto *box = side == panel_side::left ? shell.left : shell.right;
      if (const int n = shell.sidebar_width (box);
          shell.sidebar_visible (box) && n > 0)
        s.set_text ("layout/" + current, std::string (_name (side)) + "_width",
                    std::to_string (n));
    }
  const bool maximized = gtk_window_is_maximized (host);
  s.set_text ("layout", "maximized", maximized ? "1" : "0");
  if (maximized || gtk_window_is_fullscreen (host))
    return;
  int width, height;
  gtk_window_get_default_size (host, &width, &height);
  if (width > 0)
    s.set_text ("layout", "width", std::to_string (width));
  if (height > 0)
    s.set_text ("layout", "height", std::to_string (height));
}

// a side without panels takes no room
void
desk::arrange_sides ()
{
  const bool hidden = !spec || spec->bare || alone;
  for (const auto side : { panel_side::left, panel_side::right })
    {
      auto *box = side == panel_side::left ? shell.left : shell.right;
      const bool visible
          = !hidden && side_visible (side) && utilities->populated (side);
      if (visible && !shell.sidebar_visible (box))
        {
          const auto width = settings ().text (
              "layout/" + current, std::string (_name (side)) + "_width");
          shell.set_sidebar_width (
              box,
              std::max (120,
                        width.empty () ? 270 : std::atoi (width.c_str ())));
        }
      shell.show_sidebar (box, visible);
    }
  gtk_widget_set_visible (GTK_WIDGET (strips),
                          !hidden && side_visible (panel_side::bottom));
  gtk_widget_set_visible (GTK_WIDGET (shell.toolbar), !hidden);
  gtk_widget_set_visible (GTK_WIDGET (shell.bottom), !hidden);
}

bool
desk::side_visible (panel_side side) const
{
  return settings ().text ("layout/" + current, _name (side), "1") == "1";
}

void
desk::show_side (panel_side side, bool visible)
{
  if (!spec || spec->bare)
    return;
  remember_sizes ();
  if (visible)
    alone = false;
  settings ().set_text ("layout/" + current, _name (side),
                        visible ? "1" : "0");
  arrange_sides ();
  toolbar_state ();
}

void
desk::hide_all (bool hidden)
{
  if (!spec || spec->bare || alone == hidden)
    return;
  remember_sizes ();
  alone = hidden;
  arrange_sides ();
}

void
desk::leave (std::function<void ()> then)
{
  const auto reason = shown.leave ? shown.leave () : std::string ();
  if (reason.empty ())
    {
      then ();
      return;
    }
  ask (GTK_WIDGET (host),
       (reason + "\n\n" + _ ("the last changes are not in the catalog"))
           .c_str (),
       { { _ ("leave without saving"), then },
         { _ ("try again"), [this, then] { leave (then); } } });
}

bool
desk::show (std::string_view name)
{
  if (!host || name == current)
    return host;
  const auto next = std::ranges::find_if (views, [&] (const auto *v)
                                            { return name == v->name; });
  if (next == views.end ())
    return false;
  // a question about pending changes can be answered after this call
  leave (
      [this, view = *next]
        {
          try
            {
              mount (view->build (*this), *view);
            }
          catch (const std::exception &error)
            {
              report (error.what (), severity::warning);
            }
        });
  return current == name;
}

void
desk::mount (view_instance next, const view_spec &view)
{
  cancel_dialog (GTK_WIDGET (host));
  remember_sizes ();
  unmount ();
  alone = false;
  spec = &view;
  current = view.name;
  shown = std::move (next);
  gtk_widget_set_vexpand (shown.widget, true);
  gtk_box_append (middle, shown.widget);
  gtk_box_append (middle, GTK_WIDGET (strips));
  // hidden first, so that each view gets its own widths
  shell.show_sidebar (shell.left, false);
  shell.show_sidebar (shell.right, false);
  if (view.bare)
    arrange_sides ();
  else
    utilities->open (current);
  toolbar ();
  gtk_widget_grab_focus (shown.widget);
  changed ();
}

// the panels can refer to the view, so they go first
void
desk::unmount ()
{
  utilities->close ();
  strip = nullptr;
  if (gtk_widget_get_parent (GTK_WIDGET (strips)))
    gtk_box_remove (middle, GTK_WIDGET (strips));
  auto last = std::exchange (shown, {});
  if (last.widget)
    gtk_box_remove (middle, last.widget);
}

bool
desk::open (version_id photo)
{
  if (!collection.focus ({ collection.generation (), photo })
      || !show ("darkroom"))
    return false;
  if (shown.update)
    shown.update ();
  return collection.anchor () == photo;
}

browse_targets
desk::targets () const
{
  const auto image = shown.editor ? shown.editor->current () : nullptr;
  return image ? browse_targets{ collection.generation (),
                                 { image->document.version ().id } }
               : collection.freeze ();
}

void
desk::run (const action_spec &action, std::optional<instance_id> module)
{
  const action_call call{ *this, targets (), module };
  if (action.enabled && !action.enabled (call))
    return;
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
}

bool
desk::run (std::string_view name)
{
  const auto action = commands.find (name);
  if (!action || !action->available (current)
      || (action->enabled && !action->enabled ({ *this, targets () })))
    return false;
  run (*action);
  return true;
}

bool
desk::key (guint key, GdkModifierType modifiers)
{
  if (shown.key && shown.key (key, modifiers))
    return true;
  // outside the view it moves the focus
  if (auto *focus = gtk_window_get_focus (host);
      key == GDK_KEY_Tab && focus && focus != shown.widget
      && !gtk_widget_is_ancestor (focus, shown.widget))
    return false;
  const auto action = commands.match ({ key, modifiers }, current);
  if (!action || (action->enabled && !action->enabled ({ *this, targets () })))
    return false;
  run (*action);
  return true;
}

void
desk::toolbar ()
{
  if (!host)
    return;
  buttons.clear ();
  while (auto *child = gtk_widget_get_first_child (GTK_WIDGET (shell.toolbar)))
    gtk_box_remove (shell.toolbar, child);
  bool views = true;
  for (const auto &action : commands.list (current, action_place::toolbar))
    {
      if (std::exchange (views, action->position < 0) && !views)
        {
          auto *space = gtk_separator_new (GTK_ORIENTATION_VERTICAL);
          gtk_box_append (shell.toolbar, space);
        }
      const auto start = [this, weak = std::weak_ptr (action)]
        {
          if (const auto a = weak.lock ())
            run (*a);
        };
      auto *button
          = action->active
                ? gtk_toggle_button_new_with_label (_ (action->label.c_str ()))
                : gtk_button_new_with_label (_ (action->label.c_str ()));
      if (!action->keys.empty ())
        {
          g_autofree char *keys = gtk_accelerator_get_label (
              action->keys[0].key, action->keys[0].modifiers);
          gtk_widget_set_tooltip_text (button, keys);
        }
      files::clicked (button, start);
      gtk_box_append (shell.toolbar, button);
      buttons.emplace_back (action, button);
    }
  auto *space = gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 0);
  gtk_widget_set_hexpand (space, true);
  gtk_box_append (shell.toolbar, space);
  auto *more = gtk_button_new_from_icon_name ("open-menu-symbolic");
  gtk_widget_set_tooltip_text (more, _ ("menu"));
  files::clicked (
      more,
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
        });
  gtk_box_append (shell.toolbar, more);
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
  pending = g_idle_add_full (
      G_PRIORITY_DEFAULT,
      [] (gpointer data) -> gboolean
        {
          auto *d = static_cast<desk *> (data);
          d->pending = 0;
          if (!d->host)
            return G_SOURCE_REMOVE;
          if (auto *tiles = d->table ())
            tiles->mark ();
          // the update can move to another view
          if (const auto update = d->shown.update)
            update ();
          d->utilities->update ();
          d->toolbar_state ();
          return G_SOURCE_REMOVE;
        },
      this, nullptr);
}

void
desk::filter (browse_query next)
{
  collection.refresh (database, std::move (next));
  if (auto *tiles = table ())
    tiles->refresh ();
}

void
desk::refresh_collection ()
{
  filter (collection.filter ());
}

thumb_table::loader
desk::thumbnails () const
{
  return
      [path = setup.catalog, engine = execution, output = screen->output ()] (
          const browse_page &row, int size, std::stop_token stop)
    {
      auto store = catalog_store::read_only (path);
      auto ticket
          = capture_thumbnail (store, row, 0, thumbnail_kind::edited,
                               std::ceil (size * output.scale), output.device);
      return render_thumbnail (std::move (ticket), stop, engine);
    };
}

void
desk::refresh_display ()
{
  if (auto *tiles = table ())
    tiles->set_loader (thumbnails ());
  if (shown.display)
    shown.display ();
}

void
desk::set_engine (std::shared_ptr<render_dispatch> next)
{
  execution = std::move (next);
  if (screen)
    refresh_display ();
}

void
desk::set_monitor (bound_target next)
{
  preference = std::move (next);
  if (!screen)
    return;
  screen->prefer (preference);
  refresh_display ();
}

module_hooks
desk::modules ()
{
  return {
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
      (std::string (manual) + (page ? page : "")).c_str ());
  gtk_uri_launcher_launch (launcher, host, nullptr, nullptr, nullptr);
  g_object_unref (launcher);
}

void
desk::close ()
{
  if (host)
    gtk_window_close (host);
}

bool
desk::busy () const
{
  return pending || board.busy () || (shown.busy && shown.busy ())
         || (table () && table ()->busy ());
}
}
