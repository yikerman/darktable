/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ops/crop/settings.h"
#include "ops/flip/settings.h"
#include "ops/overlay/settings.h"
#include "session/prepare_import.h"
#include "tests/unit/DESK/steps.h"
#include "tests/unit/INPUT/fixtures.h"
#include "tests/unit/RECIPES/menu.h"
#include "tests/unit/support/edits.h"
#include "tests/unit/support/gtk_x11.h"
#include "tests/unit/support/profile.h"
#include "ui/gui/desktop/transfer.h"
#include "ui/gui/module_header.hpp"

#include <array>
#include <format>
#include <ranges>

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
_pointer (GtkWidget *w, double height = .75)
{
  auto *host = GTK_WIDGET (gtk_widget_get_root (w));
  graphene_rect_t bounds;
  check (gtk_widget_compute_bounds (w, host, &bounds));
  const auto x = bounds.origin.x + .5 * bounds.size.width;
  const auto y = bounds.origin.y + height * bounds.size.height;
  auto *hit = gtk_widget_pick (host, x, y, GTK_PICK_DEFAULT);
  check (hit && (hit == w || gtk_widget_is_ancestor (hit, w)));
  const auto scale = gtk_widget_get_scale_factor (w);
  return std::format ("mousemove --window %1 {} {} ", int (x * scale),
                      int (y * scale));
}

static void
_drag (GtkWidget *source, GtkWidget *destination, bool above)
{
  const int scale = gtk_widget_get_scale_factor (source);
  send ("windowfocus --sync " + _pointer (source, .5) + "mousedown 1");
  run_for (.1);
  send (std::format ("mousemove_relative {} 0", 16 * scale));
  run_for (.2);
  send (_pointer (destination, above ? .25 : .75));
  run_for (.2);
  send (std::format ("mousemove_relative {} 0", 2 * scale));
  const auto over = [&]
    {
      return gtk_widget_get_state_flags (destination)
             & GTK_STATE_FLAG_DROP_ACTIVE;
    };
  wait (over);
  send ("mouseup 1");
  wait ([&] { return !over (); });
}

static void
_blocked (darkroom &room, instance_id id, const char *action)
{
  const auto &editor = room.current ()->document.editor;
  const auto before = editor.current ();
  const auto count = editor.revisions ().size ();
  auto *popup = _instance_menu (room, id);
  auto *entry = find (
      GTK_WIDGET (popup),
      [action] (GtkWidget *w)
        {
          return GTK_IS_LABEL (w)
                 && !g_strcmp0 (gtk_label_get_text (GTK_LABEL (w)), action);
        });
  check (entry && !gtk_widget_is_sensitive (entry));
  activate_preset (popup, action);
  gtk_popover_popdown (popup);
  check (editor.current () == before && editor.revisions ().size () == count);
}

