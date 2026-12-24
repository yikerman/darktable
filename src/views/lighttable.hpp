/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "common/library.h"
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
  std::shared_ptr<render_dispatch> execution = std::make_shared<render_dispatch>();
  work_queue workers{3};
  browse_session browse;
  GtkWindow *host;
  GtkLabel *status = nullptr;
  GtkWidget *empty = nullptr;
  std::unique_ptr<darkroom> room;
  std::unique_ptr<thumb_table> grid;
  std::optional<job<std::vector<photo_import>>> importing;
  guint timer = 0;
  bool jump = false;
  edit_events::subscription listener;

  void mount();
  void select_files();
  void report(const std::string &message);
  void refresh();
  void poll();
};
}
