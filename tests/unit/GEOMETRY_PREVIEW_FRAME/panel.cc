/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ops/ashift/settings.h"
#include "ops/crop/settings.h"
#include "session/prepare_import.h"
#include "tests/unit/DESK/steps.h"
#include "tests/unit/support/edits.h"
#include "tests/unit/support/gtk_x11.h"
#include "tests/unit/support/profile.h"
#include "ui/gui/presets.hpp"
#include "ui/gui/shortcuts.hpp"

#include <fstream>

using namespace dt;
using namespace dt::cases;

namespace
{
void
_shortcut (desk &d, const char *key, double value)
{
  const shortcut set{ { inputs::kind::key, GDK_KEY_F9 },
                      { key, "ashift", shortcut_effect::set, 0, value } };
  shortcuts::store (d, { set });
  const auto ctl = shortcuts::service (d);
  check (ctl->dispatch ({ set.input, inputs::phase::press }));
  check (ctl->dispatch ({ set.input, inputs::phase::release }));
}

photo_import
_photo (const std::filesystem::path &file, int width, int height)
{
  std::ofstream (file, std::ios::binary)
      << "P6\n"
      << width << ' ' << height << "\n255\n"
      << std::string (width * height * 3, 'X');
  return prepare_import (file);
}

void
_refresh (desk &d, const std::filesystem::path &path)
{
  auto photo = _photo (path, 90, 90);
  photo.metadata.erase ("exif_orientation");
  const auto id
      = import_photos (d.store (), d.events (), { &photo, 1 }).front ();
  wait ([&] { return !d.busy () && d.browse ().size () == 3; });
  check (d.browse ().select ({ d.browse ().generation (), id }));
  const auto version = *find_version (d.store (), id);
  edit image{};
  image.stack
      = { { { 1 },
            ops::ashift_settings{ .rotation = 90, .lensshift_v = 2 } } };
  const edit_style turn{ fragment (image), {} };
  const auto apply = [&]
    { apply_parts (d, { version }, { &turn, 1 }, paste_mode::append); };
  apply ();
  check (posted (d, "refresh EXIF"));
  check (find_version (d.store (), id)->head == version.head);

  // discard already has a decoded source for its automatic presets
  save_preset (d.store (), "turn",
               { image.stack.front ().params, { "rotation", "lensshift_v" } },
               {}, { .automatic = true });
  check (d.run ("copy_history/discard"));
  wait ([] { return window ("discard history"); });
  click (GTK_WIDGET (window ("discard history")), "yes");
  wait (
      [&]
        {
          return !d.busy ()
                 && find_version (d.store (), id)->head != version.head;
        });
  const auto head = *find_version (d.store (), id)->head;
  check (requires_frame (load_owned_revision (d.store (), head).root));
  check (read_metadata (d.store (), version.source) == photo.metadata);
  check (d.run ("catalog/undo"));
  check (remove_style (d.store (), "turn", "ashift"));
  wait (
      [&]
        {
          return !d.busy ()
                 && find_version (d.store (), id)->head == version.head;
        });

  check (d.run ("image/refresh"));
  wait (
      [&]
        {
          return !d.busy ()
                 && read_metadata (d.store (), version.source)
                        .contains ("exif_orientation");
        });
  check (find_version (d.store (), id)->head == version.head);
  apply ();
  check (find_version (d.store (), id)->head != version.head);
}
}

