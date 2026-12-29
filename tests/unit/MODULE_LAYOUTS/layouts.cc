/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "tests/unit/RECORDS/state.h"
#include "tests/unit/support/gtk_x11.h"
#include "ui/gtk_ffi.hpp"
#include "ui/gui/desktop/theme.h"
#include "ui/gui/presets.hpp"
#include "ui/libs/module_layouts.hpp"

#include <algorithm>
#include <fstream>
#include <set>

using namespace dt;
using cases::check;

namespace
{
void
_defaults (catalog_store &store, settings_store &settings)
{
  for (auto workflow : { pixel_workflow::filmic, pixel_workflow::sigmoid,
                         pixel_workflow::agx, pixel_workflow::spektrafilm,
                         pixel_workflow::display, pixel_workflow::none })
    {
      settings.set (workflow_choice, int (workflow));
      module_layouts models (store, settings);
      check (models.builtins ().size () == 5
             && models.selected () == "workflow: scene-referred");
      for (auto &[title, value] : models.builtins ())
        {
          models.apply (value);
          check (models.selected () == title && models.capture () == value);
          for (auto &item : models.active ().controls)
            check (item.label () != nullptr);
        }
      const auto &scene = models.entries ().at ("workflow: scene-referred");
      check (scene.groups.size () == 4 && scene.search && scene.quick
             && !scene.history);
      for (const auto *op : operations ())
        if (op->workflow && op->workflow != pixel_workflow::display)
          check (scene.groups[0].modules.contains (op->name)
                 == (workflow == pixel_workflow::none
                     || workflow == op->workflow));
      const auto &all = models.entries ().at ("modules: all");
      for (auto *op : operations ())
        {
          const std::string_view name = op->name;
          const bool search_only = name == "defringe"
                                   || name == "profile_gamma"
                                   || name == "colorbalance";
          check (all.visible (module_view::all, name, false, false)
                 != search_only);
        }
      check (all.groups[2].modules.contains ("colorout")
             && all.groups[2].modules.contains ("colorin"));
      check (all.groups[4].modules.contains ("watermark")
             == bool (find_operation ("watermark")));
    }
  settings.set (workflow_choice, int (pixel_workflow::sigmoid));
}

void
_filters (module_layouts &models)
{
  auto layout = models.active ();
  check (std::get<std::size_t> (models.tab ()) == 1);
  models.show (module_view::quick);
  check (std::get<module_view> (models.tab ()) == module_view::quick);
  models.select ("search only");
  check (std::get<module_view> (models.tab ()) == module_view::active);
  models.select ("workflow: scene-referred");
  models.show (std::size_t (3));
  check (layout.controls.size () == 19);
  check (std::ranges::contains (layout.controls,
                                quick_control{ "exposure", "ev" }));
  check (std::ranges::contains (layout.controls, quick_control{ "lens", "" }));
  check (layout.visible (std::size_t (0), "exposure", false, false));
  check (!layout.visible (std::size_t (1), "exposure", true, true));
  check (layout.visible (module_view::all, "defringe", true, true));
  check (!layout.visible (module_view::all, "defringe", false, true));
  check (!layout.visible (module_view::active, "exposure", false, true));
  layout.history = true;
  check (layout.visible (module_view::active, "exposure", false, true));
  check (!layout.visible (module_view::active, "exposure", false, false));
  check (layout.visible (module_view::quick, "flip", false, false, "MIRROR"));
  check (layout.visible (std::size_t (0), "colorcontrast", false, false,
                         "saturation"));
  check (layout.visible (module_view::active, "exposure", false, false, "CAFÉ",
                         "café"));
  check (layout.visible (module_view::active, "bilateral", false, false,
                         "DENOISE (BILATERAL FILTER)"));
  check (layout.visible (module_view::active, "bilateral", false, false,
                         "bilateral filter"));
  check (layout.visible (module_view::active, "colorchecker", false, false,
                         "lut"));
  check (
      layout.visible (module_view::active, "crop", false, false, "reframe"));
  check (layout.visible (module_view::active, "retouch", false, false,
                         "spot removal"));
  check (layout.visible (module_view::active, "velvia", false, false,
                         "saturation"));
  std::set<std::string_view> transforms;
  for (const auto *op : operations ())
    {
      if (layout.visible (module_view::active, op->name, false, false,
                          "view transform"))
        transforms.emplace (op->name);
      check (!layout.visible (module_view::active, op->name, true, true,
                              "crop and rotate"));
    }
  check (transforms
         == std::set<std::string_view>{ "agx", "filmicrgb", "sigmoid" });
  check (!layout.visible (module_view::quick, "exposure", true, true));
  check (!quick_control{ "missing", "ev" }.label ()
         && !quick_control{ "exposure", "missing" }.label ());
  check (cases::rejected ([&] { models.apply ("broken"); }));
  layout.controls.push_back (layout.controls.front ());
  check (cases::rejected ([&] { models.modify (layout); }));
  check (cases::rejected (
      [&] { models.modify ({ .search = false, .quick = false }); }));
}

GtkWidget *
_find (GtkWidget *root, const auto &match, int &index)
{
  if (match (root) && index-- == 0)
    return root;
  for (auto *child = gtk_widget_get_first_child (root); child;
       child = gtk_widget_get_next_sibling (child))
    if (auto *found = _find (child, match, index))
      return found;
  return nullptr;
}

GtkWidget *
_widget (GtkWidget *root, const char *label, int index = 0)
{
  auto *widget = _find (
      root,
      [label] (GtkWidget *w)
        {
          return !g_strcmp0 (label, gtk_widget_get_tooltip_text (w))
                 || (GTK_IS_BUTTON (w)
                     && !g_strcmp0 (label,
                                    gtk_button_get_label (GTK_BUTTON (w))))
                 || (GTK_IS_CHECK_BUTTON (w)
                     && !g_strcmp0 (label, gtk_check_button_get_label (
                                               GTK_CHECK_BUTTON (w))));
        },
      index);
  if (!widget)
    throw std::runtime_error (label);
  return widget;
}

void
_click (GtkWidget *window, const char *label, int index = 0)
{
  auto *widget = _widget (window, label, index);
  check (gtk_widget_is_sensitive (widget));
  const auto hold = gtk::hold (widget);
  if (GTK_IS_CHECK_BUTTON (widget))
    check (gtk_widget_activate (widget));
  else
    g_signal_emit_by_name (widget, "clicked");
}

GtkWidget *
_dialog (const char *title)
{
  auto *windows = gtk_window_get_toplevels ();
  for (unsigned i = 0; i < g_list_model_get_n_items (windows); ++i)
    {
      auto *window = GTK_WINDOW (g_list_model_get_item (windows, i));
      const auto hold = gtk::owned<GtkWindow> (window);
      if (!g_strcmp0 (title, gtk_window_get_title (window)))
        return GTK_WIDGET (window);
    }
  throw std::runtime_error (title);
}

void
_name (GtkWidget *window, const char *button, const char *text)
{
  _click (window, button);
  auto *dialog = _dialog ("rename preset");
  auto *entry = GTK_EDITABLE (_widget (dialog, "new preset name"));
  gtk_editable_set_text (entry, "modules: all");
  check (!gtk_widget_is_sensitive (_widget (dialog, "rename")));
  gtk_editable_set_text (entry, text);
  _click (dialog, "rename");
}

bool
_has (GMenuModel *model, GVariant *item)
{
  for (int i = 0; i < g_menu_model_get_n_items (model); ++i)
    {
      g_autoptr (GVariant) target = g_menu_model_get_item_attribute_value (
          model, i, G_MENU_ATTRIBUTE_TARGET, nullptr);
      if (target && g_variant_equal (target, item))
        return true;
      for (auto *kind : { G_MENU_LINK_SECTION, G_MENU_LINK_SUBMENU })
        {
          g_autoptr (GMenuModel) sub
              = g_menu_model_get_item_link (model, i, kind);
          if (sub && _has (sub, item))
            return true;
        }
    }
  return false;
}

void
_add (GtkWidget *window, GtkWidget *button, const char *name, const char *key)
{
  gtk_test_widget_wait_for_draw (window);
  auto *menu = GTK_MENU_BUTTON (button);
  gtk_menu_button_popup (menu);
  auto *popup = GTK_POPOVER_MENU (gtk_menu_button_get_popover (menu));
  g_autoptr (GVariant) target
      = g_variant_ref_sink (g_variant_new ("(ss)", name, key));
  check (_has (gtk_popover_menu_get_menu_model (popup), target));
  gtk_menu_button_popdown (menu);
  auto hold = gtk::hold (button);
  check (gtk_widget_activate_action_variant (button, "layout.add", target));
}

void
_edit (GtkWidget *host, module_layouts &models)
{
  int changes = 0;
  auto *window = GTK_WIDGET (models.manage (host, [&] { ++changes; }));
  gtk_test_widget_wait_for_draw (window);
  check (!gtk_widget_is_sensitive (_widget (window, "remove")));
  check (!gtk_widget_is_sensitive (_widget (window, "show search line")));
  _name (window, "duplicate", "trial");
  check (models.entries ().at ("trial") == models.active ());
  _name (window, "rename", "draft");
  _click (window, "show search line");
  _click (window, "reset");
  check (gtk_check_button_get_active (
      GTK_CHECK_BUTTON (_widget (window, "show search line"))));
  _click (window, "edit preset");
  auto *dialog = _dialog ("edit preset");
  _click (dialog, "auto apply this preset to matching images");
  gtk_editable_set_text (
      GTK_EDITABLE (_widget (dialog, "pattern, * matches any text")), "nik*");
  _click (dialog, "ok");
  _click (window, "show search line");
  _click (window, "show all history modules in active group");
  _click (window, "add group");
  gtk_editable_set_text (GTK_EDITABLE (_widget (window, "group name", 5)),
                         "a|bꬹc");
  _click (window, "move group left", 4);
  _add (window, _widget (window, "add module", 3), "defringe", "");
  _click (window, "remove this widget");
  _add (window, _widget (window, "add widget"), "exposure", "black");
  gtk_test_widget_wait_for_draw (window);
  _name (window, "new", "minimal");
  check (models.entries ().at ("minimal").groups.front ().modules.size ()
         == 3);
  _click (window, "remove");
  _click (_dialog ("delete preset?"), "yes");
  gtk_window_close (GTK_WINDOW (window));
  check (changes > 0 && !models.entries ().contains ("minimal")
         && !models.entries ().contains ("trial"));
  check (models.selected () == "workflow: scene-referred");
  models.auto_apply ({ { "make", "other" } });
  check (models.selected () == "workflow: scene-referred");
  models.auto_apply ({ { "exif_make", "Nikon" } });
  check (models.selected () == "draft");
}

void
_reopen (GtkWidget *host, module_layouts &models)
{
  check (models.selected () == "draft");
  check (std::get<std::size_t> (models.tab ()) == 3);
  const auto &layout = models.active ();
  check (!layout.search && layout.quick && layout.history && layout.automatic);
  check (layout.groups.size () == 5 && layout.groups[3].name == "a|bꬹc"
         && layout.groups[3].modules.contains ("defringe"));
  check (std::ranges::contains (layout.controls,
                                quick_control{ "exposure", "black" }));
  check (layout.controls.size () == 19);
  auto *window = GTK_WIDGET (models.manage (host, [] {}));
  _name (window, "rename", "changed");
  check (models.selected () == "changed");
  _click (window, "remove");
  _click (_dialog ("delete preset?"), "yes");
  gtk_window_close (GTK_WINDOW (window));
  check (models.selected () == "workflow: scene-referred");
}
}

