/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "codecs/decoders/decoder.h"
#include "codecs/icc.h"
#include "codecs/input.h"
#include "tests/unit/DESK/steps.h"
#include "tests/unit/INPUT/fixtures.h"
#include "tests/unit/support/gtk_x11.h"
#include "tests/unit/support/press.h"
#include "tests/unit/support/profile.h"
#include "ui/gui/preferences_dialogs.hpp"
#include "ui/libs/file_jobs.hpp"
#include "ui/panels/color_boundary.hpp"

#include <fstream>
#include <latch>

using namespace dt;
using cases::check, cases::wait;
namespace fs = std::filesystem;

static void
_install (const fs::path &path, const pinned_asset &profile, const char *name)
{
  const auto file = icc::open (profile);
  const std::unique_ptr<cmsMLU, decltype (&cmsMLUfree)> label (
      cmsMLUalloc (nullptr, 1), cmsMLUfree);
  check (
      label && cmsMLUsetASCII (label.get (), "en", "US", name)
      && cmsWriteTag (file.get (), cmsSigProfileDescriptionTag, label.get ())
      && cmsSaveProfileToFile (file.get (), path.c_str ()));
}

static GtkWidget *
_field (GtkWindow *window, GType type, const char *label)
{
  auto *field
      = cases::find (GTK_WIDGET (window),
                     [&] (GtkWidget *widget)
                       {
                         if (!G_TYPE_CHECK_INSTANCE_TYPE (widget, type))
                           return false;
                         g_autofree char *mismatch
                             = gtk_test_accessible_check_property (
                                 GTK_ACCESSIBLE (widget),
                                 GTK_ACCESSIBLE_PROPERTY_LABEL, label, -1);
                         return !mismatch;
                       });
  if (!field)
    g_error ("missing field %s", label);
  return field;
}

static GtkDropDown *
_list (GtkWindow *window, const char *name)
{
  return GTK_DROP_DOWN (_field (window, GTK_TYPE_DROP_DOWN, name));
}

static std::vector<std::string>
_options (GtkDropDown *list)
{
  auto *items = gtk_drop_down_get_model (list);
  std::vector<std::string> names;
  for (unsigned i = 0; i < g_list_model_get_n_items (items); ++i)
    names.emplace_back (
        gtk_string_list_get_string (GTK_STRING_LIST (items), i));
  return names;
}

static void
_choose (GtkDropDown *list, std::string_view name, int occurrence = 0)
{
  const auto names = _options (list);
  for (unsigned i = 0; i < names.size (); ++i)
    if (names[i] == name && !occurrence--)
      {
        gtk_drop_down_set_selected (list, i);
        return;
      }
  g_error ("missing profile %s", std::string (name).c_str ());
}

static std::string
_selected (GtkDropDown *list)
{
  return _options (list).at (gtk_drop_down_get_selected (list));
}

static void
_hint (auto *widget, std::string_view expected)
{
  const auto *text = gtk_widget_get_tooltip_markup (GTK_WIDGET (widget));
  check (text && std::string_view (text).contains (expected));
}

