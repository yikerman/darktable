/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "catalog/variables.hpp"
#include "ops/watermark/settings.h"
#include "tests/unit/DESK/steps.h"
#include "tests/unit/INPUT/fixtures.h"
#include "tests/unit/support/profile.h"
#include "ui/gui/import_metadata.hpp"
#include "ui/gui/metadata_tags.hpp"
#include "ui/gui/preferences_ai.hpp"
#include "ui/panels/variables.hpp"

#include <format>
#include <fstream>

using namespace dt;
using namespace dt::cases;
namespace fs = std::filesystem;

namespace
{
constexpr auto headline = "Xmp.photoshop.Headline";
constexpr auto credit = "Xmp.photoshop.Credit";
constexpr auto city = "Xmp.photoshop.City";

GtkWidget *
_reveal (desk &d, const char *name)
{
  check (d.panels ().reveal (name));
  auto *panel = d.panels ().widget (name);
  wait ([&] { return gtk_widget_get_mapped (panel); });
  return panel;
}

GtkWidget *
_entry (GtkWidget *parent, const char *name)
{
  auto *label = find (
      parent,
      [name] (GtkWidget *w)
        {
          return GTK_IS_LABEL (w)
                 && !g_strcmp0 (name, gtk_label_get_text (GTK_LABEL (w)))
                 && GTK_IS_ENTRY (
                     gtk_label_get_mnemonic_widget (GTK_LABEL (w)));
        });
  check (label);
  return gtk_label_get_mnemonic_widget (GTK_LABEL (label));
}

void
_input (const std::string &events)
{
  int status;
  check (g_spawn_command_line_sync (("xdotool " + events).c_str (), nullptr,
                                    nullptr, &status, nullptr)
         && !status);
}

struct pattern
{
  GtkWidget *entry;
  GtkEditable *text = GTK_EDITABLE (entry);
  GtkWidget *
  choices () const
  {
    return find (GTK_WIDGET (gtk_widget_get_root (entry)),
                 [] (GtkWidget *w)
                   {
                     return GTK_IS_LIST_BOX (w) && gtk_widget_get_mapped (w)
                            && !g_strcmp0 (gtk_widget_get_name (w),
                                           "variable-completion");
                   });
  }

  void
  edit (const std::string &before, const std::string &after = {}) const
  {
    check (gtk_widget_grab_focus (entry));
    wait (
        [&]
          {
            return gtk_widget_has_focus (
                GTK_WIDGET (gtk_editable_get_delegate (text)));
          });
    gtk_editable_set_text (text, (before + after).c_str ());
    gtk_editable_set_position (text, g_utf8_strlen (before.c_str (), -1));
  }

  void
  expect (std::initializer_list<std::string_view> keys,
          std::source_location at = std::source_location::current ()) const
  {
    auto *list = choices ();
    check (bool (list) == (keys.size () != 0), at);
    if (!list)
      return;
    auto *row = gtk_widget_get_first_child (list);
    for (const auto key : keys)
      {
        check (row, at);
        auto *label = gtk_list_box_row_get_child (GTK_LIST_BOX_ROW (row));
        check (gtk_label_get_text (GTK_LABEL (label))
                   == "$(" + std::string (key) + ") - from metadata",
               at);
        row = gtk_widget_get_next_sibling (row);
      }
    check (!row, at);
  }

  void
  point_first () const
  {
    auto *window = GTK_WIDGET (gtk_widget_get_root (entry));
    gtk_test_widget_wait_for_draw (window);
    auto *row = gtk_widget_get_first_child (choices ());
    graphene_rect_t box;
    check (gtk_widget_compute_bounds (row, window, &box));
    const auto scale = gtk_widget_get_scale_factor (window);
    _input (std::format ("getwindowfocus mousemove --window %1 {} {}",
                         int ((box.origin.x + box.size.width / 2) * scale),
                         int ((box.origin.y + box.size.height / 2) * scale)));
  }

