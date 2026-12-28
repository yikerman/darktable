/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ops/overlay/settings.h"
#include "session/prepare_import.h"
#include "tests/unit/DESK/steps.h"
#include "tests/unit/INPUT/fixtures.h"
#include "tests/unit/RECIPES/menu.h"
#include "tests/unit/support/gtk_x11.h"
#include "tests/unit/support/profile.h"
#include "ui/gui/desktop/transfer.h"

#include <format>

using namespace dt;
using namespace dt::cases;

static GtkWidget *
_heading (darkroom &room, instance_id id)
{
  auto *result
      = find (room.page (panel_page::modules),
              [id] (GtkWidget *w)
                {
                  const auto *address = gtk::attached<field_address> (w);
                  return GTK_IS_TOGGLE_BUTTON (w) && address
                         && address->id == id && address->key.empty ();
                });
  check (result && gtk_widget_get_mapped (result));
  return result;
}

static GtkPopover *
_instance_menu (darkroom &room, instance_id id)
{
  auto *header = gtk_widget_get_parent (_heading (room, id));
  auto *multi = find (header,
                      [] (GtkWidget *w)
                        {
                          const auto *text = gtk_widget_get_tooltip_text (w);
                          return text
                                 && std::string_view (text).starts_with (
                                     "multiple instance actions");
                        });
  check (multi);
  g_signal_emit_by_name (multi, "clicked");
  auto *popup
      = find (multi, [] (GtkWidget *w) { return GTK_IS_POPOVER_MENU (w); });
  check (popup);
  return GTK_POPOVER (popup);
}

static void
_instance (darkroom &room, instance_id id, const char *action)
{
  check (activate_preset (_instance_menu (room, id), action));
}

static std::string
_pointer (GtkWidget *w)
{
  auto *host = GTK_WIDGET (gtk_widget_get_root (w));
  graphene_rect_t bounds;
  check (gtk_widget_compute_bounds (w, host, &bounds));
  const auto x = bounds.origin.x + .5 * bounds.size.width;
  const auto y = bounds.origin.y + .75 * bounds.size.height;
  auto *hit = gtk_widget_pick (host, x, y, GTK_PICK_DEFAULT);
  check (hit && (hit == w || gtk_widget_is_ancestor (hit, w)));
  const auto scale = gtk_widget_get_scale_factor (w);
  return std::format ("mousemove --window %1 {} {} ", int (x * scale),
                      int (y * scale));
}

