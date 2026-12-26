/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "ui/bauhaus/controls.h"
#include "ui/gui/view_router.hpp"

namespace dt::collections
{
using property = collection_property;

// a row can outlive its binding. a pending query may also have removed the row
template <class Panel>
auto
bind_rows (Panel &p)
{
  return [weak = p.weak_from_this (), version = p.version]
    {
      auto self = weak.lock ();
      if (!self || self->version != version || !self->bound ())
        return std::shared_ptr<Panel>{};
      return self;
    };
}

enum class history_part
{
  collection,
  filters,
  sort
};
struct controller
{
  desk &owner;
  std::optional<job<std::vector<browse_row>>> loading{};
  std::uint64_t revision = 0;
  browse_query requested{};
  std::optional<version_id> target{};
  std::vector<browse_session::visit> forward{}, prior_filters{}, prior_sorts{};
  std::string catalog_key;
  gtk::wakeup ready{ [this] { publish (); } };
  explicit controller (desk &d);
  const browse_query &current () const;
  void apply (browse_query next, std::optional<version_id> anchor = {},
              bool navigating = false);
  void toggle (bool browse_query::*field);
  void publish ();
  void go (std::size_t index, bool next = false);
  void history (GtkWidget *anchor,
                history_part part = history_part::collection);
  void restore ();
  void remember (const browse_query &before);
  bool refresh (bool saved);
};

std::shared_ptr<controller> session (desk &d);
browse_query defaults ();
std::string caption (const collection_test &test);
std::string sort_name (browse_sort key);
std::vector<bauhaus::option> properties ();
GtkWidget *button (GtkBox *box, const char *text, std::function<void ()> run);
GtkBox *line (GtkBox *parent);
void clear (GtkBox *box);
void film_menu (desk &d, GtkWidget *anchor, const std::string &folder,
                bool recursive);
void presets (desk &d, GtkWidget *anchor);
void reset_filters (browse_query &q,
                    std::optional<collection_test> preset = {});
panel_instance filters (desk &d, bool toolbar);
panel_instance timeline (desk &d);
std::vector<action_spec> actions ();
void timeline_mark (desk &d, bool start);
void toggle_color (desk &d, int color, bool exclude = false);
}
