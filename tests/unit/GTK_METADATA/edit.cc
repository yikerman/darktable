/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "catalog/catalog_schema/sql.h"
#include "ops/exposure/settings.h"
#include "session/prepare_import.h"
#include "tests/unit/INPUT/fixtures.h"
#include "tests/unit/support/edits.h"
#include "tests/unit/support/profile.h"
#include "ui/gui/desktop/theme.h"
#include "ui/gui/metadata_tags.hpp"

#include <glib/gi18n.h>

using namespace dt;

static GtkWidget *
_find (GtkWidget *widget, const char *label)
{
  if (!gtk_widget_get_visible (widget))
    return nullptr;
  if (!label && GTK_IS_ENTRY (widget))
    return widget;
  if (label && GTK_IS_BUTTON (widget)
      && !g_strcmp0 (label, gtk_button_get_label (GTK_BUTTON (widget))))
    return widget;
  for (auto *child = gtk_widget_get_first_child (widget); child;
       child = gtk_widget_get_next_sibling (child))
    if (auto *found = _find (child, label))
      return found;
  return nullptr;
}

static void
_click (GtkWidget *root, const char *label)
{
  auto *button = _find (root, label);
  if (!button || !gtk_widget_is_sensitive (button))
    g_error ("missing button %s", label);
  g_signal_emit_by_name (button, "clicked");
}

static void
_enter (GtkWidget *panel, const char *text)
{
  auto *entry = _find (panel, nullptr);
  if (!entry)
    g_error ("missing text entry");
  gtk_editable_set_text (GTK_EDITABLE (entry), text);
}

static GtkWindow *
_prompt (GtkWindow *parent)
{
  auto *windows = gtk_window_get_toplevels ();
  for (guint i = 0; i < g_list_model_get_n_items (windows); ++i)
    {
      auto *window = GTK_WINDOW (g_list_model_get_item (windows, i));
      const bool visible = gtk_window_get_transient_for (window) == parent
                           && gtk_widget_get_mapped (GTK_WIDGET (window));
      g_object_unref (window);
      if (visible)
        return window;
    }
  g_error ("missing confirmation dialog");
}