static void
_menus (desktop &d)
{
  auto &room = *d.editor ();
  auto &layouts = room.layouts ();
  auto *bar = d.panels ().widget ("modulegroups");
  const auto modify = [&] (const char *tip, const char *section,
                           const char *operation, const char *key)
    {
      auto *button = find (
          bar, [tip] (GtkWidget *w)
            { return !g_strcmp0 (gtk_widget_get_tooltip_text (w), tip); });
      check (button);
      gtk_test_widget_wait_for_draw (button);
      send ("windowfocus --sync " + _pointer (button) + "click 3");
      auto menu = [&]
        {
          return find (button,
                       [] (GtkWidget *w)
                         {
                           return GTK_IS_POPOVER_MENU (w)
                                  && gtk_widget_get_mapped (w);
                         });
        };
      wait (menu);
      auto *popup = menu ();
      auto *model = gtk_popover_menu_get_menu_model (GTK_POPOVER_MENU (popup));
      g_autoptr (GVariant) wanted
          = g_variant_ref_sink (g_variant_new ("(ss)", operation, key));
      bool activated = false;
      for (int i = 0; i < g_menu_model_get_n_items (model); ++i)
        {
          g_autofree char *label = nullptr;
          if (!g_menu_model_get_item_attribute (
                  model, i, G_MENU_ATTRIBUTE_LABEL, "s", &label)
              || g_strcmp0 (label, section))
            continue;
          g_autoptr (GMenuModel) entries
              = g_menu_model_get_item_link (model, i, G_MENU_LINK_SECTION);
          for (int j = 0; j < g_menu_model_get_n_items (entries); ++j)
            {
              g_autoptr (GVariant) target
                  = g_menu_model_get_item_attribute_value (
                      entries, j, G_MENU_ATTRIBUTE_TARGET, nullptr);
              if (target && g_variant_equal (target, wanted))
                {
                  g_autofree char *action = nullptr;
                  check (g_menu_model_get_item_attribute (
                      entries, j, G_MENU_ATTRIBUTE_ACTION, "s", &action));
                  activated = gtk_widget_activate_action_variant (
                      popup, action, target);
                }
            }
        }
      check (activated);
      gtk_popover_popdown (GTK_POPOVER (popup));
      wait ([&] { return !menu (); });
    };
  for (bool included : { false, true })
    {
      modify ("base", included ? "add module" : "remove module", "crop", "");
      check (layouts.active ().groups.front ().modules.contains ("crop")
             == included);
      modify ("quick access panel", included ? "add widget" : "remove widget",
              "exposure", "ev");
      check (std::ranges::contains (layouts.active ().controls,
                                    quick_control{ "exposure", "ev" })
             == included);
    }
  modify ("base", "add module", "basecurve", "");
  check (layouts.active ().groups.front ().modules.contains ("basecurve"));
  modify ("base", "remove module", "basecurve", "");
  check (!layouts.active ().groups.front ().modules.contains ("basecurve"));
  auto &editor = room.current ()->document.editor;
  check (layouts.selected () == "last modified layout"
         && editor.current ()->stack.empty ());
  check (room.add_operation ("scalepixels"));
  const auto id = editor.current ()->stack.front ().id;
  check (room.panels ()->focus (id));
  auto *popup = _instance_menu (room, id);
  for (auto *label :
       { "new instance", "duplicate instance", "delete this instance" })
    {
      auto *entry = find (
          GTK_WIDGET (popup),
          [label] (GtkWidget *w)
            {
              return GTK_IS_LABEL (w)
                     && !g_strcmp0 (gtk_label_get_text (GTK_LABEL (w)), label);
            });
      check (entry && !gtk_widget_is_sensitive (entry));
    }
  gtk_popover_popdown (popup);
  check (d.run ("undo") && editor.current ()->stack.empty ());
}

static void
_names (desktop &d)
{
  auto &room = *d.editor ();
  auto &panels = *room.panels ();
  auto photo = room.current ();
  auto &editor = photo->document.editor;
  check (room.add_operation ("exposure"));
  const auto id = editor.current ()->stack.front ().id;
  check (panels.focus (id));
  save_preset (d.store (), "warm", { exposure_settings{ 1 }, { "ev" } });
  check (panels.preset (id, "warm"));
  auto read = [&] { return *editor.control (id); };
  check (read ().name == "warm" && !read ().name_edited);
  check (d.run ("undo") && read ().name.empty ());
  check (d.run ("redo") && read ().name == "warm");
  _instance (room, id, "rename");
  auto *entry = find (room.page (panel_page::modules),
                      [] (GtkWidget *w)
                        {
                          return gtk_widget_get_mapped (w)
                                 && !g_strcmp0 (gtk_widget_get_name (w),
                                                "instance-name");
                        });
  check (entry);
  gtk_editable_set_text (GTK_EDITABLE (entry), "  dusk  ");
  g_signal_emit_by_name (entry, "activate");
  check (read ().name == "dusk" && read ().name_edited);
  check (d.run ("undo") && read ().name == "warm" && !read ().name_edited);
  check (d.run ("redo") && read ().name == "dusk");
  check (panels.reset (id) && read ().name == "dusk");
  check (panels.preset (id, "warm") && read ().name == "dusk");
  constexpr mask_id shape{ 19 };
  check (photo->actions.send (
             editor.id (),
             set_masks{
                 id,
                 shape,
                 { { shape, { id, ellipse{ { .4f, .5f }, .1f, .2f } } } } })
         == action_result::changed);
  _instance (room, id, "duplicate instance");
  check (editor.current ()->stack.size () == 2);
  const auto copy = editor.current ()->stack.back ().id;
  check (copy != id && editor.control (copy)->coverage == shape);
  panels.groups ().show (module_view::active);
  auto *source = _heading (room, copy);
  auto *destination = _heading (room, id);
  gtk_toggle_button_set_active (GTK_TOGGLE_BUTTON (source), false);
  gtk_toggle_button_set_active (GTK_TOGGLE_BUTTON (destination), false);
  gtk_widget_grab_focus (source);
  gtk_test_widget_wait_for_draw (source);
  const auto root = editor.current ();
  const auto history = editor.revisions ().size ();
  const int scale = gtk_widget_get_scale_factor (source);
  send ("windowfocus --sync " + _pointer (source) + "mousedown 1");
  run_for (.1);
  send (std::format ("mousemove_relative 0 {}", 14 * scale));
  run_for (.2);
  send (_pointer (destination));
  run_for (.2);
  send (std::format ("mousemove_relative {} 0", 2 * scale));
  run_for (.15);
  send ("mouseup 1");
  wait ([&] { return posted (d, "a mask comes after its reader"); });
  check (editor.current () == root && editor.revisions ().size () == history);
  _instance (room, copy, "delete this instance");
  check (editor.current ()->stack.size () == 1 && read ().name == "dusk");
  _instance (room, id, "new instance");
  check (editor.current ()->stack.size () == 2
         && !editor.current ()->stack.back ().coverage);
  check (d.run ("undo") && read ().name == "dusk");
}

