/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

// the panels for the colors of a document, used as a user does

#include "codecs/dng_profile.h"
#include "codecs/input.h"
#include "ops/exposure/settings.h"
#include "tests/unit/COLOR_BOUNDARY/camera.h"
#include "tests/unit/COLOR_BOUNDARY/check.h"
#include "tests/unit/INPUT/fixtures.h"
#include "tests/unit/RECIPES/menu.h"
#include "tests/unit/support/edits.h"
#include "tests/unit/support/gtk_x11.h"
#include "tests/unit/support/press.h"
#include "tests/unit/support/profile.h"
#include "ui/bauhaus/controls.h"
#include "ui/gtk_ffi.hpp"
#include "ui/gui/preferences_dialogs.hpp"
#include "ui/libs/modulegroups.hpp"
#include "ui/panels/color_boundary.hpp"

#include <fstream>

using namespace dt;
using cases::check;

static GtkWidget *
_find (GtkWidget *root, const auto &match)
{
  if (match (root))
    return root;
  for (auto *w = gtk_widget_get_first_child (root); w;
       w = gtk_widget_get_next_sibling (w))
    if (auto *found = _find (w, match))
      return found;
  return nullptr;
}

static GtkLabel *
_label (GtkWidget *root, std::string_view text)
{
  return GTK_LABEL (_find (root,
                           [&] (GtkWidget *w)
                             {
                               return GTK_IS_LABEL (w)
                                      && gtk_label_get_text (GTK_LABEL (w))
                                             == text;
                             }));
}

// what a screen reader finds under this name
static GtkWidget *
_control (GtkWidget *root, GType type, const char *name)
{
  return _find (
      root,
      [&] (GtkWidget *w)
        {
          if (!G_TYPE_CHECK_INSTANCE_TYPE (w, type))
            return false;
          const std::unique_ptr<char, decltype (&g_free)> mismatch (
              gtk_test_accessible_check_property (
                  GTK_ACCESSIBLE (w), GTK_ACCESSIBLE_PROPERTY_LABEL, name, -1),
              g_free);
          return !mismatch;
        });
}

struct panel_desk
{
  GtkWindow *window = GTK_WINDOW (gtk_window_new ());
  GtkBox *box = GTK_BOX (gtk_box_new (GTK_ORIENTATION_VERTICAL, 0));
  work_queue workers;
  settings_store preferences;
  catalog_store store;
  edit_events events;
  version_id version;
  std::shared_ptr<bound_image> image;
  std::shared_ptr<const decoded_image> original;
  std::unique_ptr<panel_stack> panels;

  panel_desk (const cases::profile &paths, const std::filesystem::path &file)
      : preferences (paths.output / "choices.ini"), store (paths.database),
        version (import_source (store, events, file)),
        image (std::make_shared<bound_image> (store, version, events)),
        original (std::make_shared<const decoded_image> (
            decode_source (*pinned_source::read (file))))
  {
    image->document.editor.apply (cases::valid (*initial_edit (*original)));
    gtk_window_set_default_size (window, 320, 780);
    gtk_window_set_child (window, GTK_WIDGET (box));
    bind ();
    gtk_window_present (window);
    while (!gtk_widget_get_mapped (GTK_WIDGET (box)))
      g_main_context_iteration (nullptr, true);
    open_panels ();
  }
  ~panel_desk ()
  {
    panels.reset ();
    gtk_window_destroy (window);
  }

  void
  bind ()
  {
    panels.reset ();
    panels = std::make_unique<panel_stack> (
        box, store, image, events, exposure_facts{}, 0, editor_panels (),
        [] (auto) {}, nullptr, nullptr, original, nullptr,
        module_hooks{ .preferences = &preferences }, &workers);
  }

  void
  open_panels () const
  {
    // they are closed until the user needs them
    check (!gtk_widget_get_mapped (GTK_WIDGET (list ("input profile")))
           && !gtk_widget_get_mapped (GTK_WIDGET (list ("output profile"))));
    check (panels->focus (input_colors) && panels->focus (output_colors));
    gtk_test_widget_wait_for_draw (root ());
  }