static void
_locations (const cases::profile &paths)
{
  const auto config = paths.home / "settings",
             data = paths.home / "share & data";
  const auto scan
      = [&] { return files::discover_profiles (config, {}, data); };
  check (scan ().input.empty () && scan ().output.empty ());
  const auto in = data / "color/in", out = data / "color/out";
  fs::create_directories (in);
  fs::create_directories (out);
  const auto rgb = linear_icc (DT_COLORSPACE_LIN_REC709);
  _install (in / "camera.iCc", rgb, "Camera");
  _install (out / "paper.ICM", rgb, "paper");
  _install (out / "device.icc", builtin_icc (DT_COLORSPACE_DISPLAY_P3),
            "ZOOM");
  _install (out / "device.txt", rgb, "wrong suffix");
  _install (out / "xyz.icc", builtin_icc (DT_COLORSPACE_XYZ),
            "wrong channels");
  std::ofstream (out / "broken.icc") << "not an ICC";
  fs::create_symlink ("absent", out / "missing.icc");
  fs::create_directory (out / "folder.icc");
  const auto found = scan ();
  check (found.input.size () == 1 && found.input.front ().name == "Camera");
  check (found.output.size () == 2 && found.output.front ().name == "paper"
         && found.output.back ().name == "ZOOM");
  fs::create_directories (config / "color/in");
  check (scan ().input.empty () && scan ().output.size () == 2);
  fs::create_directories (config / "color/out");
  _install (config / "color/out/private.icc", rgb, "local");
  check (scan ().output.size () == 1
         && scan ().output.front ().name == "local");

  // discovery may finish after a saved selection has already been displayed
  const auto &paper = found.output.front ();
  dt_color_target_t initial{ DT_COLORSPACE_FILE, "",
                             DT_INTENT_RELATIVE_COLORIMETRIC, 1, 406 };
  g_strlcpy (initial.filename, paper.path.c_str (), sizeof initial.filename);
  const auto box
      = gtk::hold (GTK_BOX (gtk_box_new (GTK_ORIENTATION_VERTICAL, 0)));
  files::profile_library library;
  files::profile_fields fields (box.get (), initial, true);
  fields.install (library);
  check (_selected (fields.type) == "ICC file");
  library.publish (found);
  _hint (fields.type, "share &amp; data/color/out");
  _hint (fields.type, "settings/color/out");
  check (_selected (fields.type) == "paper" && fields.settings () == initial);
  fs::remove (paper.path);
  check (fields.target ()->profile == paper.asset);
  _choose (fields.type, "ICC file");
  bool missing = false;
  try
    {
      fields.target ();
    }
  catch (const std::invalid_argument &)
    {
      missing = true;
    }
  check (missing);
  _install (paper.path, builtin_icc (DT_COLORSPACE_SRGB), "changed");
  check (fields.target ()->profile == pinned_asset::read (paper.path));
  fields.set (initial);
  const auto &other = found.output.back ();
  gtk_editable_set_text (GTK_EDITABLE (fields.icc), other.path.c_str ());
  check (_selected (fields.type) == "ICC file"
         && fields.target ()->profile == other.asset);
  fields.set (initial);
  check (_selected (fields.type) == "paper"
         && fields.target ()->profile == paper.asset);
}

static void
_typing (const cases::profile &paths)
{
  const auto config = paths.home / "typing";
  const auto path = config / "color/out/linear.icc";
  fs::create_directories (path.parent_path ());
  _install (path, linear_icc (DT_COLORSPACE_LIN_REC709), "display");
  const auto printer = config / "press.icc";
  _install (printer, cases::press (true), "inks");
  work_queue workers;
  const auto library = std::make_shared<files::profile_library> ();
  auto initial = default_export (export_format::tiff);
  initial.target.type = DT_COLORSPACE_FILE;
  g_strlcpy (initial.target.filename, printer.c_str (),
             sizeof initial.target.filename);
  auto *window = GTK_WINDOW (gtk_window_new ());
  auto *box = GTK_BOX (gtk_box_new (GTK_ORIENTATION_VERTICAL, 0));
  auto *overlay = gtk_overlay_new ();
  gtk_overlay_set_child (GTK_OVERLAY (overlay), GTK_WIDGET (box));
  gtk_window_set_child (window, overlay);
  const auto read
      = export_controls (box, initial, false, {}, workers, library);
  gtk_window_present (window);
  auto *profile = _list (window, "profile");
  auto *entry = GTK_EDITABLE (_field (window, GTK_TYPE_ENTRY, "ICC file"));
  auto *intent = GTK_WIDGET (_list (window, "intent"));
  auto *peak = _field (window, GTK_TYPE_SPIN_BUTTON, "peak (nits)");
  wait ([&] { return gtk_widget_get_mapped (intent); });
  auto *filename = _field (window, GTK_TYPE_ENTRY, "filename");
  cases::send ("windowfocus --sync");
  check (gtk_widget_grab_focus (filename));
  gtk_editable_set_text (GTK_EDITABLE (filename), "$(Xmp.dc.ti");
  gtk_editable_set_position (GTK_EDITABLE (filename), -1);
  cases::send ("key Down Return");
  wait ([&] { return read ().pattern == "$(Xmp.dc.title)"; });
  gtk_editable_set_text (entry, path.c_str ());
  library->publish (files::discover_profiles (config, {}));
  check (_selected (profile) == "ICC file");
  wait ([&] { return gtk_widget_get_mapped (peak); });
  check (!gtk_widget_get_mapped (intent));

  const auto blocked = [&] (auto finish)
    {
      std::latch release{ 1 };
      check (workers.submit ([&] (std::stop_token) { release.wait (); })
                 .has_value ());
      gtk_editable_set_text (entry, "incomplete");
      gtk_editable_set_text (entry, printer.c_str ());
      cases::run_for (.25);
      check (!gtk_widget_get_mapped (intent) && !gtk_widget_get_mapped (peak));
      const auto selected = read ();
      check (selected.target.type == DT_COLORSPACE_FILE
             && !selected.delivery.profile
             && selected.target.filename == printer.string ());
      finish ();
      release.count_down ();
      workers.submit ([] (std::stop_token) {})->get ();
      while (g_main_context_iteration (nullptr, false))
        {
        }
    };
  blocked ([&] { _choose (profile, "display"); });
  check (gtk_widget_get_mapped (peak) && !gtk_widget_get_mapped (intent)
         && read ().delivery.profile->profile == pinned_asset::read (path));
  _choose (profile, "image output");
  check (!read ().delivery.profile
         && read ().target.type == DT_COLORSPACE_NONE);
  _choose (profile, "ICC file");
  blocked ([&] { gtk_window_destroy (window); });
}

