/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "catalog/variables.hpp"
#include "session/jobs/export_batch.h"
#include "session/prepare_import.h"
#include "tests/unit/DESK/steps.h"
#include "tests/unit/INPUT/fixtures.h"
#include "tests/unit/RECIPES/menu.h"
#include "tests/unit/support/gtk_x11.h"
#include "tests/unit/support/profile.h"
#include "ui/gui/metadata_tags.hpp"

using namespace dt;
using namespace dt::cases;

static GtkPopover *
_menu (desk &d, const char *title)
{
  auto *toggle = button (GTK_WIDGET (d.window ()), title);
  check (toggle);
  auto *header = gtk_widget_get_parent (gtk_widget_get_parent (toggle));
  auto *more = gtk_widget_get_last_child (header);
  g_signal_emit_by_name (more, "clicked");
  auto *menu
      = find (more, [] (GtkWidget *w) { return GTK_IS_POPOVER_MENU (w); });
  check (menu);
  return GTK_POPOVER (menu);
}

static void
_choose (desk &d, const char *title, const char *command,
         std::source_location site = std::source_location::current ())
{
  check (activate_preset (_menu (d, title), command), site);
}

static GtkWidget *
_dialog (const char *title)
{
  wait ([&] { return window (title); });
  return GTK_WIDGET (window (title));
}

static void
_name (const char *name)
{
  auto *dialog = _dialog ("edit preset");
  auto *entry = find (dialog, [] (GtkWidget *w) { return GTK_IS_ENTRY (w); });
  check (entry);
  gtk_editable_set_text (GTK_EDITABLE (entry), name);
  click (dialog, "save");
}

static void
_rights (desk &d, version_id first, version_id second)
{
  check (d.run ("select/all"));
  const auto selected = d.browse ().selection ();
  check (selected.size () == 2 && !d.panels ().widget ("metadata"));
  const auto expected = std::map<std::string, std::string>{
    { "all rights reserved", "all rights reserved" },
    { "CC BY", "Creative Commons Attribution (CC BY)" },
    { "CC BY-NC", "Creative Commons Attribution-NonCommercial (CC BY-NC)" },
    { "CC BY-NC-ND",
      "Creative Commons Attribution-NonCommercial-NoDerivs (CC BY-NC-ND)" },
    { "CC BY-NC-SA",
      "Creative Commons Attribution-NonCommercial-ShareAlike (CC BY-NC-SA)" },
    { "CC BY-ND", "Creative Commons Attribution-NoDerivs (CC BY-ND)" },
    { "CC BY-SA", "Creative Commons Attribution-ShareAlike (CC BY-SA)" }
  };
  for (const auto &[name, value] : expected)
    {
      _choose (d, "metadata editor", name.c_str ());
      for (auto id : { first, second })
        {
          const auto metadata = read_facts (d.store (), id).metadata;
          check (metadata.at ("rights") == value
                 && metadata.at ("title") == (id == first ? "a" : "b"));
        }
      check (d.run ("catalog/undo")
             && !read_facts (d.store (), first).metadata.contains ("rights")
             && !read_facts (d.store (), second).metadata.contains ("rights")
             && d.browse ().selection () == selected);
    }
}

static void
_select (desk &d, version_id photo)
{
  check (d.browse ().select ({ d.browse ().generation (), photo }));
  d.panels ().update ();
}

