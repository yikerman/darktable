/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "gui/preferences.hpp"
#include "dtgtk/thumbtable.hpp"
#include "views/darkroom.hpp"

namespace dt
{
class lighttable
{
public:
  lighttable(GtkApplication *app, std::filesystem::path database);
  ~lighttable();
  lighttable(const lighttable &) = delete;

  GtkWindow *window() const { return host; }
  darkroom *editor() const { return room.get(); }
  thumb_table &table() { return *grid; }
  browse_session &collection() { return browse; }
  bool busy() const;
  bool import_files(std::vector<std::filesystem::path> files, bool edit_single = false);
  bool edit_image(version_id id);
  bool return_to_library();
  void filter(browse_query next);
  void rate(const browse_targets &targets, int stars);

private:
  std::filesystem::path database;
  catalog_store store;
  edit_events events;
  desktop_preferences preferences;
  std::shared_ptr<render_dispatch> execution;
  work_queue workers{3};
  browse_session browse;
  GtkWindow *host;
  GtkLabel *status = nullptr;
  GtkWidget *empty = nullptr;
  std::unique_ptr<darkroom> room;
  std::unique_ptr<thumb_table> grid;
  std::unique_ptr<window_display> screen;
  std::optional<job<import_result>> importing;
  struct pending_export
  {
    job<std::vector<batch_outcome>> task;
    std::vector<batch_outcome> items;
    bool clipboard;
  };
  std::vector<pending_export> exporting;
  std::vector<std::string> results;
  export_settings destination;
  GtkWidget *cancel = nullptr;
  bool discard_import = false;
  guint timer = 0;
  bool jump = false;
  edit_events::subscription listener;

  void mount();
  thumb_table::loader thumbnails() const;
  void select_files();
  void select_export();
  void configure();
  bool start_import(local_files files, const import_options &settings, bool edit_single);
  void queue_export(browse_targets targets, const std::shared_ptr<bound_image> &live,
                    export_settings settings);
  void mount_jobs(GtkBox *parent);
  void schedule();
  void cancel_jobs();
  void report(const std::string &message);
  void refresh();
  void poll();
};
}