static void
_crop_order (desktop &d)
{
  auto &room = *d.editor ();
  auto &panels = *room.panels ();
  auto &editor = room.current ()->document.editor;
  const auto original = editor.current ();
  auto *bar = d.panels ().widget ("modulegroups");
  auto *search
      = find (bar, [] (GtkWidget *w) { return GTK_IS_SEARCH_ENTRY (w); });
  check (search && original->stack.empty ());
  gtk_editable_set_text (GTK_EDITABLE (search), "crop");
  const auto crop = panels.prepare ("crop").value ();
  const auto perspective = panels.prepare ("ashift").value ();
  _blocked (room, crop, "move down");
  auto *source = _heading (room, crop);
  gtk_test_widget_wait_for_draw (source);
  const auto count = editor.revisions ().size ();
  auto *rotate = _heading (room, perspective);
  _drag (source, rotate, false);
  check (editor.current () == original
         && editor.revisions ().size () == count);
  _drag (rotate, source, false);
  check (editor.current () == original
         && editor.revisions ().size () == count);
  panels.groups ().show (std::size_t{ 0 });
  auto *tone = _heading (room, panels.prepare ("toneequal").value ());
  auto *exposure = _heading (room, panels.prepare ("exposure").value ());
  gtk_test_widget_wait_for_draw (tone);
  _drag (source, tone, true);
  check (editor.current () == original
         && editor.revisions ().size () == count);
  gtk_test_widget_wait_for_draw (exposure);
  _drag (exposure, tone, false);
  gtk_editable_set_text (GTK_EDITABLE (search), "crop");
  check (editor.current () == original
         && editor.revisions ().size () == count);

  const instance left{ .id = crop,
                       .params = crop_settings{ .right = .5f },
                       .name = "left" };
  instance turn{ panels.prepare ("flip").value (),
                 ops::flip_settings{ ops::orientation::right }, false };
  const instance top{ .id = editor.next_instance ().value (),
                      .params = crop_settings{ .top = .375f },
                      .name = "top" };
  auto image = *original;
  image.stack = { turn, left, top };
  check (panels.apply_recipe (valid (image), {}));
  _blocked (room, crop, "move down");
  auto *open = _instance_menu (room, top.id);
  turn.enabled = true;
  image.stack = { left, turn, top };
  check (panels.apply_recipe (valid (image), {}));
  const auto prior = editor.current ();
  check (activate_preset (open, "move down") && editor.current () == prior);
  _blocked (room, top.id, "move down");
  panels.groups ().show (module_view::active);
  _blocked (room, turn.id, "move up");
  _blocked (room, top.id, "move down");
  auto *orientation = _heading (room, turn.id);
  gtk_test_widget_wait_for_draw (orientation);
  _drag (orientation, _heading (room, top.id), true);
  check (editor.current () == prior);
  _drag (_heading (room, left.id), orientation, true);
  wait ([&] { return editor.current () != prior; });
  image.stack = { turn, left, top };
  check (*editor.current () == image);
  check (d.run ("undo") && editor.current () == prior);
  _instance (room, turn.id, "move down");
  check (*editor.current () == image);
  _blocked (room, left.id, "move down");
  _instance (room, top.id, "move down");
  image.stack = { turn, top, left };
  check (*editor.current () == image);
  check (d.run ("undo") && d.run ("undo") && editor.current () == prior);
  check (d.run ("undo") && d.run ("undo") && editor.current () == original);

  const instance later{ .id = editor.next_instance ().value (),
                        .params = defaults ("grain"),
                        .name = "orientation" };
  image.stack = { turn, later };
  check (panels.apply_recipe (valid (image), {}));
  gtk_editable_set_text (GTK_EDITABLE (search), "orientation");
  _heading (room, later.id);
  _blocked (room, turn.id, "move up");
  check (d.run ("undo") && editor.current () == original);
  panels.groups ().show (std::size_t{ 0 });
  _blocked (room, panels.prepare ("highlights").value (), "move up");
  _blocked (room, perspective, "move down");
  gtk_editable_set_text (GTK_EDITABLE (search), "ext");
  _blocked (room, panels.prepare ("rasterfile").value (), "move up");
  _blocked (room, panels.prepare ("enlargecanvas").value (), "move down");
  panels.groups ().show (module_view::active);
}