static void
_proof (desk &d, const pinned_asset &device)
{
  check (d.run ("proof"));
  auto *menu
      = GTK_MENU_BUTTON (_field (d.window (), GTK_TYPE_MENU_BUTTON, "device"));
  _hint (menu, "softproof ICC profiles");
  _hint (menu, "private/color/out");
  wait ([&] { return gtk_widget_get_mapped (GTK_WIDGET (menu)); });
  gtk_menu_button_popup (menu);
  auto *list = GTK_WIDGET (gtk_menu_button_get_popover (menu));
  wait ([&] { return cases::button (list, "press"); });
  check (!cases::button (list, "output only"));
  cases::click (list, "press");
  wait ([&] { return d.editor ()->proofing () && !d.busy (); });
  const auto frame = d.editor ()->view ()->accepted ()->frame;
  check (frame->display->proof->profile == device);
  const auto popup = gtk::hold (GTK_POPOVER (
      gtk_widget_get_ancestor (GTK_WIDGET (menu), GTK_TYPE_POPOVER)));
  gtk_popover_popdown (popup.get ());
}

static void
_export (desk &d, const cases::profile &paths, const fs::path &file,
         const pinned_asset &press)
{
  check (d.run ("export/options"));
  wait ([] { return cases::window ("export photographs"); });
  auto *dialog = cases::window ("export photographs");
  _choose (_list (dialog, "format"), "TIFF");
  auto *profile = _list (dialog, "profile");
  check (_selected (profile) == "image output");
  _hint (profile, "output ICC profiles");
  _choose (profile, "press");
  auto *path = GTK_ENTRY (_field (dialog, GTK_TYPE_ENTRY, "ICC file"));
  check (files::read (path) == file.string ()
         && gtk_editable_get_position (GTK_EDITABLE (path))
                == g_utf8_strlen (file.c_str (), -1));
  auto *folder = _field (dialog, GTK_TYPE_ENTRY, "folder");
  gtk_editable_set_text (GTK_EDITABLE (folder), paths.output.c_str ());
  // a queued separation uses exactly the ICC for which the name was shown
  _install (file, builtin_icc (DT_COLORSPACE_SRGB), "replacement");
  cases::click (GTK_WIDGET (dialog), "export");
  const auto delivered = paths.output / "chart.tif";
  wait ([&] { return !d.busy () && fs::is_regular_file (delivered); });
  const auto reopened
      = decode_source (pinned_source::read (delivered).value ());
  check (reopened.facts.samples == color_model::cmyk
         && reopened.facts.embedded_profile == press);
  // a different target cannot inherit the bytes of a previously bound file
  auto s = default_export (export_format::tiff);
  s.target.type = DT_COLORSPACE_FILE;
  g_strlcpy (s.target.filename, file.c_str (), sizeof s.target.filename);
  s.delivery.profile = bind_target (s.target, press);
  const auto other = paths.home / "other.icc";
  _install (other, builtin_icc (DT_COLORSPACE_DISPLAY_P3), "new target");
  g_strlcpy (s.target.filename, other.c_str (), sizeof s.target.filename);
  const auto id = d.editor ()->current ()->document.version ().id;
  const auto batches
      = capture_exports (d.store (), std::array{ id }, std::array{ s });
  const auto held = pinned_asset::read (other).value ();
  check (batches.front ().delivery.profile->profile == held);
  fs::remove (other);
  const auto outcomes = run_exports (batches);
  check (outcomes.size () == 1 && outcomes.front ().file
         && outcomes.front ().file->status == file_status::delivered);
  const auto published = pinned_source::read (outcomes.front ().path).value ();
  check (decode_source (published).facts.embedded_profile == held);
}