  void
  click_first () const
  {
    point_first ();
    auto *window = GTK_WIDGET (gtk_widget_get_root (entry));
    gtk_widget_queue_allocate (window);
    gtk_test_widget_wait_for_draw (window);
    _input ("click 1");
  }

  void
  accept (const std::string &before, const std::string &after = {},
          std::source_location at = std::source_location::current ()) const
  {
    edit (before + "$(xmp.photoshop.h", after);
    expect ({ headline }, at);
    _input ("key Down Return");
    const auto completed = before + "$(Xmp.photoshop.Headline)";
    wait ([&] { return completed + after == gtk_editable_get_text (text); }, 5,
          at);
    check (gtk_editable_get_position (text)
               == g_utf8_strlen (completed.c_str (), -1)
           && !choices ());
  }
};

void
_register (desk &d)
{
  pattern output{ _entry (_reveal (d, "export"), "filename") };
  send ("windowfocus --sync");
  output.edit ("$(Xmp.dc.ti");
  output.expect ({ "Xmp.dc.title" });
  output.edit ("$(Xmp.photoshop.H");
  output.expect ({});
  auto *editor = _reveal (d, "metadata");
  for (int i = 0; i != 2; ++i)
    {
      click (editor, "+");
      wait ([] { return window ("metadata field"); });
      auto *dialog = GTK_WIDGET (window ("metadata field"));
      gtk_editable_set_text (GTK_EDITABLE (_entry (dialog, "key")), headline);
      click (dialog, "add");
    }
  check (_entry (_reveal (d, "export"), "filename") == output.entry);
  send ("windowfocus --sync");
  output.edit ("$(Xmp.photoshop.H");
  output.expect ({ headline });
  for (const auto *key :
       { credit, city, "Xmp.dc.title", "Xmp.darktable.image_id",
         "Xmp.photoshop.Bad-Name", "title", "gps" })
    save_setting (d.store (), "metadata_fields", key, "label only");
  d.panels ().update ();
  output.edit ("$(Xmp.");
  output.expect ({ credit, city, headline, "Xmp.dc.title",
                   "Xmp.dc.description", "Xmp.dc.creator", "Xmp.dc.publisher",
                   "Xmp.dc.rights", "Xmp.acdsee.notes",
                   "Xmp.darktable.version_name",
                   "Xmp.xmpMM.PreservedFileName" });
  output.edit ("$(Xmp.photoshop.");
  output.expect ({ credit, city, headline });
  save_setting (d.store (), "metadata_fields", credit, std::nullopt);
  d.panels ().update ();
  output.expect ({ city, headline });
  save_setting (d.store (), "metadata_fields", credit, "credit");
  d.panels ().update ();
  output.expect ({ credit, city, headline });
  send ("key Down Down Up");
  wait (
      [&]
        {
          auto *row = gtk_list_box_get_selected_row (
              GTK_LIST_BOX (output.choices ()));
          return row && gtk_list_box_row_get_index (row) == 0;
        });
  send ("key Escape");
  wait ([&] { return !output.choices (); });
  check (!g_strcmp0 (gtk_editable_get_text (output.text), "$(Xmp.photoshop."));
  output.edit ("$(Xmp.photoshop.C");
  output.expect ({ credit, city });
  send ("key Down Down Return");
  wait (
      [&]
        {
          return !g_strcmp0 (gtk_editable_get_text (output.text),
                             "$(Xmp.photoshop.City)");
        });
  output.accept ("北 $(FILE.NAME) / ", " - 南");
}

void
_placement (desk &d)
{
  auto *dialog = GTK_WINDOW (gtk_window_new ());
  gtk_window_set_transient_for (dialog, d.window ());
  gtk_window_set_title (dialog, "placement");
  gtk_window_set_decorated (dialog, false);
  gtk_window_set_default_size (dialog, 220, 190);
  auto *surface = gtk_overlay_new ();
  auto *fixed = GTK_FIXED (gtk_fixed_new ());
  auto *button = gtk_button_new_with_label ("other");
  auto *entry = gtk_entry_new ();
  gtk_editable_set_width_chars (GTK_EDITABLE (entry), 5);
  complete_variables (GTK_ENTRY (entry));
  gtk_fixed_put (fixed, button, 80, 132);
  gtk_fixed_put (fixed, entry, 125, 159);
  gtk_overlay_set_child (GTK_OVERLAY (surface), GTK_WIDGET (fixed));
  gtk_window_set_child (dialog, surface);
  gtk_window_present (dialog);
  wait ([] { return window ("placement"); });
  _input ("search --onlyvisible --name '^placement$' windowfocus --sync");
  pattern value{ entry };
  const auto bounds = [surface] (GtkWidget *w)
    {
      graphene_rect_t r;
      check (gtk_widget_compute_bounds (w, surface, &r));
      return r;
    };
  value.edit ("$(Xmp.photoshop.H");
  value.expect ({ headline });
  gtk_test_widget_wait_for_draw (surface);
  const auto above = bounds (value.choices ());
  check (above.origin.x >= 0
         && above.origin.x + above.size.width <= gtk_widget_get_width (surface)
         && above.origin.y + above.size.height <= bounds (entry).origin.y);
  value.click_first ();
  wait (
      [&]
        {
          return !g_strcmp0 (gtk_editable_get_text (value.text),
                             "$(Xmp.photoshop.Headline)");
        });
  gtk_fixed_move (fixed, entry, 0, 4);
  value.edit ("$(");
  gtk_test_widget_wait_for_draw (surface);
  auto *scroll = GTK_SCROLLED_WINDOW (
      gtk_widget_get_ancestor (value.choices (), GTK_TYPE_SCROLLED_WINDOW));
  const auto below = bounds (GTK_WIDGET (scroll));
  check (below.origin.y >= bounds (entry).origin.y + bounds (entry).size.height
         && below.origin.y + below.size.height
                <= gtk_widget_get_height (surface));
  auto *offset = gtk_scrolled_window_get_vadjustment (scroll);
  const auto moved
      = [offset] { return gtk_adjustment_get_value (offset) > 0; };
  check (!moved ());
  _input ("key Down Down Down Down Down Down Down Down Down Down");
  wait (moved);
  gtk_fixed_move (fixed, entry, 0, 80);
  value.edit ("$(Xmp.dc.");
  gtk_test_widget_wait_for_draw (surface);
  const auto middle = bounds (GTK_WIDGET (scroll));
  check (middle.origin.y >= 0
         && middle.origin.y + middle.size.height
                <= gtk_widget_get_height (surface));
  check (!moved ());
  value.point_first ();
  _input ("click 5");
  wait (moved);
  check (gtk_widget_grab_focus (button));
  check (!value.choices ());
  value.edit ("$(Xmp.dc.ti");
  value.expect ({ "Xmp.dc.title" });
  gtk_window_destroy (dialog);
}

version_id
_import (desk &d, const profile &paths)
{
  const auto card = paths.home / "card";
  fs::create_directory (card);
  write_chart (card / "photo.tif");
  auto &s = d.settings ();
  s.set_text ("ui_last", "import_apply_metadata", "1");
  s.set_text ("ui_last", "import_fields",
              labels::encode_metadata (
                  { { "title", "dawn" },
                    { headline, "lake" },
                    { city, "hidden city" },
                    { credit, "private value" },
                    { "Xmp.example.Unregistered", "no registration" } }));
  s.set_text ("ui_last", "session_expander_import", "1");
  ingest::browser (d, true, { card / "photo.tif" });
  wait ([] { return window ("copy & import"); });
  auto *dialog = GTK_WIDGET (window ("copy & import"));
  send ("search --onlyvisible --name '^copy & import$' windowfocus --sync");
  wait (
      [&]
        {
          return gtk_widget_is_sensitive (button (dialog, "copy & import"));
        });
  const auto base = paths.output.string () + "/";
  pattern root{ _entry (dialog, ingest::base.label) };
  root.edit (base + "$(Xmp.photoshop.H");
  root.expect ({ headline });
  root.click_first ();
  wait (
      [&]
        {
          return base + "$(Xmp.photoshop.Headline)"
                 == gtk_editable_get_text (root.text);
        });
  pattern{ _entry (dialog, ingest::folder.label) }.accept ("$(Xmp.dc.title)-");
  pattern{ _entry (dialog, ingest::filename.label) }.accept ("$(FILE.NAME)-",
                                                             ".tif");
  click (dialog, "copy & import");
  wait ([&] { return !d.busy () && d.browse ().size () == 1; });
  check (s.get (ingest::base) == base + "$(Xmp.photoshop.Headline)"
         && s.get (ingest::folder)
                == "$(Xmp.dc.title)-$(Xmp.photoshop.Headline)"
         && s.get (ingest::filename)
                == "$(FILE.NAME)-$(Xmp.photoshop.Headline).tif");
  check (fs::is_regular_file (paths.output / "lake/dawn-lake/photo-lake.tif"));
  const auto id = d.browse ().page (0, 1).cell (0).id;
  check (d.browse ().select ({ d.browse ().generation (), id }));
  wait ([&] { return !d.busy (); });
  send ("windowfocus --sync");
  return id;
}

void
_output (desk &d, const profile &paths)
{
  pattern output{ _entry (_reveal (d, "export"), "filename") };
  output.edit ("$(Xmp.example");
  output.expect ({});
  output.edit ("$(Xmp.photoshop.");
  output.expect ({ credit, city, headline });
  const auto prefix = paths.output.string ()
                      + "/$(Xmp.dc.title)-$(Xmp.photoshop.Credit-anon)-$(Xmp."
                        "photoshop.City-unknown)-";
  output.accept (prefix);
  check (decode_export (
             d.settings ().text ("plugins/lighttable/export", "current"))
             .pattern
         == prefix + "$(Xmp.photoshop.Headline)");
  check (d.run ("export"));
  wait ([&] { return !d.busy (); });
  check (fs::is_regular_file (paths.output / "dawn-anon-unknown-lake.jpg"));
}

void
_restore (desk &d, const profile &paths)
{
  if (!ai::inference_available ())
    return;
  auto &s = d.settings ();
  auto package = paths.home / "blur";
  fs::create_directory (package);
  std::ofstream (package / "config.json")
      << R"({"id":"blur","task":"denoise","version":"1","license":"CC0"})";
  fs::copy_file (DT_BLUR_MODEL, package / "model.onnx");
  ai::install (neural::preferences (s).folder, package);
  constexpr auto group = "plugins/lighttable/neural_restore";
  s.set_text (group, "expand_output", "1");
  s.set_text (group, "active_page", "1");
  s.set_text (group, "add_catalog", "0");
  auto *panel = _reveal (d, "neural_restore");
  auto *entry = find (panel,
                      [] (GtkWidget *w)
                        {
                          return GTK_IS_ENTRY (w)
                                 && g_str_has_suffix (
                                     gtk_editable_get_text (GTK_EDITABLE (w)),
                                     "_denoise");
                        });
  check (entry);
  const auto prefix
      = paths.output.string () + "/$(Xmp.photoshop.Credit-anon)-";
  pattern{ entry }.accept (prefix);
  check (s.text (group, "denoise") == prefix + "$(Xmp.photoshop.Headline)");
  wait ([&] { return gtk_widget_is_sensitive (button (panel, "process")); },
        15);
  click (panel, "process");
  wait ([&] { return !d.busy (); }, 15);
  check (fs::is_regular_file (paths.output / "anon-lake.tif"));
}

void
_watermark (desk &d, version_id id)
{
  check (d.open (id));
  wait ([&] { return d.editor () && d.editor ()->current () && !d.busy (); });
  auto &room = *d.editor ();
  check (room.add_operation ("watermark"));
  auto &editor = room.current ()->document.editor;
  const auto instance = editor.current ()->stack.back ().id;
  check (room.panels ()->focus (instance));
  auto *opacity = room.panels ()->field (instance, "opacity");
  auto *grid = GTK_GRID (gtk_widget_get_prev_sibling (opacity));
  pattern text{ gtk_grid_get_child_at (grid, 1, 1) };
  wait ([&] { return gtk_widget_get_mapped (text.entry); });
  text.accept ("$(Xmp.dc.title) ");
  const auto saved = [&] (const edit_session &session)
    {
      return present (find_instance (*session.current (), instance))
          .params.as<ops::watermark_settings> ()
          .text;
    };
  check (saved (editor) == "$(Xmp.dc.title) $(Xmp.photoshop.Headline)");
  const auto expected = editor.current ();
  gtk_editable_set_position (
      text.text, g_utf8_strlen ("$(Xmp.dc.title) $(Xmp.photoshop.H", -1));
  text.expect ({ headline });
  check (d.show ("lighttable"));
  wait ([&] { return !d.busy () && d.view () == "lighttable"; });
  const auto reopened = document_session::open (d.store (), id);
  check (*reopened.editor.current () == *expected);
  check (expand_variables (saved (reopened.editor),
                           capture_output_variables (d.store (), id),
                           variable_context::text)
         == "dawn lake");
}
}