int
main ()
{
  cases::profile paths;
  gtk_init ();
  if (!apply_theme (gdk_display_get_default ()).empty ())
    return 1;
  catalog_store store (paths.database), other (paths.database);
  edit_events events;
  const auto file = paths.home / "chart.tif";
  cases::write_chart (file);
  const auto a
      = import_photos (store, events, std::array{ prepare_import (file) })
            .front ();
  const auto b = duplicate_version (store, events, a);
  const auto c = duplicate_version (store, events, a);
  change_facts (store, events, std::array{ b },
                { .metadata = { { "title", "evening" } } });
  edit fragment{};
  fragment.stack = { { instance_id{ 1 }, exposure_settings{ 1 } } };
  save_style (store, "dusk_2", cases::fragment (fragment));

  std::vector<catalog_change> notices;
  auto watch = events.subscribe (
      [&] (const edit_event &event)
        {
          catalog_write confirm_unlocked (other);
          notices.push_back (std::get<catalog_change> (event));
        });
  browse_session browse;
  browse.refresh (store);
  auto *window = GTK_WINDOW (gtk_window_new ());
  std::string error;
  catalog_history history (store, events);
  auto *panel = metadata_panel (
      store, events, browse, history, [&] { return browse.freeze (); },
      [&] (std::string text) { error = std::move (text); });
  gtk_window_set_child (window, panel);
  gtk_window_present (window);
  gtk_test_widget_wait_for_draw (panel);
  auto select = [&] (version_id first, std::optional<version_id> last = {})
    {
      browse.refresh (store);
      browse.select ({ browse.generation (), first });
      if (last)
        browse.select ({ browse.generation (), *last },
                       selection_mode::extend);
      refresh_metadata (panel);
    };

  select (a, b);
  _click (panel, _ ("add tag"));
  _enter (panel, "group_one");
  select (c);
  _click (panel, _ ("apply"));
  if (notices.size () != 1 || notices.back ().versions != std::vector{ a, b }
      || !read_facts (other, a).tags.contains ("group_one")
      || !read_facts (other, b).tags.contains ("group_one")
      || !read_facts (other, c).tags.empty ())
    return 2;

  _click (panel, _ ("rename"));
  _enter (panel, "wrong");
  _click (panel, _ ("cancel"));
  if (notices.size () != 1
      || read_facts (other, c).metadata.contains ("version_name"))
    return 3;
  _click (panel, _ ("rename"));
  _enter (panel, "mono");
  select (a);
  g_signal_emit_by_name (_find (panel, nullptr), "activate");
  if (notices.size () != 2
      || read_facts (other, c).metadata.at ("version_name") != "mono")
    return 4;

  select (a, b);
  _click (panel, _ ("edit"));
  auto *entry = GTK_ENTRY (_find (panel, nullptr));
  if (!entry
      || g_strcmp0 (gtk_entry_get_placeholder_text (entry),
                    _ ("multiple values"))
      || gtk_widget_is_sensitive (_find (panel, _ ("apply"))))
    return 5;
  _enter (panel, "landscape");
  select (c);
  _click (panel, _ ("apply"));
  if (notices.size () != 3
      || read_facts (other, a).metadata.at ("title") != "landscape"
      || read_facts (other, b).metadata.at ("title") != "landscape")
    return 6;
  _click (panel, _ ("undo catalog change"));
  if (notices.size () != 4 || read_facts (other, a).metadata.contains ("title")
      || read_facts (other, b).metadata.at ("title") != "evening")
    return 7;

  select (a, b);
  const auto before = find_version (other, a)->head;
  _click (panel, _ ("apply style"));
  select (c);
  _click (GTK_WIDGET (_prompt (window)), _ ("apply"));
  if (notices.size () != 5 || notices.back ().versions != std::vector{ a, b }
      || find_version (other, a)->head == before
      || find_version (other, b)->head == before
      || find_version (other, c)->head != before)
    return 8;
  _click (panel, _ ("undo catalog change"));
  if (notices.size () != 6 || find_version (other, a)->head != before
      || find_version (other, b)->head != before)
    return 9;

  _click (panel, _ ("add tag"));
  _enter (panel, "group");
  _click (panel, _ ("child"));
  _enter (panel, "blue");
  select (b);
  _click (panel, _ ("apply"));
  if (notices.size () != 7
      || !read_facts (other, c).tags.contains ("group_one|blue"))
    return 10;
  _click (panel, _ ("undo catalog change"));

  // reuse the same spelling between opening and accepting the child prompt
  _click (panel, _ ("add tag"));
  _enter (panel, "group_one");
  _click (panel, _ ("child"));
  _enter (panel, "yellow");
  {
    catalog_write tx (other);
    statement (tx, "UPDATE tags SET name='changed' WHERE name='group_one'")
        .run ();
    statement (tx, "INSERT INTO tags(name) VALUES('group_one')").run ();
    tx.commit ();
  }
  _click (panel, _ ("apply"));
  if (error.empty () || notices.size () != 8
      || !suggest_tags (store, "yellow").empty ())
    return 11;
  _click (panel, _ ("cancel"));
  error.clear ();

  select (a);
  _click (panel, _ ("duplicate"));
  if (notices.size () != 9 || notices.back ().versions.size () != 1)
    return 12;
  const auto copy = notices.back ().versions.front ();
  if (find_version (other, copy)->source != find_version (other, a)->source)
    return 13;
  select (copy);
  _click (panel, _ ("remove"));
  select (a);
  _click (GTK_WIDGET (_prompt (window)), _ ("remove"));
  if (notices.size () != 10 || find_version (other, copy)
      || !find_version (other, a) || !std::filesystem::exists (file))
    return 14;
  _click (panel, _ ("apply style"));
  _click (GTK_WIDGET (_prompt (window)), _ ("apply"));
  _click (panel, _ ("copy edits"));
  _click (panel, _ ("create style"));
  _enter (panel, "saved contrast");
  select (b);
  _click (panel, _ ("apply"));
  if (load_style (other, "saved contrast").fragment->stack != fragment.stack
      || notices.size () != 12)
    return 16;
  _click (panel, _ ("paste edits"));
  select (c);
  _click (GTK_WIDGET (_prompt (window)), _ ("apply"));
  if (notices.size () != 13 || notices.back ().versions != std::vector{ b }
      || load_owned_revision (other, *find_version (other, b)->head)
                 .root->stack
             != fragment.stack)
    return 17;
  _click (panel, _ ("undo catalog change"));
  _click (panel, _ ("undo catalog change"));
  if (find_version (other, a)->head != before
      || find_version (other, b)->head != before)
    return 18;

  select (a, b);
  _click (panel, _ ("apply style"));
  edit_events remote;
  const auto concurrent
      = apply_style (other, remote,
                     std::array{ find_version (other, b).value () },
                     load_style (other, "dusk_2"))
            .value ();
  _click (GTK_WIDGET (_prompt (window)), _ ("apply"));
  if (error.empty () || notices.size () != 15
      || find_version (other, a)->head != before
      || find_version (other, b)->head != concurrent.updates.front ().after)
    return 19;
  error.clear ();

  // a style of a raw file does not fit this one, and the user reads why
  save_style (
      store, "a raw look",
      present (validate_fragment (
          { { { instance_id{ 1 }, exposure_settings{ .deflicker = true } } },
            {} })));
  gtk_widget_set_visible (panel, false);
  gtk_widget_set_visible (panel, true);
  select (a);
  _click (panel, _ ("apply style"));
  _click (GTK_WIDGET (_prompt (window)), _ ("apply"));
  if (error.find ("exposure needs the histogram of a raw file")
          == std::string::npos
      || notices.size () != 15 || find_version (other, a)->head != before)
    return 21;
  error.clear ();

  select (c);
  _click (panel, _ ("add tag"));
  _enter (panel, "orphan");
  auto *late = _find (panel, _ ("apply"));
  g_object_ref (late);
  gtk_widget_set_visible (panel, false);
  g_signal_emit_by_name (late, "clicked");
  if (!error.empty () || notices.size () != 15
      || !suggest_tags (store, "orphan").empty ())
    return 15;
  gtk_widget_set_visible (panel, true);

  auto close = events.subscribe ([&] (const edit_event &)
                                   { gtk_window_destroy (window); });
  _click (panel, _ ("add tag"));
  _enter (panel, "one time");
  _click (panel, _ ("apply"));
  g_signal_emit_by_name (late, "clicked");
  g_object_unref (late);
  if (!error.empty () || notices.size () != 16
      || !read_facts (other, c).tags.contains ("one time"))
    return 20;
}