static void
_edit (GtkApplication *app, const cases::profile &paths)
{
  const auto config = paths.config / "private";
  const auto in = config / "color/in", out = config / "color/out";
  fs::create_directories (in);
  fs::create_directories (out);
  const auto linear = input_profile (
      { .713, .293, .165, .830, .128, .044, .32168, .33767 }, 1.);
  const auto custom = in / "camera.ICM", print = out / "printer.icc";
  const auto inks = out / "inks.icc";
  _install (custom, linear, "Studio");
  _install (in / "alpha.icc", builtin_icc (DT_COLORSPACE_SRGB), "Studio");
  _install (print, linear, "Paper");
  _install (in / "press.icc", cases::press (true), "CMYK input");
  _install (in / "forward.icc", cases::press (false), "missing inverse");
  _install (inks, cases::press (true), "press");
  _install (out / "forward.icc", cases::press (false), "output only");
  const auto input = pinned_asset::read (custom).value ();
  const auto output = pinned_asset::read (print).value ();
  const auto press = pinned_asset::read (inks).value ();
  const auto file = paths.home / "chart.tif";
  const auto embedded = paths.home / "embedded.icc";
  _install (embedded, builtin_icc (DT_COLORSPACE_DISPLAY_P3),
            "Camera & <lens>");
  cases::write_chart (file, 1, false, pinned_asset::read (embedded)->bytes ());
  const auto settings = config / "settings.ini";
  const auto id = [&]
    {
      cases::desktop d (app, paths.database, settings);
      import_files (d, { file }, true);
      wait (
          [&]
            { return !d.busy () && d.editor () && d.editor ()->current (); });
      auto &room = *d.editor ();
      check (room.panels ()->focus (input_colors)
             && room.panels ()->focus (output_colors));
      const auto image = room.current ();
      auto &editor = image->document.editor;
      const auto before = editor.current ();
      auto *source = _list (d.window (), "input profile");
      auto *target = _list (d.window (), "output profile");
      auto *working = _list (d.window (), "working profile");
      _hint (source, "private/color/in");
      _hint (source, "Camera &amp; &lt;lens&gt;");
      _hint (source, "type: <b>Matrix</b>");
      _hint (target, "private/color/out");
      _hint (target, "share/darktable/color/out");
      wait (
          [&]
            { return std::ranges::count (_options (source), "Studio") == 2; });
      check (!std::ranges::contains (_options (source), "CMYK input")
             && !std::ranges::contains (_options (source), "Paper")
             && !std::ranges::contains (_options (target), "Studio")
             && std::ranges::contains (_options (target), "output only"));
      check (_options (working)
             == std::vector<std::string>{ "linear Rec709 RGB",
                                          "linear Rec2020 RGB",
                                          "linear ProPhoto RGB" });
      check (_selected (working) == "linear Rec2020 RGB"
             && editor.current () == before);
      _choose (source, "Studio");
      check (editor.current ()->color.icc
             == pinned_asset::read (in / "alpha.icc")->id ());
      _choose (source, "Studio", 1);
      check (editor.current ()->color.icc == input.id ());
      _choose (target, "Paper");
      const auto saved = editor.current ();
      check (saved->output_profile == output.id ()
             && !*saved->output.filename);
      wait ([&] { return !d.busy (); });
      check (room.displayed_original ()->facts.assigned.icc == input
             && room.view ()->accepted ()->frame->delivery.profile == output);
      _choose (target, "press");
      check (editor.current ()->output_profile == press.id ());
      const auto prior = editor.current ();
      _choose (_list (d.window (), "output intent"), "saturation");
      check (editor.current () == prior && _selected (target) == "press");
      check (image->actions.send (editor.id (), undo{})
             == action_result::changed);
      check (editor.current () == saved && _selected (target) == "Paper");
      _proof (d, press);
      check (room.view ()->accepted ()->frame->delivery.profile == output);
      check (room.save ());
      wait ([&] { return !image->document.dirty () && !d.busy (); });
      _export (d, paths, inks, press);
      check (editor.current () == saved);
      return image->document.version ().id;
    }();

  fs::rename (custom, in / "aaa.icc");
  _install (print, builtin_icc (DT_COLORSPACE_SRGB), "Paper");
  cases::desktop d (app, paths.database, settings);
  check (d.open (id));
  wait ([&] { return !d.busy () && d.editor ()->current (); });
  auto &room = *d.editor ();
  check (room.panels ()->focus (input_colors)
         && room.panels ()->focus (output_colors));
  auto *source = _list (d.window (), "input profile");
  auto *target = _list (d.window (), "output profile");
  const auto image = room.current ();
  auto &editor = image->document.editor;
  const auto reopened = editor.current ();
  wait ([&] { return _selected (source) == "Studio"; });
  check (_selected (target) == "ICC file" && editor.current () == reopened);
  check (room.displayed_original ()->facts.assigned.icc == input
         && room.view ()->accepted ()->frame->delivery.profile == output);
  _choose (source, "Studio", 1);
  check (editor.current ()->color.icc != input.id ());
  check (image->actions.send (editor.id (), undo{}) == action_result::changed);
  check (editor.current () == reopened);
  _choose (target, "Paper");
  check (editor.current ()->output_profile
         == pinned_asset::read (print)->id ());
  check (image->actions.send (editor.id (), undo{}) == action_result::changed);
  check (editor.current () == reopened && _selected (target) == "ICC file");
  wait ([&] { return !d.busy (); });
}