int
main ()
{
  const profile paths;
  g_set_application_name ("darktable");
  g_autoptr (GtkApplication) app = gtk_application_new (
      "org.darktable.test.variables", G_APPLICATION_NON_UNIQUE);
  check (g_application_register (G_APPLICATION (app), nullptr, nullptr));
  g_object_set (gtk_settings_get_default (), "gtk-enable-animations", false,
                nullptr);
  const auto config = paths.config / "settings.ini";
  {
    desktop d (app, paths.database, config,
               [] (settings_store &s)
                 {
                   s.set_text (
                       "plugins/lighttable/metadata", "fields",
                       "[('Xmp.photoshop.Credit','byline',true,true),"
                       "('Xmp.photoshop.City','location',false,false),"
                       "('Xmp.photoshop.Headline','caption',true,false)]");
                   s.set (neural::enabled, true);
                   s.set (neural::provider, std::string ("CPU"));
                 });
    wait ([&] { return !d.busy (); });
    _register (d);
    _placement (d);
    const auto id = _import (d, paths);
    _output (d, paths);
    _restore (d, paths);
    _watermark (d, id);
    d.settings ().save ();
  }
  {
    desktop reopened (app, paths.database, config);
    wait ([&] { return !reopened.busy (); });
    send ("windowfocus --sync");
    pattern output{ _entry (_reveal (reopened, "export"), "filename") };
    output.edit ("$(Xmp.photoshop.");
    output.expect ({ credit, city, headline });
  }
  {
    desktop other (app, paths.home / "second.db", config);
    wait ([&] { return !other.busy (); });
    send ("windowfocus --sync");
    pattern output{ _entry (_reveal (other, "export"), "filename") };
    output.edit ("$(Xmp.photoshop.");
    output.expect ({});
    output.edit ("$(Xmp.dc.ti");
    output.expect ({ "Xmp.dc.title" });
    ingest::browser (other, true, { paths.home / "card/photo.tif" });
    wait ([] { return window ("copy & import"); });
    auto *dialog = GTK_WIDGET (window ("copy & import"));
    send ("search --onlyvisible --name '^copy & import$' windowfocus --sync");
    pattern imported{ _entry (dialog, ingest::base.label) };
    imported.edit ("$(Xmp.photoshop.");
    imported.expect ({});
    imported.edit ("$(Xmp.dc.ti");
    imported.expect ({ "Xmp.dc.title" });
    click (dialog, "cancel");
  }
}