static void
_mosaic_order (desktop &d, const profile &paths)
{
  const auto file = paths.output / "sensor.dng";
  write_bayer (file);
  const auto photo = import_photos (d.store (), d.events (),
                                    std::array{ prepare_import (file) })
                         .front ();
  wait ([&] { return !d.busy () && d.browse ().size () == 2; });
  check (d.open (photo));
  auto &room = *d.editor ();
  wait (
      [&]
        {
          return !d.busy () && room.current ()
                 && room.current ()->document.version ().id == photo;
        });
  auto &panels = *room.panels ();
  auto &editor = room.current ()->document.editor;
  auto *bar = d.panels ().widget ("modulegroups");
  auto *search
      = find (bar, [] (GtkWidget *w) { return GTK_IS_SEARCH_ENTRY (w); });
  check (search);
  gtk_editable_set_text (GTK_EDITABLE (search), "raw");
  const auto denoise = panels.prepare ("rawdenoise").value ();
  const auto ca = panels.prepare ("cacorrect").value ();
  _blocked (room, denoise, "move down");
  _blocked (room, ca, "move up");
  auto *source = _heading (room, denoise);
  gtk_test_widget_wait_for_draw (source);
  const auto original = editor.current ();
  const auto count = editor.revisions ().size ();
  _drag (source, _heading (room, ca), false);
  check (editor.current () == original
         && editor.revisions ().size () == count);

  const auto black = panels.prepare ("rawprepare").value ();
  const auto highlights = panels.prepare ("highlights").value ();
  const auto hot = panels.prepare ("hotpixels").value ();
  const auto demosaic = panels.prepare ("demosaic").value ();
  auto image = *original;
  image.stack.clear ();
  for (auto id : { black, highlights, ca, hot, denoise, demosaic })
    {
      image.stack.push_back (*editor.control (id));
      image.stack.back ().enabled = true;
    }
  check (panels.apply_recipe (valid (image), {}));
  panels.groups ().show (module_view::active);
  check (
      room.current ()->actions.send (editor.id (), set_enabled{ hot, false })
      == action_result::changed);
  _blocked (room, ca, "move up");
  _blocked (room, denoise, "move down");
  check (d.run ("undo") && *editor.current () == image);
  const std::array order{ highlights, ca, hot, denoise, demosaic };
  for (auto [first, second] : std::views::pairwise (order))
    {
      _blocked (room, first, "move up");
      _blocked (room, second, "move down");
      if (second == demosaic)
        continue;
      // saved reversals remain valid and either header can repair them
      check (room.current ()->actions.send (editor.id (),
                                            reorder{ second, first })
             == action_result::changed);
      const auto reversed = editor.current ();
      _instance (room, first, "move down");
      check (*editor.current () == image);
      check (d.run ("undo") && editor.current () == reversed);
      _instance (room, second, "move up");
      check (*editor.current () == image);
    }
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

static GtkLabel *
_caption (darkroom &room, instance_id id, std::string_view name)
{
  auto *heading = _heading (room, id);
  auto *title = find (heading, [] (GtkWidget *w) { return GTK_IS_LABEL (w); });
  auto *alias
      = find (heading, [] (GtkWidget *w)
                { return gtk_widget_has_css_class (w, "operation-alias"); });
  check (title && alias && title != alias);
  check (!g_strcmp0 (gtk_label_get_text (GTK_LABEL (title)), "exposure"));
  check (gtk_label_get_ellipsize (GTK_LABEL (title)) == PANGO_ELLIPSIZE_END);
  check (gtk_label_get_ellipsize (GTK_LABEL (alias))
         == PANGO_ELLIPSIZE_MIDDLE);
  check (gtk_widget_get_visible (alias) == !name.empty ());
  const auto visible = name.empty () ? "" : std::format ("\u2022 {}", name);
  check (
      !g_strcmp0 (gtk_label_get_text (GTK_LABEL (alias)), visible.c_str ()));
  check (!gtk_label_get_use_markup (GTK_LABEL (alias)));
  const auto full
      = name.empty () ? "exposure" : std::format ("exposure - {}", name);
  check (!g_strcmp0 (gtk_widget_get_tooltip_text (heading), full.c_str ()));
  gtk_test_accessible_assert_property (heading, GTK_ACCESSIBLE_PROPERTY_LABEL,
                                       full.c_str ());
  auto *power = find (gtk_widget_get_parent (heading),
                      [] (GtkWidget *w) { return GTK_IS_CHECK_BUTTON (w); });
  check (power);
  gtk_test_accessible_assert_property (power, GTK_ACCESSIBLE_PROPERTY_LABEL,
                                       (full + " - enabled").c_str ());
  return GTK_LABEL (alias);
}

static std::string
_visible_text (GtkLabel *label)
{
  auto *layout = gtk_label_get_layout (label);
  const std::string_view text (pango_layout_get_text (layout));
  std::string visible;
  auto *iter = pango_layout_get_iter (layout);
  do
    {
      const auto *run = pango_layout_iter_get_run_readonly (iter);
      if (run
          && !(run->item->analysis.flags & PANGO_ANALYSIS_FLAG_IS_ELLIPSIS))
        visible += text.substr (run->item->offset, run->item->length);
    }
  while (pango_layout_iter_next_run (iter));
  pango_layout_iter_free (iter);
  return visible;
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
  _caption (room, id, "");
  save_preset (d.store (), "warm", { exposure_settings{ 1 }, { "ev" } });
  check (panels.preset (id, "warm"));
  auto read = [&] { return *editor.control (id); };
  check (read ().name == "warm" && !read ().name_edited);
  check (d.run ("undo") && read ().name.empty ());
  check (d.run ("redo") && read ().name == "warm");
  const auto rename = [&] (instance_id target, const char *text)
    {
      _instance (room, target, "rename");
      auto *entry = find (room.page (panel_page::modules),
                          [] (GtkWidget *w)
                            {
                              return gtk_widget_get_mapped (w)
                                     && !g_strcmp0 (gtk_widget_get_name (w),
                                                    "instance-name");
                            });
      check (entry);
      gtk_editable_set_text (GTK_EDITABLE (entry), text);
      g_signal_emit_by_name (entry, "activate");
    };
  rename (id, "  dusk  ");
  check (read ().name == "dusk" && read ().name_edited);
  _caption (room, id, "dusk");
  check (d.run ("undo") && read ().name == "warm" && !read ().name_edited);
  _caption (room, id, "warm");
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
  _caption (room, copy, "1");
  rename (id, "Window highlight correction left A");
  rename (copy, "Window highlight correction left B");
  gtk_test_widget_wait_for_draw (source);
  const std::string prefix = "Window highlight correction left ";
  for (const auto &[target, suffix] : { std::pair{ id, 'A' }, { copy, 'B' } })
    {
      auto *alias = _caption (room, target, prefix + suffix);
      check (pango_layout_is_ellipsized (gtk_label_get_layout (alias)));
      const auto visible = _visible_text (alias);
      check (visible.starts_with ("\u2022 W") && visible.ends_with (suffix));
    }
  rename (copy, "<b>value & proof</b>");
  _caption (room, copy, "<b>value & proof</b>");
  rename (copy, "0");
  check (editor.control (copy)->name == "0");
  _caption (room, copy, "");
  check (d.run ("undo"));
  _caption (room, copy, "<b>value & proof</b>");
  check (d.run ("undo"));
  _caption (room, copy, prefix + 'B');
  check (d.run ("undo"));
  _caption (room, copy, "1");
  check (d.run ("undo"));
  _caption (room, id, "dusk");
  gtk_widget_grab_focus (source);
  gtk_test_widget_wait_for_draw (source);
  const auto root = editor.current ();
  const auto history = editor.revisions ().size ();
  _drag (source, destination, false);
  wait ([&] { return posted (d, "a mask comes after its reader"); });
  check (editor.current () == root && editor.revisions ().size () == history);
  _instance (room, copy, "delete this instance");
  check (editor.current ()->stack.size () == 1 && read ().name == "dusk");
  _instance (room, id, "new instance");
  check (editor.current ()->stack.size () == 2
         && !editor.current ()->stack.back ().coverage);
  _caption (room, editor.current ()->stack.back ().id, "1");
  check (d.run ("undo") && read ().name == "dusk");
}

static void
_narrow_caption ()
{
  auto *window = GTK_WINDOW (gtk_window_new ());
  gtk_window_set_default_size (window, 260, 60);
  auto *box = GTK_BOX (gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 3));
  gtk_window_set_child (window, GTK_WIDGET (box));
  auto *enable = gtk_check_button_new ();
  auto *heading = gtk_toggle_button_new ();
  auto *menu = gtk_button_new_with_label ("...");
  constexpr auto operation = "a deliberately long operation title";
  auto *title = GTK_LABEL (gtk_label_new (operation));
  gtk_label_set_ellipsize (title, PANGO_ELLIPSIZE_END);
  gtk_widget_set_hexpand (heading, true);
  gtk_button_set_child (GTK_BUTTON (heading), GTK_WIDGET (title));
  for (auto *w : { enable, heading, menu })
    gtk_box_append (box, w);
  const auto header = add_module_header (
      heading, menu, operation, [] {}, [] {}, [] {}, {}, [] {},
      [] (std::string) {});
  const auto name = std::string (operation) + " - long instance alias Z";
  header.update ("long instance alias Z", enable, "test warning", 0);
  gtk_window_present (window);
  gtk_test_widget_wait_for_draw (heading);
  check (pango_layout_is_ellipsized (gtk_label_get_layout (title)));
  check (_visible_text (title).starts_with ("a ")
         && !_visible_text (title).ends_with ("title"));
  check (gtk_widget_get_visible (header.warning)
         && gtk_widget_get_visible (GTK_WIDGET (header.alias)));
  check (!g_strcmp0 (gtk_widget_get_tooltip_text (header.warning),
                     "test warning"));
  check (gtk_widget_get_visible (header.instances)
         && gtk_widget_get_visible (header.reset)
         && gtk_widget_get_visible (header.menu));
  header.update ("long instance alias Z", enable, nullptr, 1);
  check (!gtk_widget_get_visible (header.warning));
  check (!gtk_widget_get_visible (header.instances)
         && !gtk_widget_get_visible (header.reset)
         && !gtk_widget_get_visible (header.menu));
  check (gtk_widget_get_visible (GTK_WIDGET (header.alias)));
  check (!g_strcmp0 (gtk_widget_get_tooltip_text (heading), name.c_str ()));
  gtk_window_destroy (window);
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
  _crop_order (d);
  _names (d);
  _mosaic_order (d, paths);
  _narrow_caption ();
  d.close ();
  wait ([&] { return !d.window (); });
  const auto reopened = document_session::open (d.store (), photo);
  const auto &exposure = reopened.editor.current ()->stack.front ();
  check (exposure.name == "dusk" && exposure.name_edited);
}