  GtkWidget *
  root () const
  {
    return GTK_WIDGET (box);
  }
  GtkWidget *
  reset_button (const color_panel &panel) const
  {
    auto *title = _label (root (), panel.label);
    check (title);
    auto *heading
        = gtk_widget_get_ancestor (GTK_WIDGET (title), GTK_TYPE_TOGGLE_BUTTON);
    check (heading);
    auto *header = gtk_widget_get_parent (heading);
    check (!_find (header, [] (GtkWidget *w)
                     { return GTK_IS_CHECK_BUTTON (w) || GTK_IS_ENTRY (w); }));
    auto *reset
        = _find (header,
                 [] (GtkWidget *w)
                   {
                     return !g_strcmp0 (gtk_widget_get_tooltip_text (w),
                                        "reset parameters\nctrl+click to "
                                        "reapply any automatic presets");
                   });
    check (reset && gtk_widget_get_mapped (reset)
           && gtk_widget_get_focusable (reset));
    return reset;
  }

  void
  click_reset (const color_panel &panel, bool changes = true,
               std::source_location at = std::source_location::current ())
  {
    const auto before = steps ();
    g_signal_emit_by_name (reset_button (panel), "clicked");
    check (steps () == before + changes, at);
    check (gtk_widget_get_mapped (GTK_WIDGET (list (
               &panel == &input_colors ? "input profile" : "output profile"))),
           at);
  }

  const edit &
  now () const
  {
    return *image->document.editor.current ();
  }
  // before the present edit. an undone one does not count
  std::ptrdiff_t
  steps () const
  {
    const auto &editor = image->document.editor;
    const auto all = editor.revisions ();
    return std::ranges::find (all, editor.accepted ()) - all.begin ();
  }
  void
  send (edit_command command)
  {
    check (
        image->actions.send (image->document.editor.id (), std::move (command))
        == action_result::changed);
  }

  GtkDropDown *
  list (const char *name) const
  {
    auto *w = _control (root (), GTK_TYPE_DROP_DOWN, name);
    check (w != nullptr);
    return GTK_DROP_DOWN (w);
  }
  std::vector<std::string>
  options (const char *name) const
  {
    auto *items = GTK_STRING_LIST (gtk_drop_down_get_model (list (name)));
    std::vector<std::string> names;
    for (guint i = 0; i < g_list_model_get_n_items (G_LIST_MODEL (items)); ++i)
      names.emplace_back (gtk_string_list_get_string (items, i));
    return names;
  }
  std::string
  chosen (const char *name) const
  {
    return options (name).at (gtk_drop_down_get_selected (list (name)));
  }
  // one step in the history, or none
  void
  choose (const char *name, const char *option, bool changes = true,
          std::source_location at = std::source_location::current ())
  {
    const auto names = options (name);
    const auto it = std::ranges::find (names, option);
    check (it != names.end (), at);
    const auto before = steps ();
    gtk_drop_down_set_selected (list (name), it - names.begin ());
    check (steps () == before + changes, at);
  }
  void
  open (const char *field, const std::filesystem::path &file, bool changes,
        std::source_location at = std::source_location::current ())
  {
    auto *entry = _control (root (), GTK_TYPE_ENTRY, field);
    check (entry && gtk_widget_get_mapped (entry), at);
    const auto before = steps ();
    gtk_editable_set_text (GTK_EDITABLE (entry), file.c_str ());
    check (steps () == before);
    g_signal_emit_by_name (entry, "activate");
    check (steps () == before, at);
    finish_reads ();
    check (steps () == before + changes, at);
  }
  void
  finish_reads ()
  {
    // the queue has one worker, so the reply is ready by the next job
    workers.submit ([] (std::stop_token) {})->get ();
    while (g_main_context_iteration (nullptr, false))
      {
      }
  }
  // the reason that a panel shows
  std::string
  problem () const
  {
    auto *w = _find (root (),
                     [] (GtkWidget *w)
                       {
                         return GTK_IS_LABEL (w)
                                && gtk_widget_has_css_class (w, "error")
                                && gtk_widget_get_visible (w);
                       });
    return w ? gtk_label_get_text (GTK_LABEL (w)) : "";
  }
};

static std::filesystem::path
_write (const std::filesystem::path &path, const pinned_asset &asset)
{
  const auto bytes = asset.bytes ();
  std::ofstream (path, std::ios::binary)
      .write (reinterpret_cast<const char *> (bytes.data ()), bytes.size ());
  return path;
}

using names = std::vector<std::string>;

static names
_sensor_options (names specific)
{
  for (auto name :
       { "sRGB", "Adobe RGB (compatible)", "linear Rec709 RGB", "Rec709 RGB",
         "linear Rec2020 RGB", "PQ Rec2020 RGB", "HLG Rec2020 RGB",
         "PQ P3 RGB", "HLG P3 RGB", "Display P3 RGB",
         "Rec2020 RGB (sRGB transfer)", "linear ProPhoto RGB", "linear XYZ",
         "Lab", "linear infrared BGR", "BRG (for testing)",
         "ICC or DCP file" })
    specific.emplace_back (name);
  return specific;
}