static void
_metadata (desk &d, version_id first, version_id second)
{
  constexpr auto editor = "metadata editor";
  auto values = [&] { return labels::metadata_presets (d.store ()); };
  d.settings ().set_text ("plugins/lighttable", "hide_default_presets", "1");
  auto *menu = _menu (d, editor);
  check (!activate_preset (menu, "CC BY")
         && activate_preset (menu, "store new preset..."));
  _name ("CC BY");
  click (_dialog ("edit preset"), "cancel");
  d.settings ().set_text ("plugins/lighttable", "hide_default_presets", "0");
  check (values ().size () == 7);
  _choose (d, editor, "store new preset...");
  _name ("credit");
  check (values ().at ("credit") == metadata_fields{ { "creator", "same" } });
  check (d.panels ().reveal ("metadata"));
  auto *box = d.panels ().widget ("metadata");
  wait ([&] { return gtk_widget_get_mapped (box); });
  _choose (d, editor, "edit this preset...");
  _name ("rights|mine");
  check (values ().contains ("rights|mine") && !values ().contains ("credit"));
  _choose (d, editor, "CC BY");
  _choose (d, editor, "store new preset...");
  _name ("rights|mine");
  click (_dialog ("overwrite preset?"), "no");
  check (!values ().at ("rights|mine").contains ("rights"));
  _choose (d, editor, "update preset rights | mine");
  click (_dialog ("update preset?"), "no");
  check (!values ().at ("rights|mine").contains ("rights"));
  _choose (d, editor, "update preset rights | mine");
  click (_dialog ("update preset?"), "yes");
  check (values ().at ("rights|mine").at ("rights")
         == "Creative Commons Attribution (CC BY)");
  _choose (d, editor, "reset");
  for (auto id : { first, second })
    {
      const auto metadata = effective_metadata (d.store (), id);
      check (!metadata.contains ("creator") && !metadata.contains ("rights")
             && metadata.at ("title") == (id == first ? "a" : "b"));
    }
  check (d.run ("catalog/undo") && d.run ("catalog/undo"));
  _choose (d, editor, "store new preset...");
  _dialog ("edit preset");
  d.panels ().reset ();
  wait ([&] { return !window ("edit preset"); });
  check (values ().size () == 8);
  _select (d, second);
  d.settings ().set_text ("modules", "default_presets_first", "0");
  auto *nested = _menu (d, editor);
  auto *model = gtk_popover_menu_get_menu_model (GTK_POPOVER_MENU (nested));
  g_autoptr (GMenuModel) personal
      = g_menu_model_get_item_link (model, 0, G_MENU_LINK_SECTION);
  check (personal && g_menu_model_get_n_items (personal) == 1);
  g_autoptr (GMenuModel) rights
      = g_menu_model_get_item_link (personal, 0, G_MENU_LINK_SUBMENU);
  check (rights && !activate_preset (nested, "mine")
         && activate_preset (nested, "rights|mine"));
  d.settings ().set_text ("modules", "default_presets_first", "1");
  check (!effective_metadata (d.store (), first).contains ("rights")
         && effective_metadata (d.store (), second).contains ("rights"));
  check (d.run ("catalog/undo"));
  check (d.run ("select/all"));
  _choose (d, editor, "rights|mine");
  _choose (d, editor, "delete this preset");
  click (_dialog ("delete preset?"), "no");
  check (values ().contains ("rights|mine"));
  _choose (d, editor, "delete this preset");
  click (_dialog ("delete preset?"), "yes");
  check (!values ().contains ("rights|mine") && d.run ("catalog/undo"));
}

static void
_privacy (desk &d, version_id first, version_id second)
{
  _select (d, first);
  constexpr auto editor = "metadata editor";
  _choose (d, editor, "preferences...");
  auto *dialog = _dialog ("metadata settings");
  auto flag = [dialog] (const char *key, const char *caption, bool active)
    {
      auto *row
          = find (dialog, [=] (GtkWidget *w)
                    { return !g_strcmp0 (gtk_widget_get_name (w), key); });
      check (row);
      auto *toggle
          = find (row,
                  [=] (GtkWidget *w)
                    {
                      return GTK_IS_CHECK_BUTTON (w)
                             && !g_strcmp0 (gtk_check_button_get_label (
                                                GTK_CHECK_BUTTON (w)),
                                            caption);
                    });
      check (toggle);
      gtk_check_button_set_active (GTK_CHECK_BUTTON (toggle), active);
    };
  flag ("title", "visible", false);
  flag ("notes", "private", true);
  click (dialog, "save");
  _choose (d, editor, "store new preset...");
  _name ("including private");
  const auto values
      = labels::metadata_presets (d.store ()).at ("including private");
  check (values.at ("title") == "a" && values.at ("notes") == "secret");
  _choose (d, editor, "reset");
  check (effective_metadata (d.store (), first).at ("title") == "a"
         && !effective_metadata (d.store (), first).contains ("notes"));
  check (d.run ("catalog/undo"));
  _select (d, second);
  _choose (d, editor, "including private");
  check (effective_metadata (d.store (), second).at ("notes") == "secret");
  export_settings output;
  output.metadata = { "title", "creator", "notes" };
  output.output.metadata = values;
  labels::filter_metadata (settings_store (d.settings ().file ()), output);
  check (output.output.metadata == metadata_fields{ { "creator", "same" } }
         && output.metadata.size () == 1);
  check (d.run ("catalog/undo")
         && !effective_metadata (d.store (), second).contains ("notes"));
}

