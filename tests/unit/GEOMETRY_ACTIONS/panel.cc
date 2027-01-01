/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "catalog/edit_style.h"
#include "ops/crop/settings.h"
#include "ops/lens/settings.h"
#include "session/prepare_import.h"
#include "tests/unit/DESK/steps.h"
#include "tests/unit/INPUT/fixtures.h"
#include "tests/unit/RECIPES/menu.h"
#include "tests/unit/support/edits.h"
#include "tests/unit/support/gtk_x11.h"
#include "tests/unit/support/profile.h"
#include "ui/views/preview.hpp"

using namespace dt;
using namespace dt::cases;

namespace
{
constexpr crop_settings crop{ .right = .5f };
const ops::lens_settings lens{ .method = ops::lens_method::manual,
                               .v_strength = .375f };

GtkWidget *
_header_button (darkroom &room, instance_id id, std::string_view tip)
{
  auto *heading = find (room.page (panel_page::modules),
                        [id] (GtkWidget *w)
                          {
                            const auto *field
                                = gtk::attached<field_address> (w);
                            return GTK_IS_TOGGLE_BUTTON (w) && field
                                   && field->id == id && field->key.empty ();
                          });
  check (heading);
  auto *button
      = find (gtk_widget_get_parent (heading),
              [tip] (GtkWidget *w)
                {
                  const auto *text = gtk_widget_get_tooltip_text (w);
                  return text && std::string_view (text).starts_with (tip);
                });
  check (button && gtk_widget_get_mapped (button)
         && gtk_widget_is_sensitive (button));
  return button;
}

GtkPopover *
_instances (darkroom &room, instance_id id, bool multiple)
{
  auto *button = _header_button (room, id, "multiple instance actions");
  g_signal_emit_by_name (button, "clicked");
  auto *popup
      = find (button, [] (GtkWidget *w) { return GTK_IS_POPOVER_MENU (w); });
  check (popup);
  for (const auto *label : { "new instance", "duplicate instance" })
    {
      auto *entry = find (
          popup,
          [label] (GtkWidget *w)
            {
              return GTK_IS_LABEL (w)
                     && !g_strcmp0 (gtk_label_get_text (GTK_LABEL (w)), label);
            });
      check (entry && gtk_widget_is_sensitive (entry) == multiple);
    }
  check (std::string_view (gtk_widget_get_tooltip_text (button))
             .contains ("right-click")
         == multiple);
  return GTK_POPOVER (popup);
}

void
_modules (desktop &d)
{
  auto &room = *d.editor ();
  auto &panels = *room.panels ();
  auto &editor = room.current ()->document.editor;
  check (panels.toggle ("crop", {}));
  const auto dormant = panels.focused ().value ();
  gtk_popover_popdown (_instances (room, dormant, false));
  check (editor.untouched () && !editor.control (dormant)->enabled);
  check (room.add_operation (crop));
  const auto one = editor.current ();
  check (one->stack.size () == 1);
  const auto id = one->stack.front ().id;
  check (one->stack.front () == instance{ id, crop } && panels.focus (id));
  gtk_popover_popdown (_instances (room, id, false));
  check (room.add_operation ("crop") && editor.current () == one);
  g_signal_emit_by_name (_header_button (room, id, "reset parameters"),
                         "clicked");
  check (editor.current ()->stack.size () == 1
         && editor.current ()->stack.front ()
                == instance{ id, crop_settings{} });
  check (d.run ("undo") && editor.current () == one);
  check (room.add_operation (lens));
  const auto both = editor.current ();
  const auto optics = step<ops::lens_settings> (*both).id;
  check (panels.focus (optics));
  for (const auto *label : { "new instance", "duplicate instance" })
    {
      auto *popup = _instances (room, optics, true);
      check (activate_preset (popup, label));
      const auto result = editor.current ();
      check (result->stack.size () == 3
             && result->stack[1].params
                    == (label == std::string_view ("new instance")
                            ? ops::lens_settings{}
                            : lens));
      check (d.run ("undo") && editor.current () == both
             && panels.focus (optics));
    }
}

void
_history (desktop &d, version_id from, version_id to)
{
  d.settings ().set (prefer_hover, false);
  auto &browse = d.browse ();
  const auto select = [&] (version_id id)
    {
      check (browse.select ({ browse.generation (), id }));
      wait ([&] { return !d.busy (); });
      check (d.targets ().versions == std::vector{ id });
    };
  check (d.panels ().reveal ("copy_history"));
  auto *history = d.panels ().widget ("copy_history");
  wait ([&] { return gtk_widget_get_mapped (history); });
  for (const auto selective : { false, true })
    {
      select (from);
      const auto *label = selective ? "selective copy..." : "copy";
      check (gtk_widget_is_sensitive (button (history, label)));
      click (history, label);
      if (selective)
        {
          wait ([] { return window ("select parts to copy"); });
          auto *dialog = GTK_WIDGET (window ("select parts to copy"));
          auto *option
              = find (dialog,
                      [] (GtkWidget *w)
                        {
                          return GTK_IS_CHECK_BUTTON (w)
                                 && !g_strcmp0 (gtk_check_button_get_label (
                                                    GTK_CHECK_BUTTON (w)),
                                                "lens correction");
                        });
          check (option && gtk_widget_is_sensitive (option)
                 && !gtk_check_button_get_active (GTK_CHECK_BUTTON (option)));
          gtk_check_button_set_active (GTK_CHECK_BUTTON (option), true);
          click (dialog, "ok");
        }
      select (to);
      check (gtk_widget_is_sensitive (button (history, "paste")));
      click (history, "paste");
      const auto result = read_document (d.store (), to).root;
      check (result->stack.size () == 1);
      check (result->stack.front ().enabled
             && result->stack.front ().params
                    == (selective ? settings (lens) : settings (crop)));
      check (d.run ("catalog/undo")
             && read_document (d.store (), to).root->stack.empty ());
    }
}

void
_saved (desktop &d, version_id photo)
{
  const instance left{ .id = { 3 }, .params = crop, .name = "left" };
  const instance top{ .id = { 8 },
                      .params = crop_settings{ .bottom = .5f },
                      .name = "top" };
  save_style (d.store (), "two crops",
              checked (validate_fragment ({ { left, top }, {} })));
  const auto style = load_style (d.store (), "two crops");
  const auto target = read_document (d.store (), photo);
  const auto applied = apply_style (d.store (), d.events (),
                                    std::array{ target.version }, style);
  check (applied && applied->updates.size () == 1);
  wait ([&] { return !d.busy (); });
  check (d.open (photo));
  wait ([&] { return d.editor () && d.editor ()->current () && !d.busy (); });
  auto &room = *d.editor ();
  auto &editor = room.current ()->document.editor;
  const auto saved = editor.current ();
  check (saved->stack.size () == 2 && saved->stack[0].params == left.params
         && saved->stack[1].params == top.params);
  for (const auto &item : saved->stack)
    {
      check (room.panels ()->focus (item.id));
      gtk_popover_popdown (_instances (room, item.id, false));
      g_signal_emit_by_name (
          _header_button (room, item.id, "reset parameters"), "clicked");
      auto expected = *saved;
      std::ranges::find (expected.stack, item.id, &instance::id)->params
          = crop_settings{};
      check (*editor.current () == expected);
      check (d.run ("undo") && editor.current () == saved);
    }
}
}

int
main ()
{
  profile paths;
  g_set_prgname ("darktable");
  g_set_application_name ("darktable");
  g_autoptr (GtkApplication) app = gtk_application_new (
      "org.darktable.test.geometryactions", G_APPLICATION_NON_UNIQUE);
  check (g_application_register (G_APPLICATION (app), nullptr, nullptr));
  g_log_set_writer_func (popup_log, nullptr, nullptr);
  g_object_set (gtk_settings_get_default (), "gtk-enable-animations", false,
                nullptr);
  desktop d (app, paths.database);
  const auto a = paths.output / "a.tif", b = paths.output / "b.tif";
  write_chart (a);
  write_chart (b, 2);
  const auto photos
      = import_photos (d.store (), d.events (),
                       std::array{ prepare_import (a), prepare_import (b) });
  wait ([&] { return !d.busy () && d.browse ().size () == 2; });
  check (d.open (photos.front ()));
  wait ([&] { return d.editor () && d.editor ()->current () && !d.busy (); });
  _modules (d);
  check (d.show ("lighttable"));
  wait ([&] { return !d.editor () && !d.busy (); });
  _history (d, photos.front (), photos.back ());
  _saved (d, photos.back ());
  d.close ();
  wait ([&] { return !d.window (); });
}