int
main ()
{
  cases::profile profile;
  g_set_prgname ("darktable");
  g_set_application_name ("darktable");
  g_autoptr (GtkApplication) app = gtk_application_new (
      "org.darktable.test.geometryframe", G_APPLICATION_NON_UNIQUE);
  check (g_application_register (G_APPLICATION (app), nullptr, nullptr));
  g_log_set_writer_func (popup_log, nullptr, nullptr);
  g_object_set (gtk_settings_get_default (), "gtk-enable-animations", false,
                nullptr);
  desktop d (app, profile.database);
  const auto ids = import_photos (
      d.store (), d.events (),
      std::array{ _photo (profile.output / "landscape.ppm", 160, 90),
                  _photo (profile.output / "small.ppm", 3, 3) });
  wait ([&] { return !d.busy () && d.browse ().size () == 2; });
  _refresh (d, profile.output / "prior.ppm");
  const auto open = [&] (version_id id)
    {
      check (d.open (id));
      wait (
          [&]
            {
              return !d.busy () && d.editor () && d.editor ()->current ()
                     && d.editor ()->current ()->document.version ().id == id;
            });
      return d.editor ()->current ();
    };
  const auto photo = open (ids.front ());
  const auto &editor = photo->document.editor;
  auto image = *editor.accepted ();
  image.stack
      = { { { 1 }, ops::crop_settings{ .right = 90.f / 160 } },
          { { 2 },
            ops::ashift_settings{ .rotation = 90, .lensshift_v = 2 } } };
  const auto accepted = valid (image);
  check (d.editor ()->panels ()->apply_recipe (accepted, {}));
  wait ([&] { return !d.busy (); });
  check (photo->actions.send (editor.id (), set_enabled{ { 1 }, false })
         == action_result::rejected);
  check (posted (d, "project to infinity"));
  check (editor.current () == accepted);

  auto *panels = d.editor ()->panels ();
  check (panels->focus ({ 1 }));
  wait ([&] { return !d.busy (); });
  auto *aspect = panels->control ({ 1 });
  const auto prior = d.settings ().text ("plugins/darkroom/crop", "ratio_d");
  auto *box = gtk_widget_get_parent (gtk_widget_get_parent (aspect));
  auto *margins
      = find (box, [] (GtkWidget *w) { return GTK_IS_EXPANDER (w); });
  auto *left = gtk_widget_get_first_child (
      gtk_expander_get_child (GTK_EXPANDER (margins)));
  auto *right = bauhaus::entry (gtk_widget_get_next_sibling (left));

  gtk_drop_down_set_selected (GTK_DROP_DOWN (aspect), 1);
  check (editor.current () == accepted);
  check (gtk_drop_down_get_selected (GTK_DROP_DOWN (aspect)) == 0);
  check (bauhaus::choose_text (aspect, "16:9"));
  check (editor.current () == accepted);
  check (gtk_drop_down_get_selected (GTK_DROP_DOWN (aspect)) == 0);
  check (d.settings ().text ("plugins/darkroom/crop", "ratio_d") == prior);
  gtk_spin_button_set_value (right, 0);
  check (!editor.dragging () && editor.current () == accepted);
  check (gtk_spin_button_get_value (right) == 43.75);

  image.stack.front ().enabled = false;
  bool preview = false;
  check (!d.editor ()->panels ()->apply_recipe (valid (image), {}, [&] (auto)
                                                  { preview = true; }));
  check (!preview && editor.current () == accepted);

  check (d.run ("undo"));
  _shortcut (d, "rotation", 90);
  const auto first = editor.accepted ();
  check (first->stack.size () == 1
         && first->stack.front ().params.as<ops::ashift_settings> ().rotation
                == 90);
  _shortcut (d, "lensshift_v", 2);
  check (!editor.dragging () && editor.current () == first);
  check (
      d.messages ().history ().back ().text.contains ("project to infinity"));

  const auto tiny = open (ids.back ());
  const auto &draft = tiny->document.editor;
  const auto original = draft.current ();
  _shortcut (d, "rotation", 10);
  check (!draft.dragging () && draft.current () == original
         && draft.untouched ());
  check (posted (d, "4 by 4"));
  if (const auto &last = d.messages ().history ().back ().text;
      !last.contains ("4 by 4"))
    g_error ("the size warning was replaced by '%s'", last.c_str ());
  d.close ();
  wait ([&] { return !d.window (); });
}
