/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "session/catalog_history.hpp"
#include "ui/dtgtk/thumbtable.hpp"
#include "ui/gui/actions.hpp"
#include "ui/gui/display.hpp"
#include "ui/gui/workspace.hpp"
#include "ui/libs/backgroundjobs.hpp"
#include "ui/libs/modulegroups.hpp"
#include "ui/libs/utility.hpp"

#include <variant>

namespace dt
{
class darkroom;
class desktop_automation;

inline constexpr char manual_url[]
    = "https://docs.darktable.org/usermanual/development/en/";

// built when the view is shown, dropped when it is left
struct view_instance
{
  GtkWidget *widget;
  std::shared_ptr<void> owner{};
  // store what is pending. the text says why it could not be stored
  std::function<std::string ()> leave{};
  std::function<void ()>
      update{}; // the collection, selection or current photograph changed
  std::function<void ()>
      display{}; // the window has another monitor, profile or engine
  std::function<bool (guint, GdkModifierType)> key{}; // unhandled by widgets
  std::function<bool ()> busy{};
  darkroom *editor = nullptr;
  thumb_table *table = nullptr;
  GtkWidget *tools = nullptr; // borrowed by a utility panel until unmount
};

struct view_spec
{
  using builder = std::function<view_instance (desk &)>;
  // a device check runs before leaving the current view. a later navigation
  // revokes the one-shot permission to enter
  using enter = std::function<bool (builder)>;
  using preflight = std::function<bool (desk &, enter)>;

  const char *name, *label;
  int position; // in the switcher
  std::variant<builder, preflight> build;
  std::vector<accelerator> keys{};
  bool bare = false;          // without panels and bars
  const char *help = nullptr; // below the root of the user manual
};

// what one CMake fragment adds to the desktop. see dt_part in
// cmake/desktop.cmake
struct part
{
  std::vector<panel_spec> panels{};
  std::vector<view_spec> views{};
  std::vector<action_spec> actions{};
  std::vector<settings_spec> settings{};
  // a service of the open catalog. dropped before the catalog closes
  std::function<std::shared_ptr<void> (desk &)> start{};
  // once per header of a module, which is built again after a structural
  // change
  std::function<void (desk &, GtkBox *header, instance_id)> header{};
};

// generated for each executable that names dt_desktop()
std::span<const part *const> desktop_parts ();

// one open catalog with its window. it owns the collection with the current
// photograph, browse().anchor(). every panel and view follows that one
class desk
{
public:
  struct opening
  {
    std::filesystem::path roll;
    enum destination
    {
      lighttable,
      darkroom
    } view = lighttable;
  };
  struct options
  {
    std::filesystem::path catalog;
    settings_store
        &settings; // outlives the desk and is shared by all catalogs
    std::span<const part *const> parts;
    std::function<void (std::filesystem::path)>
        reopen{};         // close this catalog and open that one
    std::string notice{}; // from prepare_catalog
    bool startup = true;
    GDBusConnection *bus = nullptr;
    std::optional<opening> initial{};
  };

  desk (GtkApplication *app, options setup);
  ~desk ();
  desk (const desk &) = delete;

  GtkWindow *
  window () const
  {
    return host.get ();
  }
  settings_store &
  settings () const
  {
    return setup.settings;
  }
  catalog_store &
  store ()
  {
    return database;
  }
  edit_events &
  events ()
  {
    return notices;
  }
  catalog_history &
  history ()
  {
    return changes;
  }
  work_queue &
  workers ()
  {
    return queue;
  }
  browse_session &
  browse ()
  {
    return collection;
  }
  job_board &
  jobs ()
  {
    return board;
  }
  message_log &
  messages ()
  {
    return log;
  }
  action_list &
  actions ()
  {
    return commands;
  }
  panel_host &
  panels ()
  {
    return *utilities;
  }
  const options &
  opened () const
  {
    return setup;
  }

  const std::string &
  view () const
  {
    return current;
  }
  // false if the present view has to stay for now. it then asks the user
  bool show (std::string_view name);
  bool open (version_id photo); // in the darkroom
  bool
  loading_original () const
  {
    return provisional == collection.generation ();
  }
  void restore_selection ();
  darkroom *
  editor () const
  {
    return shown.editor;
  }
  thumb_table *
  table () const
  {
    return shown.table ? shown.table : strip;
  }
  GtkWidget *
  view_tools () const
  {
    return shown.tools;
  }
  void
  set_filmstrip (thumb_table *table)
  {
    strip = table;
  }