static void
_special (panel_desk &d)
{
  const auto start = d.now ();
  for (const auto &[name, type] :
       { std::pair{ "linear XYZ", DT_COLORSPACE_XYZ },
         std::pair{ "Lab", DT_COLORSPACE_LAB },
         std::pair{ "linear infrared BGR", DT_COLORSPACE_INFRARED },
         std::pair{ "BRG (for testing)", DT_COLORSPACE_BRG } })
    {
      d.choose ("input profile", name);
      check (d.now ().color.profile == type
             && d.now ().working == start.working);
      d.send (undo{});
      check (d.now () == start);
    }
}

static void
_optional (const cases::profile &paths)
{
  const auto file = paths.home / "optional.tif";
  cases::write_chart (file, 1, false);
  panel_desk d (paths, file);
  for (bool allow : { false, true })
    {
      d.preferences.override (allow ? "color/allow_lab_output=1"
                                    : "color/allow_lab_output=0");
      d.bind ();
      d.open_panels ();
      const auto outputs = d.options ("output profile");
      check (std::ranges::contains (outputs, "linear XYZ") == allow
             && !std::ranges::contains (outputs, "Lab")
             && !std::ranges::contains (outputs, "linear infrared BGR"));
      const auto start = d.now ();
      d.choose ("output profile", "BRG (for testing)");
      check (d.now ().output.type == DT_COLORSPACE_BRG);
      d.send (undo{});
      check (d.now () == start);
      if (!allow)
        check (cases::refuses (
            [&]
              {
                auto target = d.now ().output;
                target.type = DT_COLORSPACE_XYZ;
                color_document{ d.image, d.original, d.workers }.change (
                    { .output = output_color{ target } });
              }));
      if (allow)
        {
          d.choose ("output profile", "linear XYZ");
          check (d.now ().output.type == DT_COLORSPACE_XYZ);
        }
      auto box
          = gtk::hold (GTK_BOX (gtk_box_new (GTK_ORIENTATION_VERTICAL, 0)));
      files::profile_fields fields (box.get (), DT_COLOR_TARGET_NONE, true,
                                    allow);
      auto *items = GTK_STRING_LIST (gtk_drop_down_get_model (fields.type));
      for (unsigned i = 0; i < outputs.size (); ++i)
        check (outputs[i] == gtk_string_list_get_string (items, i));
      const auto wanted = allow ? "linear XYZ" : "BRG (for testing)";
      gtk_drop_down_set_selected (
          fields.type, std::ranges::find (outputs, wanted) - outputs.begin ());
      check (fields.target ()->settings.type
             == (allow ? DT_COLORSPACE_XYZ : DT_COLORSPACE_BRG));
    }
  check (d.image->document.save (d.store, d.events));
  d.image = std::make_shared<bound_image> (d.store, d.version, d.events);
  d.preferences.override ("color/allow_lab_output=0");
  d.bind ();
  d.open_panels ();
  check (d.chosen ("output profile") == "linear XYZ");
}