static void
_tags (desk &d, version_id first, version_id second)
{
  auto &store = d.store ();
  define_tags (store, d.events (),
               std::array{ tag_definition{ "private", false, true } });
  change_facts (store, d.events (), std::array{ first },
                { .tags = { { "private", true }, { "places|bay", true } } });
  change_facts (store, d.events (), std::array{ second },
                { .tags = { { "water", true } } });
  _select (d, first);
  _choose (d, "tagging", "store new preset...");
  _name ("places");
  check (move_tag (store, d.events (), "places", "locations").has_value ());
  check (labels::tag_presets (store).at ("places")
         == std::vector<std::string>{ "locations|bay", "private" });
  _select (d, second);
  _choose (d, "tagging", "places");
  check (read_facts (store, second).tags
         == std::set<std::string>{ "locations|bay", "private", "water" });
  check (!capture_variables (store, second)
              .hierarchical_tags.contains ("private"));
  check (capture_variables (store, second, { .include_private = true })
             .hierarchical_tags.contains ("private"));
  check (d.run ("catalog/undo")
         && read_facts (store, second).tags
                == std::set<std::string>{ "water" });
  check (d.panels ().reveal ("tagging"));
  auto *box = d.panels ().widget ("tagging");
  auto *entry = find (box, [] (GtkWidget *w) { return GTK_IS_ENTRY (w); });
  check (entry);
  gtk_editable_set_text (GTK_EDITABLE (entry), "search");
  _choose (d, "tagging", "reset");
  check (!*gtk_editable_get_text (GTK_EDITABLE (entry)));
  d.panels ().expand ("tagging", false);
}

static void
_layout (desk &d)
{
  constexpr auto info = "image information";
  check (d.panels ().reveal ("metadata_view"));
  _choose (d, info, "preferences...");
  auto *dialog = _dialog ("metadata settings");
  auto *row
      = find (dialog, [] (GtkWidget *w)
                { return !g_strcmp0 (gtk_widget_get_name (w), "filename"); });
  check (row);
  auto *visible
      = find (row, [] (GtkWidget *w) { return GTK_IS_CHECK_BUTTON (w); });
  check (visible);
  gtk_check_button_set_active (GTK_CHECK_BUTTON (visible), false);
  gtk_box_reorder_child_after (GTK_BOX (gtk_widget_get_parent (row)), row,
                               nullptr);
  click (dialog, "save");
  _choose (d, info, "store new preset...");
  _name ("compact");
  _choose (d, info, "reset");
  auto fields = [&]
    {
      return labels::ordered_fields (settings_store (d.settings ().file ()),
                                     false, labels::information_fields (d));
    };
  check (fields ().front ().key == "filmroll");
  _choose (d, info, "compact");
  check (fields ().front ().key == "filename" && !fields ().front ().visible);
}

int
main ()
{
  cases::profile paths;
  g_log_set_writer_func (popup_log, nullptr, nullptr);
  g_set_prgname ("darktable");
  g_set_application_name ("darktable");
  g_autoptr (GtkApplication) app = gtk_application_new (
      "org.darktable.test.utilitypresets", G_APPLICATION_NON_UNIQUE);
  check (g_application_register (G_APPLICATION (app), nullptr, nullptr));
  cases::desktop d (app, paths.database);
  const auto a = paths.output / "a.tif", b = paths.output / "b.tif";
  write_chart (a, 1);
  write_chart (b, 2);
  auto one = prepare_import (a), two = prepare_import (b);
  one.initial.metadata
      = { { "title", "a" }, { "creator", "same" }, { "notes", "secret" } };
  two.initial.metadata = { { "title", "b" }, { "creator", "same" } };
  const auto ids
      = import_photos (d.store (), d.events (), std::array{ one, two });
  wait ([&] { return d.browse ().size () == 2 && !d.busy (); });
  _rights (d, ids.front (), ids.back ());
  _metadata (d, ids.front (), ids.back ());
  _privacy (d, ids.front (), ids.back ());
  _tags (d, ids.front (), ids.back ());
  _layout (d);
  wait ([&] { return !d.busy (); });
}