  // the photographs an action would get
  browse_targets targets (bool include_group = true) const;
  bool
  run (std::string_view action); // false if it is unknown or not available now
  bool run (const action_spec &action, std::optional<instance_id> module = {});
  void filter (browse_query next);
  void filter (browse_query next, std::vector<browse_row> rows,
               std::optional<version_id> anchor);
  // a collection service can reissue an in-flight query or defer changes until
  // editor exit
  void
  on_refresh (std::function<bool (bool saved)> refresh)
  {
    requery = std::move (refresh);
  }
  void show_options (std::string_view action);
  bool shortcut (guint key, GdkModifierType modifiers);
  void changed (); // refresh panels and view once, soon
  void
  report (const std::string &text, severity level = severity::note)
  {
    log.post (text, level);
  }
  void toast (const std::string &text);

  std::shared_ptr<render_dispatch>
  engine () const
  {
    return execution;
  }
  void set_engine (std::shared_ptr<render_dispatch> next);
  const bound_target &
  monitor () const
  {
    return preference;
  }
  void
  set_monitor (bound_target next,
               display_profile_source source = display_profile_source::all,
               display_profile_source secondary = display_profile_source::all,
               const std::string &file = {});
  display_profile_source
  second_source () const
  {
    return secondary_source;
  }
  const display_output &
  output () const
  {
    return screen->output ();
  }
  thumb_table::loader thumbnails (bool detect = false,
                                  thumbnail_kind kind
                                  = thumbnail_kind::edited) const;
  module_hooks modules ();

  // set and store values, or restore all of them and throw
  void change_settings (const std::function<void (settings_store &)> &edit);
  void toggle_border (panel_side side);
  void toggle_controls ();
  void show_side (panel_side side, bool visible);
  bool side_visible (panel_side side) const;
  void
  resize_filmstrip (int pixels)
  {
    shell.set_size (panel_side::bottom, pixels);
  }
  void arrange_sides (); // after a change of the panels
  void
  hide_all (bool hidden); // panels and bars, until asked again in that view
  bool
  alone_shown () const
  {
    return alone;
  }
  void help (const char *page = nullptr) const;
  // close this catalog after permission to leave. then may destroy the desk
  // and open the next catalog once all work has settled
  void leave (std::function<void ()> then);
  void close (); // as the window's button does
  bool busy () const;

private:
  void mount (view_instance next, const view_spec &spec);
  void unmount ();
  void leave_view (std::function<void ()> then);
  void finish_leave (const std::string &reason, std::function<void ()> then);
  void finish ();
  void let_go (); // of the window
  void close_options ();
  void clear_toolbar ();
  void toolbar ();
  void toolbar_state ();
  void refresh_collection (bool saved = false);
  void refresh_display ();
  void remember_sizes ();
  void apply_settings ();
  bool key (guint key, GdkModifierType modifiers);

  options setup;
  catalog_store database;
  edit_events notices;
  catalog_history changes{ database, notices };
  message_log log;
  // of the callbacks of GTK
  gtk::fault_sink faults{ [this] (const std::string &text)
                            { report (text, severity::error); } };
  work_queue queue{ 3 };
  browse_session collection;
  std::optional<catalog_detail::saved_selection> selection;
  std::optional<std::uint64_t> provisional;
  std::function<bool (bool)> requery;
  job_board board{ queue, log };
  action_list commands;
  std::shared_ptr<render_dispatch> execution;
  bound_target preference;
  display_profile_source source = display_profile_source::all,
                         secondary_source = display_profile_source::all;
  std::optional<job<std::optional<bound_target>>> profile;
  gtk::wakeup loaded_profile{ [this] { accept_profile (); } };
  void accept_profile ();
  void prefer (bound_target next);

  gtk::weak<GtkWindow> host;
  gtk::weak<GtkWidget> feedback;
  workspace shell{};
  GtkBox *middle = nullptr;
  GtkBox *switcher = nullptr;
  std::array<GtkBox *, unsigned (action_place::menu)> bars{};
  gtk::connections switch_links, bar_links;
  struct
  {
    gtk::owned<GtkPopover> popup;
    gtk::weak<GtkWidget> previous_focus;
    gtk::connections links;
  } action_options;
  void switch_views ();
  std::unique_ptr<window_display> screen;
  std::unique_ptr<panel_host> utilities;
  std::vector<const view_spec *> views;
  std::vector<std::shared_ptr<const void>> registered;
  std::vector<std::pair<action_list::handle, GtkWidget *>> buttons;
  const view_spec *spec = nullptr;
  view_instance shown{};
  std::shared_ptr<view_spec::enter> preparing;
  thumb_table *strip = nullptr;
  std::string current;
  std::vector<std::shared_ptr<void>> services;
  edit_events::subscription listener;
  gtk::source pending;
  gtk::connection closer;
  std::unique_ptr<desktop_automation> clients;
  bool alone = false, closing = false;
};
}