static void
_picture (const cases::profile &paths)
{
  const auto file = paths.home / "chart.tif";
  cases::write_chart (file);
  panel_desk d (paths, file);
  // no instance is needed. the input comes first, the output last
  check (d.now ().stack.empty ());
  auto *first = _label (d.root (), "input color profile"),
       *last = _label (d.root (), "output color profile");
  check (first && last);
  graphene_point_t p;
  check (gtk_widget_compute_point (GTK_WIDGET (last), GTK_WIDGET (first),
                                   graphene_point_init (&p, 0, 0), &p)
         && p.y > 0);
  for (const auto *panel : { &input_colors, &output_colors })
    {
      auto *menu = d.panels->menu (*panel);
      cases::wait_presets (menu);
      auto *focus = gtk_window_get_focus (d.window);
      check (focus && gtk_widget_is_ancestor (focus, GTK_WIDGET (menu)));
      check (menu && _label (GTK_WIDGET (menu), "store new preset...")
             && !_label (GTK_WIDGET (menu), "reset")
             && !_label (GTK_WIDGET (menu), "manage presets..."));
      gtk_popover_popdown (menu);
    }
  _special (d);
  const auto inputs = d.options ("input profile");
  check (std::ranges::find (inputs, "camera matrix") == inputs.end ()
         && std::ranges::find (inputs, "embedded profile") == inputs.end ());
  check (std::ranges::count (inputs, d.chosen ("input profile")) == 1);
  check (d.options ("working profile")
         == names{ "linear Rec709 RGB", "linear Rec2020 RGB",
                   "linear ProPhoto RGB" });
  const auto start = d.now ();

  // each choice is a step, and undo takes the controls along
  d.choose ("input profile", "Display P3 RGB");
  check (d.now ().color == input_color{ DT_COLORSPACE_DISPLAY_P3 });
  check (d.chosen ("working profile") == "linear Rec2020 RGB");
  d.choose ("working profile", "linear Rec709 RGB");
  check (d.now ().working == DT_COLORSPACE_LIN_REC709);
  check (d.options ("gamut clipping")
         == names{ "off", "sRGB", "Adobe RGB (compatible)",
                   "linear Rec709 RGB", "linear Rec2020 RGB" });
  d.choose ("gamut clipping", "Adobe RGB (compatible)");
  check (
      d.now ().color
      == input_color{ DT_COLORSPACE_DISPLAY_P3, {}, color_gamut::adobe_rgb });
  d.send (undo{});
  check (d.chosen ("gamut clipping") == "off");
  d.send (undo{});
  check (d.chosen ("working profile") == "linear Rec2020 RGB");
  d.send (undo{});
  check (d.now () == start && d.chosen ("input profile") == inputs.front ());
  for (int i = 0; i < 3; ++i)
    d.send (redo{});
  check (d.chosen ("input profile") == "Display P3 RGB"
         && d.chosen ("gamut clipping") == "Adobe RGB (compatible)");
  d.choose ("output profile", "Adobe RGB (compatible)");
  const auto adjusted = d.now ();
  auto input_reset = adjusted;
  input_reset.color = start.color;
  input_reset.working = start.working;
  d.click_reset (input_colors);
  check (d.now () == input_reset);
  d.click_reset (input_colors, false);
  d.send (undo{});
  check (d.now () == adjusted);
  d.send (redo{});
  check (d.now () == input_reset);
  d.click_reset (output_colors);
  check (d.now () == start);

  // a file. what does not fit is refused with a reason
  const auto p3 = builtin_icc (DT_COLORSPACE_DISPLAY_P3),
             inks = cases::press (true);
  const auto icc = _write (paths.output / "p3.icc", p3),
             ink = _write (paths.output / "press.icc", inks),
             dcp = _write (paths.output / "camera.dcp",
                           pinned_asset (cases::dcp_file ({})));
  d.choose ("input profile", "ICC file", false);
  for (const auto &unusable : { ink, dcp, paths.output / "missing", file })
    {
      d.open ("file", unusable, false);
      check (!d.problem ().empty () && d.now () == start
             && d.chosen ("input profile") == inputs.front ());
      d.choose ("input profile", "ICC file", false);
      check (d.problem ().empty ());
    }
  // a read finishing after a different choice cannot take its place
  auto *pending = _control (d.root (), GTK_TYPE_ENTRY, "file");
  gtk_editable_set_text (GTK_EDITABLE (pending), icc.c_str ());
  g_signal_emit_by_name (pending, "activate");
  d.choose ("input profile", "Display P3 RGB");
  d.finish_reads ();
  check (d.now ().color.profile == DT_COLORSPACE_DISPLAY_P3);
  check (d.panels->reset (input_colors));
  d.choose ("input profile", "ICC file", false);
  gtk_editable_set_text (GTK_EDITABLE (pending), icc.c_str ());
  g_signal_emit_by_name (pending, "activate");
  d.click_reset (input_colors, false);
  d.finish_reads ();
  check (d.now () == start && d.chosen ("input profile") == inputs.front ());
  d.choose ("input profile", "ICC file", false);
  d.open ("file", icc, true);
  check (d.now ().color == input_color{ DT_COLORSPACE_FILE, p3.id () });
  // the document has the bytes, so the file can go
  std::filesystem::remove (icc);
  d.choose ("input profile", "sRGB");
  d.choose ("input profile", "ICC file");
  check (d.now ().color.icc == p3.id ());
  check (d.image->document.save (d.store, d.events));
  d.image = std::make_shared<bound_image> (d.store, d.version, d.events);
  d.bind ();
  d.open_panels ();
  check (d.chosen ("input profile") == "ICC file");
  auto *path = _control (d.root (), GTK_TYPE_ENTRY, "file");
  check (gtk_entry_get_placeholder_text (GTK_ENTRY (path))
         == profile_name (p3));

  // the output
  check (d.chosen ("output profile") == "sRGB (web-safe)"
         && d.chosen ("output intent") == "perceptual");
  d.choose ("output profile", "Adobe RGB (compatible)");
  auto *intent = GTK_WIDGET (d.list ("output intent"));
  check (!gtk_widget_get_mapped (intent));
  auto *bpc
      = _find (d.root (),
               [] (GtkWidget *w)
                 {
                   return GTK_IS_CHECK_BUTTON (w)
                          && gtk_check_button_get_label (GTK_CHECK_BUTTON (w));
                 });
  check (bpc && !gtk_widget_get_mapped (bpc));
  const auto visible_peak = [&]
    {
      return _find (d.root (),
                    [] (GtkWidget *w)
                      {
                        return gtk_widget_has_css_class (w, "bauhaus-slider")
                               && gtk_widget_get_mapped (w)
                               && _label (w, "target peak");
                      });
    };
  check (!visible_peak ());
  d.choose ("output profile", "PQ Rec2020 RGB");
  auto *peak = visible_peak ();
  check (peak && d.now ().output.peak == DT_HDR_DEFAULT_PEAK_NITS);
  auto *spin = bauhaus::entry (peak);
  check (gtk_adjustment_get_lower (gtk_spin_button_get_adjustment (spin))
         == 204);
  d.choose ("output profile", "ICC file", false);
  check (!visible_peak () && !d.problem ().empty ());
  d.choose ("output profile", "PQ Rec2020 RGB", false);
  check (visible_peak () == peak && d.problem ().empty ()
         && !gtk_widget_get_mapped (
             _control (d.root (), GTK_TYPE_ENTRY, "ICC file")));
  gtk_spin_button_set_value (spin, 600);
  check (d.now ().output.peak == 600);
  d.choose ("output profile", "HLG Rec2020 RGB");
  check (!visible_peak () && d.now ().output.peak == DT_HDR_HLG_PEAK_NITS);
  d.send (undo{});
  check (d.now ().output.peak == 600);
  d.send (undo{});
  d.send (undo{});
  check (d.now ().output.peak == 203
         && d.chosen ("output profile") == "Adobe RGB (compatible)");

  // a stored peak can predate the bounds of its profile
  for (auto type : { DT_COLORSPACE_PQ_REC2020, DT_COLORSPACE_LIN_REC2020 })
    {
      auto target = edit{}.output;
      target.type = type;
      target.peak = type == DT_COLORSPACE_PQ_REC2020 ? 203 : 0;
      d.send (set_colors{ { .output = output_color{ target } } });
      check (d.now ().output == target && visible_peak ()
             && gtk_spin_button_get_value (bauhaus::entry (visible_peak ()))
                    == (type == DT_COLORSPACE_PQ_REC2020 ? 1000 : 203));
      d.send (undo{});
    }

  // a choice that still lacks its file stays while something else changes
  d.choose ("output profile", "ICC file", false);
  check (d.problem () == "output profile not found");
  d.send (set_colors{ { .working = DT_COLORSPACE_PROPHOTO_RGB } });
  check (d.chosen ("output profile") == "ICC file");
  const auto before = d.now ();
  for (const auto &unusable : { dcp, paths.output / "missing" })
    {
      d.open ("ICC file", unusable, false);
      check (!d.problem ().empty () && d.now () == before
             && d.chosen ("output profile") == "Adobe RGB (compatible)");
      d.choose ("output profile", "ICC file", false);
    }
  d.open ("ICC file", ink, true);
  check (d.now ().output_profile == inks.id () && !*d.now ().output.filename);
  std::filesystem::remove (ink);
  check (gtk_widget_get_mapped (intent) && !gtk_widget_get_mapped (bpc));
  d.choose ("output intent", "relative colorimetric");
  check (gtk_widget_get_mapped (bpc) && d.now ().output.bpc);
  gtk_check_button_set_active (GTK_CHECK_BUTTON (bpc), false);
  check (!d.now ().output.bpc);
  // this one has no tables for it
  d.choose ("output intent", "saturation", false);
  check (!d.problem ().empty ()
         && d.chosen ("output intent") == "relative colorimetric");
  d.choose ("output intent", "perceptual");
  check (d.problem ().empty () && !gtk_widget_get_mapped (bpc));
  d.choose ("output intent", "relative colorimetric");
  check (gtk_widget_get_mapped (bpc) && !d.now ().output.bpc);
  save_color_preset (
      d.store, "colorout", "print",
      { { .output = output_color{ d.now ().output, inks.id () } },
        { { inks.id (), inks } } });
  d.choose ("output profile", "sRGB (web-safe)");
  check (!d.now ().output_profile && !*d.now ().output.filename);
  d.choose ("output profile", "ICC file");
  check (d.now ().output_profile == inks.id ());
  const auto linear = linear_icc (DT_COLORSPACE_LIN_REC709);
  d.open ("ICC file", _write (paths.output / "linear.icc", linear), true);
  check (!gtk_widget_get_mapped (intent) && !gtk_widget_get_mapped (bpc)
         && visible_peak ());
  gtk_spin_button_set_value (bauhaus::entry (visible_peak ()), 406);
  check (d.now ().output.peak == 406);
  d.panels->preset (output_colors, "print");
  check (d.now ().output_profile == inks.id () && gtk_widget_get_mapped (bpc)
         && !d.now ().output.bpc && !visible_peak ());
  d.send (undo{});
  check (d.now ().output_profile == linear.id () && d.now ().output.peak == 406
         && visible_peak ());
  const auto adjusted_output = d.now ();
  auto output_reset = adjusted_output;
  output_reset.output = start.output;
  output_reset.output_profile = start.output_profile;
  d.click_reset (output_colors);
  check (d.now () == output_reset);
  d.click_reset (output_colors, false);
  d.send (undo{});
  check (d.now () == adjusted_output);
  d.send (redo{});
  check (d.now () == output_reset);
  check (d.image->document.save (d.store, d.events));
  d.image = std::make_shared<bound_image> (d.store, d.version, d.events);
  d.bind ();
  d.open_panels ();
  check (d.now () == output_reset);

  check (d.chosen ("output profile") == "sRGB (web-safe)");

  // an instance between them changes nothing here
  d.send (add_instance{ { instance_id{ 5 }, exposure_settings{} } });
  gtk_test_widget_wait_for_draw (d.root ());
  check (d.chosen ("input profile") == "ICC file"
         && gtk_widget_get_mapped (GTK_WIDGET (d.list ("input profile"))));

  // a preset cannot silently change the other end of the document
  check (cases::refuses (
      [&]
        {
          save_color_preset (d.store, "colorin", "misplaced",
                             { { .output = output_color{ edit{}.output } } });
        }));
  // presets have their profiles with them
  save_color_preset (d.store, "colorin", "scanner",
                     { { .input = input_color{ DT_COLORSPACE_FILE, p3.id () },
                         .working = DT_COLORSPACE_PROPHOTO_RGB },
                       { { p3.id (), p3 } } });
  save_color_preset (
      d.store, "colorin", "press", // the wrong end of the document
      { { .input = input_color{ DT_COLORSPACE_FILE, inks.id () } },
        { { inks.id (), inks } } });
  save_color_preset (
      d.store, "colorout", "screen",
      { { .output = output_color{ { DT_COLORSPACE_DISPLAY_P3, "",
                                    DT_INTENT_PERCEPTUAL, 0, 203 } } } });
  save_preset (d.store, "scanner", { exposure_settings{ 2 }, { "ev" } });
  check (d.panels->preset (instance_id{ 5 }, "scanner"));
  d.panels->reset (input_colors);
  d.panels->preset (input_colors, "scanner");
  check (d.now ().color.icc == p3.id ()
         && d.chosen ("working profile") == "linear ProPhoto RGB");
  const auto kept = d.now ();
  check (cases::refuses ([&] { d.panels->preset (input_colors, "press"); })
         && d.now () == kept);
  auto *menu = d.panels->menu (output_colors);
  cases::wait_presets (menu);
  check (menu && !_label (GTK_WIDGET (menu), "reset")
         && _label (GTK_WIDGET (menu), "manage presets...")
         && _label (GTK_WIDGET (menu), "store new preset...")
         && _label (GTK_WIDGET (menu), "screen")
         && !_label (GTK_WIDGET (menu), "scanner")
         && !_label (GTK_WIDGET (menu), "remove"));
  check (cases::activate_preset (menu, "screen"));
  d.finish_reads ();
  check (d.chosen ("output profile") == "Display P3 RGB");

  check (d.panels->focus (input_colors)
         && !_label (d.root (), "edit settings"));
  d.panels->show (panel_page::history);
  const auto last_step = std::to_string (d.steps ()) + "   ";
  check (_label (d.root (), last_step + "output color profile")
         && !_label (d.root (), last_step + "edit settings"));
}

