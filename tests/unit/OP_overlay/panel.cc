/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ops/overlay/settings.h"
#include "session/prepare_import.h"
#include "tests/unit/INPUT/fixtures.h"
#include "tests/unit/support/edits.h"
#include "tests/unit/support/profile.h"
#include "ui/gtk_ffi.hpp"
#include "ui/gui/desktop/transfer.h"
#include "ui/libs/modulegroups.hpp"

#include <source_location>

using namespace dt;

static void
_check (bool ok, std::source_location at = std::source_location::current ())
{
  if (!ok)
    g_error ("composite panel failed at %u", at.line ());
}

static void
_until (auto done)
{
  const auto until = g_get_monotonic_time () + 5 * G_TIME_SPAN_SECOND;
  while (!done () && g_get_monotonic_time () < until)
    {
      g_main_context_iteration (nullptr, false);
      g_usleep (1000);
    }
  _check (done ());
}

int
main ()
{
  const cases::profile paths;
  gtk_init ();
  edit_events events;
  catalog_store store (paths.database);
  work_queue workers;
  const auto imported = [&] (int i)
    {
      const auto file = paths.output / (std::to_string (i) + ".tif");
      cases::write_chart (file, i);
      return import_photos (store, events, std::array{ prepare_import (file) })
          .front ();
    };
  const auto a = imported (1), b = imported (2), c = imported (3);
  auto image = std::make_shared<bound_image> (store, a, events);
  auto &doc = image->document;
  auto &editor = doc.editor;
  const auto original = std::make_shared<const decoded_image> (
      decode_original (*editor.current (), doc.resources));
  constexpr instance_id id{ 92 };
  const auto send = [&] (edit_command command)
    {
      _check (image->actions.send (editor.id (), std::move (command))
              == action_result::changed);
    };
  send (add_default{ { id, overlay_settings{}, false } });
  const auto read = [&]
    {
      return present (find_instance (*editor.current (), id))
          .params.as<overlay_settings> ();
    };
  const auto photo = find_version (store, b).value ();
  const auto d = imported (4);
  const auto sibling = duplicate_version (store, events, a);
  auto loop = read_document (store, c);
  auto recursive = *loop.root;
  const auto destination = *doc.version ().head;
  recursive.stack.push_back ({ id, overlay_settings{ { destination } } });
  loop.resources.revisions.emplace (destination, editor.revisions ().front ());
  loop.resources.originals.merge (
      revision_resources (doc.resources).originals);
  _check (save_revision (store, events, loop.version, cases::valid (recursive),
                         loop.resources)
              .has_value ());
  const auto direct = read_document (store, c);
  auto chain = read_document (store, d);
  auto nested = *chain.root;
  nested.stack.push_back ({ id, overlay_settings{ { direct.version.head } } });
  chain.resources = direct.resources;
  chain.resources.originals.emplace (
      chain.version.source, pinned_source::read (paths.output / "4.tif"));
  chain.resources.revisions.emplace (*direct.version.head, direct.root);
  _check (save_revision (store, events, chain.version, cases::valid (nested),
                         chain.resources)
              .has_value ());
  auto *window = GTK_WINDOW (gtk_window_new ());
  auto *box = GTK_BOX (gtk_box_new (GTK_ORIENTATION_VERTICAL, 0));
  gtk_window_set_child (window, GTK_WIDGET (box));
  constexpr session_id generation{ 123 };
  int checked = 0;
  module_hooks hooks{};
  hooks.current_photo = [&] (session_id version, version_id)
    {
      ++checked;
      return version == generation;
    };
  hooks.monitor = []
    {
      return bind_target (
          { DT_COLORSPACE_SRGB, "", DT_INTENT_RELATIVE_COLORIMETRIC, 0, 100 });
    };
  std::string issue;
  gtk::fault_sink sink ([&] (const std::string &message) { issue = message; });
  gtk::owned<GtkWidget> stale;
  {
    panel_stack panels (box, store, image, events, {}, 0, editor_panels (), {},
                        {}, {}, original, {}, hooks, &workers);
    gtk_window_present (window);
    _check (panels.focus (id));
    auto *opacity = panels.field (id, "opacity");
    auto *target = gtk_widget_get_prev_sibling (opacity);
    auto *picture = GTK_PICTURE (gtk_widget_get_last_child (target));
    auto texture = [&] { return gtk_picture_get_paintable (picture); };
    _until ([&] { return gtk_widget_get_mapped (target); });
    _check (!texture ()
            && !gtk_widget_get_visible (panels.field (id, "scale_img")));
    const auto paste = [&] (const transfer_payload &payload)
      { _check (copy_transfer (target, payload) && paste_transfer (target)); };
    const auto count = editor.revisions ().size ();
    paste (version_transfer{ generation, { b } });
    _until ([&] { return texture () || !issue.empty (); });
    _check (issue.empty () && texture ()
            && read ().layer.revision == photo.head
            && editor.revisions ().size () == count + 1
            && present (find_instance (*editor.current (), id)).enabled);
    const auto valid = editor.current ();
    auto *thumbnail = texture ();
    for (auto cycle : { c, d })
      {
        paste (version_transfer{ generation, { cycle } });
        _until ([&] { return !issue.empty (); });
        _check (issue.contains ("current image"));
        issue.clear ();
      }
    _check (!copy_transfer (target, version_transfer{ generation, {} }));
    paste (mask_transfer{ generation, id, mask_id{ 1 } });
    while (g_main_context_iteration (nullptr, false))
      {
      }
    const int previous = checked;
    paste (version_transfer{ { 456 }, { a } });
    _until ([&] { return checked > previous; });
    _check (texture () == thumbnail && editor.current () == valid
            && editor.revisions ().size () == count + 1);
    send (undo{});
    _check (read () == overlay_settings{} && !texture ());
    send (redo{});
    _until ([&] { return texture () != nullptr; });
    gtk_spin_button_set_value (bauhaus::entry (opacity), 50);
    _check (read ().opacity == 50);
    auto *base = panels.field (id, "scale_base");
    auto *img = panels.field (id, "scale_img"),
         *svg = panels.field (id, "scale_svg");
    for (unsigned mode = 0; mode < 5; ++mode)
      {
        gtk_drop_down_set_selected (GTK_DROP_DOWN (base), mode);
        _check (unsigned (read ().scale_base) == mode
                && gtk_widget_get_visible (img) == (mode == 4)
                && gtk_widget_get_visible (svg) == (mode == 4));
      }
    gtk_drop_down_set_selected (GTK_DROP_DOWN (img), 1);
    gtk_drop_down_set_selected (GTK_DROP_DOWN (svg), 1);
    auto *grid = GTK_GRID (gtk_widget_get_next_sibling (svg));
    for (int i = 0; i < 9; ++i)
      {
        auto *button = gtk_grid_get_child_at (grid, 1 + i % 3, i / 3);
        g_signal_emit_by_name (button, "clicked");
        _check (read ().alignment == i
                && gtk_toggle_button_get_active (GTK_TOGGLE_BUTTON (button)));
      }
    stale = gtk::hold (gtk_grid_get_child_at (grid, 1, 0));
    const auto edited = read ();
    _check (doc.save (store, events));
    const auto copy = document_session::open (store, a);
    _check (*copy.editor.current () == *editor.current ()
            && copy.resources.revisions.contains (*photo.head));
    save_preset (store, "test composite",
                 { edited, { "layer", "source", "opacity", "alignment" } },
                 doc.resources);
    _check (panels.reset (id) && !texture () && read () == overlay_settings{});
    _check (panels.preset (id, "test composite"));
    _until ([&] { return texture () != nullptr; });
    _check (read ().opacity == 50 && read ().alignment == 8
            && read ().layer.revision == photo.head);
    send (undo{});
    _check (!texture ());
    // a separate version and a dependency on an older immutable edit are valid
    paste (version_transfer{ generation, { sibling } });
    _until ([&] { return read ().layer.revision == destination; });
    paste (version_transfer{ generation, { c } });
    _until ([&] { return read ().layer.revision == direct.version.head; });
    paste (version_transfer{ generation, { a } });
    _until ([&] { return read ().source == ops::overlay_source::current; });
    _check (panels.reset (id));
    const int received = checked;
    std::promise<void> release;
    auto gate = workers.submit ([&] (std::stop_token)
                                  { release.get_future ().wait (); });
    paste (version_transfer{ generation, { b } });
    _until ([&] { return checked > received; });
    release.set_value ();
    gate->get ();
  }
  const auto kept = editor.current ();
  g_signal_emit_by_name (stale.get (), "clicked");
  while (g_main_context_iteration (nullptr, false))
    {
    }
  _check (editor.current () == kept);
  gtk_window_destroy (window);
}
