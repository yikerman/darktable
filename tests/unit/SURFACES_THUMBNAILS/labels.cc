/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "tests/unit/DESK/steps.h"
#include "tests/unit/INPUT/fixtures.h"
#include "tests/unit/support/profile.h"
#include "ui/dtgtk/thumbtable.hpp"

#include <future>
#include <stdexcept>

using namespace dt;
using namespace dt::cases;

static void
_waiting (GtkPicture *picture, bool expected)
{
  auto *tile = gtk_widget_get_parent (GTK_WIDGET (picture));
  auto *notice = gtk_overlay_get_child (GTK_OVERLAY (tile));
  check (!gtk_widget_get_can_target (notice)
         && bool (gtk_widget_get_mapped (notice)) == expected);
  gtk_test_accessible_assert_state (picture, GTK_ACCESSIBLE_STATE_BUSY,
                                    expected);
}

int
main ()
{
  gtk_init ();
  cases::profile paths;
  catalog_store store (paths.database);
  edit_events events;
  const auto file = paths.home / "a & b.tif";
  write_chart (file);
  const auto id = import_source (store, events, file);
  browse_session browse;
  browse.refresh (store);
  work_queue workers (1);
  std::promise<void> release;
  auto gate = workers.submit ([&] (std::stop_token)
                                { release.get_future ().wait (); });
  thumb_table table (
      browse, workers,
      [&] (const browse_page &page, int edge, std::stop_token stop)
        {
          auto reader = catalog_store::read_only (paths.database);
          return render_thumbnail (
              capture_thumbnail (
                  reader, page, 0, thumbnail_kind::edited, edge,
                  bind_target ({ DT_COLORSPACE_LIN_REC709, "",
                                 DT_INTENT_PERCEPTUAL, 0, 203 })),
              stop);
        },
      [] (version_id) {});
  thumb_table::controls actions;
  actions.details = [] (const browse_row &)
    {
      return thumbnail_details{ .text
                                = "<b>a &amp; b.tif</b>\nthird &lt;line&gt;",
                                .tooltip = "<i>tooltip &amp; text</i>" };
    };
  table.bind (std::move (actions));

  auto *window = GTK_WINDOW (gtk_window_new ());
  gtk_window_set_default_size (window, 700, 580);
  gtk_window_set_child (window, table.widget ());
  table.configure ({ .mode = overlay_mode::extended });
  check (!table.busy ());
  gtk_window_present (window);
  wait ([&] { return table.picture (id) && table.busy (); });
  gtk_test_widget_wait_for_draw (table.widget ());
  _waiting (table.picture (id), true);
  gtk_widget_set_visible (table.widget (), false);
  check (!table.busy ());
  table.refresh ();
  table.reload (id);
  check (!table.busy ());
  gtk_widget_set_visible (table.widget (), true);
  wait ([&] { return table.picture (id) && table.busy (); });
  _waiting (table.picture (id), true);
  release.set_value ();
  gate->get ();
  const auto settled = [&]
    {
      auto *picture = table.picture (id);
      return picture && gtk_picture_get_paintable (picture) && !table.busy ();
    };
  wait (settled);
  gtk_test_widget_wait_for_draw (table.widget ());
  _waiting (table.picture (id), false);
  table.reload (id);
  check (table.busy () && gtk_picture_get_paintable (table.picture (id)));
  _waiting (table.picture (id), false);
  wait (settled);

  auto *picture = GTK_WIDGET (table.picture (id));
  auto *tile = gtk_widget_get_parent (picture);
  auto *label
      = gtk_widget_get_next_sibling (gtk_widget_get_next_sibling (picture));
  check (GTK_IS_LABEL (label) && gtk_widget_get_visible (label));
  check (std::string_view (gtk_label_get_text (GTK_LABEL (label)))
         == "a & b.tif\nthird <line>");
  check (gtk_label_get_xalign (GTK_LABEL (label)) == .5f);
  check (pango_layout_get_line_count (gtk_label_get_layout (GTK_LABEL (label)))
         == 2);
  graphene_rect_t photo, text;
  check (gtk_widget_compute_bounds (picture, tile, &photo));
  check (gtk_widget_compute_bounds (label, tile, &text));
  check (text.origin.y >= photo.origin.y + photo.size.height);
  check (text.origin.y + text.size.height < gtk_widget_get_height (tile));
  check (2 * text.origin.x + text.size.width == gtk_widget_get_width (tile));
  check (g_strcmp0 (gtk_widget_get_tooltip_markup (tile),
                    "<i>tooltip &amp; text</i>")
         == 0);

  table.configure ({ .mode = overlay_mode::always, .tooltip = false });
  wait (settled);
  gtk_test_widget_wait_for_draw (table.widget ());
  picture = GTK_WIDGET (table.picture (id));
  tile = gtk_widget_get_parent (picture);
  label = gtk_widget_get_next_sibling (gtk_widget_get_next_sibling (picture));
  check (!gtk_widget_get_visible (label)
         && !gtk_widget_get_has_tooltip (tile));
  table.set_loader (
      [] (const browse_page &, int, std::stop_token) -> thumbnail_result
        { throw std::runtime_error ("offline"); });
  wait ([&] { return table.picture (id) && !table.busy (); });
  _waiting (table.picture (id), false);
  check (!gtk_picture_get_paintable (table.picture (id))
         && !g_strcmp0 (gtk_picture_get_alternative_text (table.picture (id)),
                        "unavailable"));
  gtk_window_destroy (window);
}
