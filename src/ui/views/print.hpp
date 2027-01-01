/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "session/cups_print.hpp"
#include <filesystem>
#include <gtk/gtk.h>

namespace dt
{
class print_view
{
public:
  struct entry
  {
    version_id image;
    std::vector<printing::printer> devices;
    std::filesystem::path config;
    std::function<void (version_id, const bound_target &, bool)> show;
  };
  print_view (std::filesystem::path database, browse_session &browse,
              edit_events &events, work_queue &queue,
              std::shared_ptr<render_dispatch> engine, bound_target monitor,
              printing::service device = printing::cups_service (),
              std::optional<entry> host = {});
  ~print_view ();
  print_view (const print_view &) = delete;

  GtkWidget *tools () const;
  void select (version_id id);
  GtkWidget *widget () const;
  bool busy () const;
  void refresh ();
  void set_monitor (bound_target target);

private:
  struct state;
  std::shared_ptr<state> data;
};
}