static void
_cmyk (GtkApplication *app, const cases::profile &paths)
{
  const auto config = paths.config / "private";
  cases::desktop d (app, paths.home / "inks.db", config / "settings.ini");
  import_files (d, { paths.output / "chart.tif" }, true);
  wait ([&] { return !d.busy () && d.editor () && d.editor ()->current (); });
  auto &room = *d.editor ();
  check (room.panels ()->focus (input_colors));
  auto *source = _list (d.window (), "input profile");
  wait ([&]
          { return std::ranges::contains (_options (source), "CMYK input"); });
  check (!std::ranges::contains (_options (source), "Studio")
         && !std::ranges::contains (_options (source), "missing inverse"));
  _choose (source, "CMYK input");
  wait ([&] { return !d.busy (); });
  check (room.displayed_original ()->facts.assigned.icc
         == pinned_asset::read (config / "color/in/press.icc"));
}

int
main ()
{
  cases::profile paths;
  g_log_set_writer_func (cases::popup_log, nullptr, nullptr);
  g_set_application_name ("darktable");
  g_autoptr (GtkApplication) app = gtk_application_new (
      "org.darktable.test.installedprofiles", G_APPLICATION_NON_UNIQUE);
  check (g_application_register (G_APPLICATION (app), nullptr, nullptr));
  _locations (paths);
  _typing (paths);
  _edit (app, paths);
  _cmyk (app, paths);
}
