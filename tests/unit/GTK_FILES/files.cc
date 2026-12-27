/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "session/jobs/export_batch.h"
#include "tests/unit/DESK/desktop.h"
#include "tests/unit/INPUT/fixtures.h"
#include "tests/unit/support/profile.h"
#include "ui/libs/file_jobs.hpp"

using namespace dt;
namespace fs = std::filesystem;

static void
_wait (auto ready, const char *what)
{
  const auto end = g_get_monotonic_time () + 5 * G_TIME_SPAN_SECOND;
  while (!ready () && g_get_monotonic_time () < end)
    {
      while (g_main_context_iteration (nullptr, false))
        {
        }
      g_usleep (1000);
    }
  if (!ready ())
    g_error ("timeout waiting for %s", what);
}

static GtkWindow *
_window (const char *title)
{
  auto *windows = gtk_window_get_toplevels ();
  for (guint i = 0; i < g_list_model_get_n_items (windows); ++i)
    {
      auto *w = GTK_WINDOW (g_list_model_get_item (windows, i));
      const bool match = gtk_widget_get_mapped (GTK_WIDGET (w))
                         && !g_strcmp0 (title, gtk_window_get_title (w));
      g_object_unref (w);
      if (match)
        return w;
    }
  return nullptr;
}

static GtkWidget *
_find (GtkWidget *root, const auto &match)
{
  if (match (root))
    return root;
  for (auto *child = gtk_widget_get_first_child (root); child;
       child = gtk_widget_get_next_sibling (child))
    if (auto *item = _find (child, match))
      return item;
  return nullptr;
}

static GtkWidget *
_field (GtkWindow *root, const char *name)
{
  auto *label = _find (
      GTK_WIDGET (root),
      [&] (GtkWidget *widget)
        {
          return GTK_IS_LABEL (widget)
                 && !g_strcmp0 (name, gtk_label_get_text (GTK_LABEL (widget)))
                 && gtk_label_get_mnemonic_widget (GTK_LABEL (widget));
        });
  if (!label)
    g_error ("missing field %s", name);
  return gtk_label_get_mnemonic_widget (GTK_LABEL (label));
}

static void
_click (GtkWidget *root, const char *label)
{
  auto *control = _find (
      root,
      [&] (GtkWidget *widget)
        {
          return GTK_IS_BUTTON (widget)
                 && !g_strcmp0 (label,
                                gtk_button_get_label (GTK_BUTTON (widget)));
        });
  if (!control)
    g_error ("missing button %s", label);
  g_signal_emit_by_name (control, "clicked");
}

static GtkWindow *
_open (GtkWindow *parent, const char *action, const char *title)
{
  _click (GTK_WIDGET (parent), action);
  _wait ([&] { return _window (title); }, title);
  return _window (title);
}

static void
_select (GtkWindow *window, const char *field, const char *option)
{
  auto *control = GTK_DROP_DOWN (_field (window, field));
  auto *items = GTK_STRING_LIST (gtk_drop_down_get_model (control));
  for (guint i = 0; i < g_list_model_get_n_items (G_LIST_MODEL (items)); ++i)
    if (!g_strcmp0 (option, gtk_string_list_get_string (items, i)))
      {
        gtk_drop_down_set_selected (control, i);
        return;
      }
  g_error ("missing choice %s", option);
}

static void
_send (const char *command)
{
  int status;
  if (!g_spawn_command_line_sync (command, nullptr, nullptr, &status, nullptr)
      || status)
    g_error ("could not replay %s", command);
}

