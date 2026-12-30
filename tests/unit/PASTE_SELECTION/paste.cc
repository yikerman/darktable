/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ops/exposure/settings.h"
#include "ops/flip/settings.h"
#include "ops/lens/settings.h"
#include "ops/overlay/settings.h"
#include "session/prepare_import.h"
#include "tests/unit/DESK/steps.h"
#include "tests/unit/INPUT/fixtures.h"
#include "tests/unit/support/edits.h"
#include "tests/unit/support/profile.h"

using namespace dt;
using namespace dt::cases;
using ops::flip_settings;
using ops::orientation;

namespace
{
void
_select (desk &d, version_id id)
{
  wait ([&] { return !d.busy (); });
  check (d.browse ().select ({ d.browse ().generation (), id }));
}

GtkWidget *
_parts (desk &d, bool copy = false)
{
  wait ([&] { return !d.busy (); });
  check (d.run (copy ? "copy_history/selective copy..."
                     : "copy_history/selective paste..."));
  const auto title = copy ? "select parts to copy" : "select parts to paste";
  wait ([&] { return window (title); });
  return GTK_WIDGET (window (title));
}

GtkCheckButton *
_option (GtkWidget *dialog, const char *name)
{
  auto *button = find (
      dialog,
      [name] (GtkWidget *w)
        {
          return GTK_IS_CHECK_BUTTON (w)
                 && (!g_strcmp0 (name, gtk_check_button_get_label (
                                           GTK_CHECK_BUTTON (w)))
                     || !g_strcmp0 (name, gtk_widget_get_tooltip_text (w)));
        });
  check (button);
  return GTK_CHECK_BUTTON (button);
}

bool
_active (GtkWidget *dialog, const char *name)
{
  return gtk_check_button_get_active (_option (dialog, name));
}

void
_seed (desk &d, version_id id, std::vector<instance> stack)
{
  auto doc = read_document (d.store (), id);
  auto next = *doc.root;
  next.stack = std::move (stack);
  check (save_revision (d.store (), d.events (), doc.version,
                        valid (std::move (next)), doc.resources)
             .has_value ());
}

void
_rejected (GtkWidget *parts, const char *message)
{
  click (parts, "ok");
  check (GTK_WIDGET (window ("select parts to copy")) == parts);
  check (find (parts,
               [message] (GtkWidget *w)
                 {
                   return GTK_IS_LABEL (w)
                          && std::string_view (
                                 gtk_label_get_text (GTK_LABEL (w)))
                                 .contains (message);
                 }));
}

void
_history (desk &d, const std::vector<version_id> &ids)
{
  const auto mixed = ids[0], unsafe = ids[1], target = ids[2], lens = ids[3],
             empty = ids[4];
  _seed (d, mixed,
         { { { 1 }, flip_settings{ orientation::right } },
           { { 2 }, exposure_settings{ 2 } } });
  _seed (d, unsafe, { { { 1 }, flip_settings{ orientation::left } } });
  _seed (d, target, { { { 1 }, exposure_settings{ -1 } } });
  const ops::lens_settings optics{ .method = ops::lens_method::manual,
                                   .v_strength = .4f };
  _seed (d, lens, { { { 1 }, optics } });
  const auto read = [&] { return read_document (d.store (), target); };
  const auto before = read ().version.head;
  const auto undo = [&]
    { check (d.run ("catalog/undo") && read ().version.head == before); };

  _select (d, mixed);
  check (d.run ("copy_history/copy"));
  _select (d, unsafe);
  check (d.run ("copy_history/copy"));
  _select (d, target);
  check (d.run ("copy_history/paste"));
  check (read ().version.head == before);
  auto *parts = _parts (d);
  check (_active (parts, "orientation") && _active (parts, "module order"));
  click (parts, "append");
  const auto turned = read ().root;
  check (turned->stack.size () == 2
         && turned->stack.back ().params.as<flip_settings> ().value
                == orientation::left);
  undo ();

  _select (d, mixed);
  check (d.run ("copy_history/copy") && !d.run ("copy_history/paste"));
  _select (d, target);
  parts = _parts (d);
  check (_active (parts, "orientation") && _active (parts, "exposure")
         && _active (parts, "module order")
         && !_active (parts, "reset orientation"));
  click (parts, "cancel");
  check (d.run ("copy_history/paste"));
  const auto ordinary = read ().root;
  check (ordinary->stack.size () == 2
         && ordinary->stack.front ().params.get ("ev") == -1
         && ordinary->stack.back ().params.get ("ev") == 2);
  undo ();

  parts = _parts (d);
  gtk_check_button_set_active (_option (parts, "orientation"), false);
  click (parts, "append");
  check (*read ().root == *ordinary);
  undo ();
  parts = _parts (d);
  check (!_active (parts, "orientation") && _active (parts, "exposure"));
  click (parts, "cancel");

  _select (d, mixed);
  parts = _parts (d, true);
  check (!_active (parts, "orientation") && !_active (parts, "exposure")
         && _active (parts, "module order"));
  gtk_check_button_set_active (_option (parts, "orientation"), true);
  gtk_check_button_set_active (_option (parts, "module order"), false);
  click (parts, "ok");
  _select (d, unsafe);
  parts = _parts (d, true);
  click (parts, "select all");
  click (parts, "select none");
  _rejected (parts, "select at least one module");
  click (parts, "cancel");
  _select (d, target);
  check (d.run ("copy_history/paste"));
  const auto explicit_copy = read ().root;
  check (explicit_copy->stack.size () == 2
         && explicit_copy->stack.front ().params.get ("ev") == -1
         && explicit_copy->stack.back ().params.as<flip_settings> ().value
                == orientation::right);
  undo ();

  _select (d, target);
  const auto source = find_version (d.store (), mixed)->head;
  check (d.browse ().select ({ d.browse ().generation (), mixed },
                             selection_mode::toggle));
  parts = _parts (d);
  check (_active (parts, "orientation") && !_active (parts, "exposure")
         && !_active (parts, "module order"));
  gtk_check_button_set_active (_option (parts, "reset orientation"), true);
  gtk_check_button_set_active (_option (parts, "module order"), true);
  click (parts, "append");
  const auto reset = read ().root;
  check (reset->stack.size () == 2
         && reset->stack.front ().params.as<flip_settings> ().value
                == orientation::automatic
         && reset->stack.back ().params.get ("ev") == -1);
  check (find_version (d.store (), mixed)->head == source);
  undo ();

  _select (d, target);
  parts = _parts (d);
  check (_active (parts, "orientation") && !_active (parts, "exposure")
         && _active (parts, "reset orientation")
         && _active (parts, "module order"));
  click (parts, "select all");
  click (parts, "cancel");
  check (d.run ("copy_history/paste") && *read ().root == *reset);
  undo ();
  parts = _parts (d);
  gtk_check_button_set_active (_option (parts, "reset orientation"), false);
  click (parts, "overwrite");
  const auto replaced = read ().root;
  check (replaced->stack.size () == 1
         && replaced->stack.front ().params.as<flip_settings> ().value
                == orientation::right);
  undo ();

  _select (d, empty);
  check (d.run ("copy_history/copy"));
  _select (d, target);
  check (!d.run ("copy_history/paste")
         && !d.run ("copy_history/selective paste..."));
  check (read ().version.head == before);

  _select (d, mixed);
  check (d.run ("copy_history/copy"));
  _seed (d, empty,
         { { { 1 }, exposure_settings{ -3 } },
           { { 2 }, overlay_settings{ { {}, instance_id{ 1 } } } } });
  _select (d, empty);
  parts = _parts (d, true);
  gtk_check_button_set_active (_option (parts, "composite"), true);
  _rejected (parts, "a layer needs a complete stage before it");
  click (parts, "select none");
  gtk_check_button_set_active (_option (parts, "exposure"), true);
  click (parts, "ok");
  _select (d, target);
  check (d.run ("copy_history/paste"));
  const auto corrected = read ().root;
  check (corrected->stack.size () == 2
         && corrected->stack.back ().params.get ("ev") == -3);
  undo ();

  _select (d, lens);
  check (d.run ("copy_history/copy"));
  _select (d, target);
  parts = _parts (d);
  check (_active (parts, "lens correction"));
  click (parts, "overwrite");
  const auto selected = read ().root;
  check (selected->stack.size () == 1
         && selected->stack.front ().params.as<ops::lens_settings> ()
                == optics);
  _parts (d);
}
}

int
main ()
{
  cases::profile paths;
  g_set_application_name ("darktable");
  g_autoptr (GtkApplication) app = gtk_application_new (
      "org.darktable.test.paste", G_APPLICATION_NON_UNIQUE);
  check (g_application_register (G_APPLICATION (app), nullptr, nullptr));
  std::vector<version_id> ids;
  {
    cases::desktop d (app, paths.database);
    std::vector<photo_import> photos;
    for (int i = 1; i <= 5; ++i)
      {
        const auto path = paths.output / (std::to_string (i) + ".tif");
        write_chart (path, i);
        photos.push_back (prepare_import (path));
      }
    ids = import_photos (d.store (), d.events (), photos);
    wait ([&] { return !d.busy () && d.browse ().size () == 5; });
    _history (d, ids);
  }
  check (!window ("select parts to paste"));
  cases::desktop reopened (app, paths.database);
  _select (reopened, ids[2]);
  check (!reopened.run ("copy_history/paste"));
  check (read_document (reopened.store (), ids[2])
             .root->stack.front ()
             .params.is<ops::lens_settings> ());
}