static void
_sensors (const cases::profile &paths)
{
  const auto no_matrix = paths.home / "unknown.dng";
  cases::write_sensor (no_matrix, { input_kind::bayer }, cases::sensor_signal,
                       [] (TIFF *t)
                         { TIFFUnsetField (t, TIFFTAG_COLORMATRIX1); });
  {
    panel_desk d (paths, no_matrix);
    check (d.chosen ("input profile") == "linear Rec709 RGB");
    d.choose ("input profile", "linear ProPhoto RGB");
    d.choose ("working profile", "linear Rec709 RGB");
    check (d.panels->reset (input_colors));
    check (d.now ().color.profile == DT_COLORSPACE_LIN_REC709
           && d.now ().working == DT_COLORSPACE_LIN_REC2020);
    save_color_preset (d.store, input_color_panel, "target defaults", {});
    d.choose ("input profile", "linear ProPhoto RGB");
    d.choose ("working profile", "linear Rec709 RGB");
    d.panels->preset (input_colors, "target defaults");
    check (d.now ().color.profile == DT_COLORSPACE_LIN_REC709
           && d.now ().working == DT_COLORSPACE_LIN_REC2020);
  }
  const auto matrix = paths.home / "matrix.dng";
  cases::write_sensor (
      matrix, { input_kind::bayer }, cases::sensor_signal,
      [] (TIFF *t)
        {
          TIFFSetField (t, TIFFTAG_MAKE, "Canon");
          TIFFSetField (t, TIFFTAG_UNIQUECAMERAMODEL, "Canon EOS 400D");
          cases::write_dng_profile (t, { .forward_a = {}, .forward_d65 = {} },
                                    { .5, 1, .7 });
        });
  {
    panel_desk d (paths, matrix);
    const auto original = d.now ();
    check (
        d.options ("input profile")
        == _sensor_options ({ "embedded matrix", "standard color matrix",
                              "enhanced color matrix", "vendor color matrix",
                              "alternate color matrix" }));
    const auto from_other = color_document{ d.image, d.original, d.workers };
    check (cases::refuses (
               [&]
                 {
                   from_other.change (
                       { .input = input_color{ DT_COLORSPACE_DNG_LOOK } });
                 })
           && d.now () == original);
    d.choose ("input profile", "standard color matrix");
    d.choose ("input profile", "vendor color matrix");
    d.choose ("gamut clipping", "sRGB");
    check (d.now ().color.gamut == color_gamut::srgb);
    d.choose ("gamut clipping", "linear Rec709 RGB");
    check (d.now ().color.gamut == color_gamut::rec709);
    d.send (undo{});
    save_color_preset (d.store, "colorin", "vendor",
                       { { .input = d.now ().color } });
    check (d.image->document.save (d.store, d.events));
    d.image = std::make_shared<bound_image> (d.store, d.version, d.events);
    d.bind ();
    d.open_panels ();
    check (d.chosen ("input profile") == "vendor color matrix"
           && d.chosen ("gamut clipping") == "sRGB");
    check (d.panels->reset (input_colors) && d.now () == original);
    d.panels->preset (input_colors, "vendor");
    check (d.now ().color.profile == DT_COLORSPACE_VENDOR_MATRIX);
  }
  const auto path = paths.home / "sensor.dng";
  cases::write_sensor (path, { input_kind::bayer, 32, true },
                       cases::sensor_signal, [] (TIFF *t)
                         { cases::write_dng_profile (t, {}, { .5, 1, .7 }); });
  const auto dcp = pinned_asset (cases::dcp_file ({}));
  const auto file = _write (paths.output / "camera.dcp", dcp);
  {
    panel_desk d (paths, path);
    check (d.options ("input profile")
           == _sensor_options ({ "embedded matrix", "DNG forward matrix",
                                 "standard color matrix" }));
    _special (d);
    const auto working = d.now ().working;
    for (auto name : { "sRGB", "Adobe RGB (compatible)", "Rec709 RGB",
                       "Display P3 RGB", "PQ P3 RGB", "HLG Rec2020 RGB" })
      {
        d.choose ("input profile", name);
        check (d.now ().working == working);
        d.send (undo{});
      }
    const auto original = d.now ();
    check (cases::refuses ([&] { d.panels->preset (input_colors, "vendor"); })
           && d.now () == original);
    d.choose ("input profile", "DNG forward matrix");
    check (d.now ().color.profile == DT_COLORSPACE_DNG_LOOK);
    d.choose ("input profile", "ICC or DCP file", false);
    d.open ("file", file, true);
    check (d.now ().color == input_color{ DT_COLORSPACE_FILE, dcp.id () });
    // the edit holds the profile and not its place in a list. on a photograph
    // with other choices it is still the same one
    const auto color = d.now ().color;
    const auto other = paths.home / "other.dng";
    cases::write_sensor (other, { input_kind::bayer }, cases::sensor_signal,
                         [] (TIFF *t)
                           { TIFFUnsetField (t, TIFFTAG_ASSHOTNEUTRAL); });
    panel_desk e (paths, other);
    check (
        e.options ("input profile")
        == _sensor_options ({ "embedded matrix", "standard color matrix" }));
    // D65 gives a negative response in red. without a recorded neutral,
    // a well-formed DCP file for this other camera cannot balance the sensor
    check (!e.original->facts.as_shot_neutral);
    const cases::matrix wrong{ -1, 0, 0, 0, 1, 0, 0, 0, 1 };
    const auto invalid = pinned_asset (
        cases::dcp_file ({ .color_a = wrong, .color_d65 = wrong }));
    const auto refused = _write (paths.output / "other.dcp", invalid);
    const auto initial = e.now ();
    e.choose ("input profile", "ICC or DCP file", false);
    e.open ("file", refused, false);
    check (!e.problem ().empty () && e.now () == initial);
    save_color_preset (
        e.store, "colorin", "other camera",
        { { .input = input_color{ DT_COLORSPACE_FILE, invalid.id () } },
          { { invalid.id (), invalid } } });
    check (cases::refuses (
               [&] { e.panels->preset (input_colors, "other camera"); })
           && e.now () == initial);

    auto embedded = std::make_shared<decoded_image> (*e.original);
    auto camera = std::make_shared<dng_camera> ();
    camera->profile = read_dcp (invalid.bytes ());
    embedded->facts.dng = camera;
    check (cases::refuses (
               [&]
                 {
                   color_document{ e.image, embedded, e.workers }.change (
                       { .input = input_color{ DT_COLORSPACE_DNG_LOOK } });
                 })
           && e.now () == initial);
    color_document{ e.image, e.original, e.workers }.change (
        { .input = color }, { { dcp.id (), dcp } });
    check (e.now ().color == color
           && e.chosen ("input profile") == "ICC or DCP file");
    // there is no embedded one to choose
    check (cases::refuses (
        [&]
          {
            color_document{ e.image, e.original, e.workers }.change (
                { .input = input_color{ DT_COLORSPACE_DNG_LOOK } });
          }));
  }
  for (const auto kind : { input_kind::four_color, input_kind::monochrome })
    {
      const auto plain = paths.home / (std::to_string (int (kind)) + ".dng");
      cases::write_sensor (plain, { kind });
      panel_desk d (paths, plain);
      check (d.options ("input profile").size () == 1
             && !gtk_widget_get_sensitive (
                 GTK_WIDGET (d.list ("input profile"))));
    }
}