static int
_workflow (GtkApplication *app, const cases::profile &paths)
{
  const auto file = paths.home / "chart.tif";
  cases::write_chart (file);
  cases::desktop library (app, paths.database);
  auto *host = library.window ();
  gtk_test_widget_wait_for_draw (GTK_WIDGET (host));
  auto wait = [&] { _wait ([&] { return !library.busy (); }, "library"); };

  const auto preferences_window = [&]
    {
      library.run ("preferences");
      _wait ([] { return _window ("preferences"); }, "preferences");
      return _window ("preferences");
    };
  auto *p = preferences_window ();
  auto *css = _field (p, "custom stylesheet");
  _click (gtk_widget_get_parent (css), "browse");
  _wait ([] { return _window ("custom stylesheet"); }, "stylesheet picker");
  gtk_window_close (p);
  _wait (
      []
        { return !_window ("custom stylesheet") && !_window ("preferences"); },
      "picker teardown");
  if (fs::exists (paths.config / "darktable" / "desktop-gtk4.ini"))
    return 2;

  p = preferences_window ();
  _select (p, "output profile", "linear Rec709 RGB");
  _select (p, "profile", "Display P3 RGB");
  _select (p, "theme", "dark");
  gtk_spin_button_set_value (
      GTK_SPIN_BUTTON (_field (p, "tile size (pixels)")), 256);
  gtk_editable_set_text (GTK_EDITABLE (_field (p, "artist")), "first");
  _click (GTK_WIDGET (p), "apply");
  const settings_store stored (library.settings ().file ());
  if (stored.text ("import", "artist") != "first"
      || stored.text ("import", "output")
             != std::to_string (DT_COLORSPACE_LIN_REC709)
      || stored.text ("processing", "tile") != "256"
      || stored.text ("ui", "palette") != "1"
      || library.monitor ().settings.type != DT_COLORSPACE_DISPLAY_P3)
    return 3;

  _click (GTK_WIDGET (host), "import");
  auto *dialog = _open (host, "add to library...", "import photographs");
  gtk_window_close (_open (dialog, "choose folder", "choose photographs"));
  _wait ([] { return !_window ("choose photographs"); }, "folder dismissal");
  wait ();
  if (library.browse ().size ())
    return 4;
  auto *chooser = _open (dialog, "choose files", "choose photographs");
  gtk_test_widget_wait_for_draw (GTK_WIDGET (chooser));
  _send ("xdotool search --onlyvisible --name '^choose photographs$' "
         "windowfocus --sync key ctrl+l");
  _wait ([&] { return GTK_IS_EDITABLE (gtk_window_get_focus (chooser)); },
         "file entry");
  gtk_editable_set_text (GTK_EDITABLE (gtk_window_get_focus (chooser)),
                         file.c_str ());
  _send ("xdotool key Return");
  _wait ([] { return !_window ("import photographs"); }, "chosen file");
  wait ();
  if (library.browse ().size () != 1)
    return 5;
  const auto page = library.browse ().page (0, 1);
  library.browse ().select (page.cell (0));
  const auto id = page.cell (0).id;
  auto store = catalog_store::read_only (paths.database);
  const auto item = read_item (store, id);
  if (item.facts.metadata.at ("artist") != "first"
      || load_revision (store, *item.version.head).root->output.type
             != DT_COLORSPACE_LIN_REC709)
    return 6;

  const auto second = paths.home / "another.tif";
  cases::write_chart (second, 6);
  import_files (library, { second });
  library.jobs ().cancel (library.jobs ().entries ().front ().id);
  wait ();
  if (library.browse ().size () != 1)
    return 8;
  import_files (library, { second });
  wait ();
  if (library.browse ().size () != 2)
    return 9;
  library.browse ().select ({ library.browse ().generation (), id });

  library.browse ().hover ({});
  const auto export_dialog = [&]
    {
      const auto *name = library.editor () ? "darkroom_export" : "export";
      if (!library.panels ().reveal (name))
        g_error ("missing export panel");
      auto *panel = library.panels ().widget (name);
      _wait (
          [&]
            {
              return gtk_widget_get_mapped (panel)
                     && gtk_widget_is_sensitive (panel);
            },
          "enabled export");
      _click (panel, "export settings...");
      _wait ([] { return _window ("export photographs"); },
             "export photographs");
      return _window ("export photographs");
    };
  dialog = export_dialog ();
  auto *format = GTK_DROP_DOWN (_field (dialog, "format"));
  for (unsigned i = 0;
       i < g_list_model_get_n_items (gtk_drop_down_get_model (format)); ++i)
    gtk_drop_down_set_selected (format, i);
  _select (dialog, "format", "TIFF");
  _select (dialog, "precision", "16-bit");
  _select (dialog, "profile", "sRGB (web-safe)");
  gtk_editable_set_text (GTK_EDITABLE (_field (dialog, "folder")),
                         paths.output.c_str ());
  auto *artist
      = _find (GTK_WIDGET (dialog),
               [] (GtkWidget *w)
                 {
                   return GTK_IS_CHECK_BUTTON (w)
                          && !g_strcmp0 ("artist", gtk_check_button_get_label (
                                                       GTK_CHECK_BUTTON (w)));
                 });
  gtk_check_button_set_active (GTK_CHECK_BUTTON (artist), true);
  _click (GTK_WIDGET (dialog), "export");

  library.browse ().hover ({});
  dialog = export_dialog ();
  _select (dialog, "profile", "linear Rec2020 RGB");
  _select (dialog, "precision", "32-bit float");
  _click (GTK_WIDGET (dialog), "cancel");
  wait ();
  const auto delivered = paths.output / "chart.tif";
  if (!fs::is_regular_file (delivered))
    return 10;
  {
    std::unique_ptr<TIFF, decltype (&TIFFClose)> file (
        TIFFOpen (delivered.c_str (), "r"), TIFFClose);
    std::uint16_t bits;
    const char *creator;
    if (!file || !TIFFGetField (file.get (), TIFFTAG_BITSPERSAMPLE, &bits)
        || bits != 16 || !TIFFGetField (file.get (), TIFFTAG_ARTIST, &creator)
        || std::string_view (creator) != "first")
      return 11;
  }

  library.browse ().hover ({});
  dialog = export_dialog ();
  _click (GTK_WIDGET (dialog), "export");
  wait ();
  library.run ("messages");
  _wait ([] { return _window ("messages"); }, "messages");
  dialog = _window ("messages");
  auto *text = _find (GTK_WIDGET (dialog),
                      [] (GtkWidget *w) { return GTK_IS_TEXT_VIEW (w); });
  auto *buffer = gtk_text_view_get_buffer (GTK_TEXT_VIEW (text));
  GtkTextIter first, last;
  gtk_text_buffer_get_bounds (buffer, &first, &last);
  g_autofree char *lines
      = gtk_text_buffer_get_text (buffer, &first, &last, true);
  if (!strstr (lines, "delivered") || !strstr (lines, "skipped")
      || !strstr (lines, "canceled"))
    return 12;
  gtk_window_close (dialog);

  if (!library.open (id))
    return 14;
  wait ();
  if (!library.run ("add_exposure"))
    g_error ("missing add exposure");
  const auto live = library.editor ()->current ();
  auto *slider = library.editor ()->exposure_slider (
      live->document.editor.current ()->stack.back ().id);
  if (!slider)
    return 15;
  gtk_spin_button_set_value (bauhaus::entry (slider), 1);
  const auto captured = live->document.editor.current ();
  if (!live->document.dirty ())
    return 16;
  dialog = export_dialog ();
  gtk_editable_set_text (GTK_EDITABLE (_field (dialog, "filename")), "live");
  _click (GTK_WIDGET (dialog), "export");
  if (!library.run ("undo"))
    g_error ("missing undo");
  if (captured == live->document.editor.current ()
      || !library.show ("lighttable"))
    return 17;
  wait ();
  const auto direct = paths.output / "direct.tif";
  export_output output{ direct };
  output.metadata["artist"] = "first";
  output.compression = 0;
  render_options request{ { 0, 0, 5, 3 } };
  request.depth = precision::u16;
  const auto target
      = bind_target ({ DT_COLORSPACE_SRGB, "", DT_INTENT_PERCEPTUAL, 0, 203 });
  auto reference = pin_export (captured, live->document.resources, request,
                               output, target);
  if (deliver_file (reference).status != file_status::delivered)
    return 18;
  const auto bytes = pinned_source::read (paths.output / "live.tif");
  if (!bytes || bytes->id () != pinned_source::read (direct)->id ()
      || bytes->id () == pinned_source::read (delivered)->id ())
    return 19;

  dialog = export_dialog ();
  _select (dialog, "format", "TIFF");
  _select (dialog, "precision", "16-bit float");
  _select (dialog, "profile", "PQ Rec2020 RGB");
  gtk_editable_set_text (GTK_EDITABLE (_field (dialog, "filename")), "hdr");
  _click (GTK_WIDGET (dialog), "export");
  wait ();
  std::unique_ptr<TIFF, decltype (&TIFFClose)> hdr (
      TIFFOpen ((paths.output / "hdr.tif").c_str (), "r"), TIFFClose);
  std::uint16_t bits, type;
  if (!hdr || !TIFFGetField (hdr.get (), TIFFTAG_BITSPERSAMPLE, &bits)
      || bits != 16 || !TIFFGetField (hdr.get (), TIFFTAG_SAMPLEFORMAT, &type)
      || type != SAMPLEFORMAT_IEEEFP)
    return 20;
  gtk_window_close (host);
  return 0;
}

int
main ()
{
  cases::profile paths;
  g_set_prgname ("darktable");
  g_set_application_name ("darktable");
  auto *app = gtk_application_new ("org.darktable.test.files",
                                   G_APPLICATION_NON_UNIQUE);
  if (!g_application_register (G_APPLICATION (app), nullptr, nullptr))
    return 1;
  const auto status = _workflow (app, paths);
  while (g_main_context_iteration (nullptr, false))
    {
    }
  if (gtk_application_get_windows (app))
    return 13;
  g_object_unref (app);
  return status;
}