static void
_layer (desktop &d)
{
  auto &room = *d.editor ();
  auto &panels = *room.panels ();
  auto &doc = room.current ()->document;
  const auto root = doc.editor.current ();
  const auto count = doc.resources.revisions.size ();
  check (panels.toggle ("overlay", {}));
  const auto id = panels.focused ().value ();
  auto *opacity = panels.field (id, "opacity");
  check (opacity);
  auto *drop = gtk_widget_get_prev_sibling (opacity);
  const version_transfer here{ session_id{ d.browse ().generation () },
                               { doc.version ().id } };
  check (copy_transfer (drop, here) && paste_transfer (drop));
  cancel_transfer (drop);
  run_for (.1);
  check (doc.editor.current () == root && doc.editor.untouched ()
         && doc.resources.revisions.size () == count);
  check (paste_transfer (drop));
  wait ([&] { return doc.editor.current () != root; });
  check (doc.editor.revisions ().size () == 2
         && doc.editor.control (id)->params.as<overlay_settings> ().source
                == ops::overlay_source::current);
  const auto next = doc.editor.current ();
  check (paste_transfer (drop));
  run_for (.1);
  check (doc.editor.current () == next
         && doc.resources.revisions.size () == count);
  check (d.run ("undo") && doc.editor.current () == root);
}

int
main ()
{
  profile paths;
  g_set_prgname ("darktable");
  g_set_application_name ("darktable");
  g_autoptr (GtkApplication) app = gtk_application_new (
      "org.darktable.test.moduleheader", G_APPLICATION_NON_UNIQUE);
  check (g_application_register (G_APPLICATION (app), nullptr, nullptr));
  g_log_set_writer_func (popup_log, nullptr, nullptr);
  g_object_set (gtk_settings_get_default (), "gtk-enable-animations", false,
                nullptr);
  desktop d (app, paths.database);
  const auto file = paths.output / "header.tif";
  write_chart (file);
  const auto photo = import_photos (d.store (), d.events (),
                                    std::array{ prepare_import (file) })
                         .front ();
  wait ([&] { return !d.busy () && d.browse ().size () == 1; });
  check (d.open (photo));
  wait ([&] { return !d.busy () && d.editor ()->current (); });
  d.panels ().show ("scopes", false);
  _layer (d);
  _menus (d);
  _names (d);
  d.close ();
  wait ([&] { return !d.window (); });
  const auto reopened = document_session::open (d.store (), photo);
  const auto &exposure = reopened.editor.current ()->stack.front ();
  check (exposure.name == "dusk" && exposure.name_edited);
}