// controls that outlive their panel change nothing
static void
_teardown (const cases::profile &paths)
{
  const auto file = paths.home / "chart.tif";
  panel_desk d (paths, file);
  auto *input = d.list ("input profile"), *output = d.list ("output profile");
  const auto retained_input = gtk::hold (input),
             retained_output = gtk::hold (output);
  const auto retained_intent = gtk::hold (d.list ("output intent"));
  const auto retained_reset = gtk::hold (d.reset_button (output_colors));
  d.choose ("output profile", "Adobe RGB (compatible)");
  d.choose ("input profile", "ICC file", false);
  auto *entry = _control (d.root (), GTK_TYPE_ENTRY, "file");
  const auto file_profile = _write (paths.output / "pending.icc",
                                    builtin_icc (DT_COLORSPACE_DISPLAY_P3));
  gtk_editable_set_text (GTK_EDITABLE (entry), file_profile.c_str ());
  g_signal_emit_by_name (entry, "activate");
  const auto before = d.now ();
  d.panels.reset ();
  d.finish_reads ();
  gtk_drop_down_set_selected (input, 2);
  gtk_drop_down_set_selected (output, 3);
  g_signal_emit_by_name (retained_reset.get (), "clicked");
  check (d.now () == before);
  gtk_drop_down_set_selected (retained_intent.get (), 1);
  for (int i = 0; i < 20; ++i)
    d.bind ();
  d.choose ("output profile", "Display P3 RGB");
}

int
main ()
{
  const cases::profile paths;
  gtk_init ();
  g_log_set_writer_func (cases::popup_log, nullptr, nullptr);
  _picture (paths);
  _optional (paths);
  _sensors (paths);
  _teardown (paths);
}