int
main ()
{
  cases::profile paths;
  gtk_init ();
  g_log_set_writer_func (cases::popup_log, nullptr, nullptr);
  g_object_set (gtk_settings_get_default (), "gtk-enable-animations", false,
                nullptr);
  check (apply_theme (gdk_display_get_default ()).empty ());
  auto *host = gtk_window_new ();
  gtk_window_present (GTK_WINDOW (host));
  const auto file = paths.config / "settings";
  std::string before;
  {
    catalog_store store (paths.database);
    edit_events events;
    const auto path = paths.output / "original";
    std::ofstream (path) << "source";
    const auto version = import_source (store, events, path);
    check (find_version (store, version).has_value ());
    before = cases::library_state (store);
    settings_store settings (file);
    _defaults (store, settings);
    module_layouts models (store, settings);
    _filters (models);
    _edit (host, models);
    settings.save ();
    check (cases::library_state (store) == before);
  }
  {
    catalog_store store (paths.database);
    settings_store settings (file);
    module_layouts models (store, settings);
    _reopen (host, models);
    auto layout = models.active ();
    layout.controls.push_back ({ "gone", "field" });
    layout.groups.front ().modules.emplace ("absent");
    models.modify (layout);
    module_layouts latest (store, settings);
    check (latest.active () == layout
           && !latest.active ().controls.back ().label ());
    auto *window = latest.manage (host, [] {});
    gtk_test_widget_wait_for_draw (GTK_WIDGET (window));
    gtk_window_close (window);
    check (cases::library_state (store) == before);
  }
  gtk_window_destroy (GTK_WINDOW (host));
}
