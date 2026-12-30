/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "codecs/input.h"
#include "tests/unit/DESK/steps.h"
#include "tests/unit/OP_demosaic/fixtures.h"
#include "tests/unit/RAW_LAYOUT/fixtures.h"
#include "tests/unit/support/profile.h"
#include "ui/gui/preferences_ai.hpp"
#include "ui/libs/file_jobs.hpp"

#include <fstream>

using namespace dt;
using namespace dt::cases;

static void
_preview (GtkWidget *panel)
{
  auto *picker = gtk_widget_get_next_sibling (button (panel, "process"));
  check (picker && GTK_IS_BUTTON (picker));
  wait ([&] { return gtk_widget_is_sensitive (picker); });
  auto *canvas = find (panel,
                       [] (GtkWidget *w)
                         {
                           return GTK_IS_DRAWING_AREA (w)
                                  && gtk_widget_get_has_tooltip (w)
                                  && gtk_widget_get_height (w) >= 100;
                         });
  check (canvas);
  const auto controller = [] (GtkWidget *widget, GType type)
    {
      g_autoptr (GListModel) controls
          = gtk_widget_observe_controllers (widget);
      for (guint i = 0; i < g_list_model_get_n_items (controls); ++i)
        {
          g_autoptr (GtkEventController) c
              = GTK_EVENT_CONTROLLER (g_list_model_get_item (controls, i));
          if (G_OBJECT_TYPE (c) == type
              && (type != GTK_TYPE_GESTURE_CLICK
                  || gtk_event_controller_get_propagation_phase (c)
                         == GTK_PHASE_CAPTURE))
            return c;
        }
      g_error ("missing input controller");
    };
  auto *motion = controller (canvas, GTK_TYPE_EVENT_CONTROLLER_MOTION);
  auto *drag = controller (canvas, GTK_TYPE_GESTURE_DRAG);
  auto *scroll = controller (canvas, GTK_TYPE_EVENT_CONTROLLER_SCROLL);
  const auto x = gtk_widget_get_width (canvas) / 2.;
  const auto y = gtk_widget_get_height (canvas) / 2.;
  const auto snapshot = [canvas]
    {
      auto *draw = gtk_snapshot_new ();
      GTK_WIDGET_GET_CLASS (canvas)->snapshot (canvas, draw);
      g_autoptr (GskRenderNode) node = gtk_snapshot_free_to_node (draw);
      return gsk_render_node_serialize (node);
    };
  g_signal_emit_by_name (motion, "motion", x, y);
  g_autoptr (GBytes) initial = snapshot ();
  gboolean handled;
  g_signal_emit_by_name (scroll, "scroll", 0., -5., &handled);
  check (handled);
  g_autoptr (GBytes) zoomed = snapshot ();
  check (!g_bytes_equal (initial, zoomed));
  g_signal_emit_by_name (picker, "clicked");
  check (gtk_widget_get_state_flags (picker) & GTK_STATE_FLAG_CHECKED);
  g_signal_emit_by_name (motion, "motion", x, y);
  g_autoptr (GBytes) center = snapshot ();
  g_signal_emit_by_name (motion, "motion", x, y / 5);
  g_autoptr (GBytes) moved = snapshot ();
  check (!g_bytes_equal (center, moved));
  g_signal_emit_by_name (drag, "drag-begin", x, y / 5);
  g_signal_emit_by_name (drag, "drag-end", 0., 0.);
  check (!(gtk_widget_get_state_flags (picker) & GTK_STATE_FLAG_CHECKED));
  g_autoptr (GBytes) picked = snapshot ();
  check (!g_bytes_equal (picked, zoomed));
  auto *click = controller (picker, GTK_TYPE_GESTURE_CLICK);
  for (int count : { 1, 2 })
    {
      g_signal_emit_by_name (click, "pressed", count, 2., 2.);
      g_signal_emit_by_name (click, "released", count, 2., 2.);
      g_signal_emit_by_name (picker, "clicked");
    }
  g_signal_emit_by_name (motion, "motion", x, y);
  g_autoptr (GBytes) reset = snapshot ();
  check (g_bytes_equal (zoomed, reset));
  g_signal_emit_by_name (drag, "drag-begin", x, y);
  g_signal_emit_by_name (drag, "drag-update", -x / 2, 0.);
  g_signal_emit_by_name (drag, "drag-end", -x / 2, 0.);
  g_autoptr (GBytes) divided = snapshot ();
  check (!g_bytes_equal (reset, divided));
}

int
main (int argc, char **)
{
  cases::profile paths;
  g_set_application_name ("darktable");
  g_autoptr (GtkApplication) app = gtk_application_new (
      "org.darktable.test.neural", G_APPLICATION_NON_UNIQUE);
  check (g_application_register (G_APPLICATION (app), nullptr, nullptr));
  cases::desktop d (app, paths.database);
  check (!neural::preferences (d.settings ()).enabled);
  check (neural::alignment (d.settings ()) == hdr_settings{});
  const auto input = paths.output / "frame.dng";
  const bool xtrans = argc > 1;
  if (xtrans)
    write_mosaic (input, true);
  else
    write_sensor (input, { .kind = input_kind::bayer });
  import_files (d, { input });
  wait ([&] { return !d.busy () && d.browse ().size () == 1; }, 15);
  auto source = d.browse ().page (0, 1).cell (0).id;
  check (d.browse ().select ({ d.browse ().generation (), source }));
  check (d.panels ().reveal ("image"));
  auto *images = d.panels ().widget ("image");
  wait (
      [&]
        {
          return button (images, "create HDR")
                 && gtk_widget_is_sensitive (button (images, "create HDR"));
        });
  click (images, "create HDR");
  wait (
      [&]
        {
          return !d.busy ()
                 && std::filesystem::exists (paths.output / "frame-hdr.dng");
        },
      15);
  check (!location_versions (d.store (), paths.output / "frame-hdr.dng")
              .empty ());
  auto preferences = [&]
    {
      check (d.run ("preferences"));
      wait ([] { return window ("preferences"); });
      return GTK_WIDGET (window ("preferences"));
    };
  if (!ai::inference_available ())
    {
      check (!d.panels ().reveal ("neural_restore"));
      auto *dialog = preferences ();
      check (find (dialog,
                   [] (GtkWidget *w)
                     {
                       return GTK_IS_LABEL (w)
                              && !g_strcmp0 (
                                  gtk_label_get_text (GTK_LABEL (w)),
                                  "ONNX Runtime support not built");
                     }));
      click (dialog, "cancel");
      return 0;
    }
  auto dir = paths.home / "package";
  std::filesystem::create_directory (dir);
  std::ofstream (dir / "config.json")
      << R"({"id":"raw","task":"rawdenoise","version":"1","license":"CC0","attributes":{"input_sizes":[128]}})";
  const auto graph = xtrans ? "model_xtrans.onnx" : "model_bayer.onnx";
  std::filesystem::copy_file (std::filesystem::path (DT_NETWORKS) / graph,
                              dir / graph);
  ai::install (neural::preferences (d.settings ()).folder, dir);
  auto *dialog = preferences ();
  auto *enable = find (dialog,
                       [] (GtkWidget *w)
                         {
                           return GTK_IS_CHECK_BUTTON (w)
                                  && !g_strcmp0 (gtk_check_button_get_label (
                                                     GTK_CHECK_BUTTON (w)),
                                                 "enable AI features");
                         });
  check (enable);
  gtk_check_button_set_active (GTK_CHECK_BUTTON (enable), true);
  click (dialog, "apply");
  check (neural::preferences (d.settings ()).enabled);
  dialog = preferences ();
  wait ([&] { return button (dialog, "verify"); });
  click (dialog, "verify");
  wait (
      [&]
        {
          return find (dialog,
                       [] (GtkWidget *w)
                         {
                           return GTK_IS_LABEL (w)
                                  && !g_strcmp0 (
                                      gtk_label_get_text (GTK_LABEL (w)),
                                      "model verified");
                         });
        });
  gtk_window_close (GTK_WINDOW (dialog));
  wait ([] { return !window ("preferences"); });
  const auto profile = paths.home / "custom.icc";
  const auto bytes = builtin_icc (DT_COLORSPACE_ADOBERGB);
  {
    std::ofstream stream (profile, std::ios::binary);
    for (auto byte : bytes.bytes ())
      stream.put (char (byte));
  }
  constexpr auto group = "plugins/lighttable/neural_restore";
  d.settings ().set_text (group, "icc_type",
                          std::to_string (DT_COLORSPACE_FILE));
  d.settings ().set_text (group, "icc_filename", profile.string ());
  d.browse ().clear_selection ();
  check (d.browse ().select ({ d.browse ().generation (), source }));
  check (d.panels ().reveal ("neural_restore"));
  auto *panel = d.panels ().widget ("neural_restore");
  wait (
      [&]
        {
          return button (panel, "process")
                 && gtk_widget_is_sensitive (button (panel, "process"));
        },
      15);
  if (!xtrans)
    _preview (panel);
  click (panel, "process");
  wait (
      [&]
        {
          return !d.busy ()
                 && std::filesystem::exists (paths.output
                                             / "frame_raw-denoise.dng");
        },
      15);
  check (
      !location_versions (d.store (), paths.output / "frame_raw-denoise.dng")
           .empty ());
  const auto dng = decode_source (
      pinned_source::read (paths.output / "frame_raw-denoise.dng").value ());
  check (dng.facts.kind ()
         == (xtrans ? input_kind::linear_raw : input_kind::bayer));
  if (xtrans)
    return 0;
  auto rgb = paths.home / "rgb";
  std::filesystem::create_directory (rgb);
  std::ofstream (rgb / "config.json")
      << R"({"id":"blur","task":"denoise","version":"1","license":"CC0"})";
  std::filesystem::copy_file (
      std::filesystem::path (DT_NETWORKS) / "blur.onnx", rgb / "model.onnx");
  ai::install (neural::preferences (d.settings ()).folder, rgb);
  d.browse ().clear_selection ();
  check (d.browse ().select ({ d.browse ().generation (), source }));
  auto *book = find (panel, [] (GtkWidget *w) { return GTK_IS_NOTEBOOK (w); });
  check (book);
  gtk_notebook_set_current_page (GTK_NOTEBOOK (book), 1);
  auto *parameters
      = find (panel, [] (GtkWidget *w) { return GTK_IS_EXPANDER (w); });
  check (parameters);
  gtk_expander_set_expanded (GTK_EXPANDER (parameters), true);
  auto *pattern = find (
      parameters,
      [] (GtkWidget *w)
        {
          return GTK_IS_ENTRY (w)
                 && g_str_has_suffix (gtk_editable_get_text (GTK_EDITABLE (w)),
                                      "_denoise");
        });
  check (pattern);
  send ("windowfocus --sync");
  check (gtk_widget_grab_focus (pattern));
  wait (
      [&]
        {
          return gtk_widget_has_focus (
              GTK_WIDGET (gtk_editable_get_delegate (GTK_EDITABLE (pattern))));
        });
  gtk_test_widget_wait_for_draw (pattern);
  auto *scroll = gtk_widget_get_ancestor (pattern, GTK_TYPE_SCROLLED_WINDOW);
  auto *adjustment
      = gtk_scrolled_window_get_vadjustment (GTK_SCROLLED_WINDOW (scroll));
  graphene_rect_t area;
  check (gtk_widget_compute_bounds (pattern, scroll, &area));
  gtk_adjustment_set_value (
      adjustment,
      gtk_adjustment_get_value (adjustment) + area.origin.y
          + (area.size.height - gtk_adjustment_get_page_size (adjustment))
                / 2);
  gtk_test_widget_wait_for_draw (pattern);
  gtk_editable_set_text (GTK_EDITABLE (pattern), "$(SEQU");
  gtk_editable_set_position (GTK_EDITABLE (pattern), -1);
  g_autoptr (PangoLayout) name
      = gtk_widget_create_pango_layout (pattern, "$(SEQUENCE[n,m])");
  int width;
  pango_layout_get_pixel_size (name, &width, nullptr);
  wait (
      [&]
        {
          return find (GTK_WIDGET (d.window ()),
                       [width] (GtkWidget *w)
                         {
                           return GTK_IS_LABEL (w) && gtk_widget_get_mapped (w)
                                  && g_str_has_prefix (
                                      gtk_label_get_text (GTK_LABEL (w)),
                                      "$(SEQUENCE[n,m])")
                                  && gtk_widget_get_width (w) >= width;
                         });
        });
  send ("key Down Return");
  wait (
      [&]
        {
          return !g_strcmp0 (gtk_editable_get_text (GTK_EDITABLE (pattern)),
                             "$(SEQUENCE[4,1])");
        });
  gtk_editable_set_text (GTK_EDITABLE (pattern),
                         "$(FILE_FOLDER)/$(FILE.NAME)_$(SEQUENCE)");
  wait ([&] { return gtk_widget_is_sensitive (button (panel, "process")); },
        15);
  std::ofstream (profile) << "replaced";
  click (panel, "process");
  const auto tiff = paths.output / "frame_0001.tif";
  wait ([&] { return !d.busy () && std::filesystem::exists (tiff); }, 15);
  std::unique_ptr<TIFF, decltype (&TIFFClose)> file (
      TIFFOpen (tiff.c_str (), "r"), TIFFClose);
  std::uint16_t tag;
  std::uint32_t size;
  const std::uint8_t *data;
  check (file && TIFFGetField (file.get (), TIFFTAG_PREDICTOR, &tag)
         && tag == PREDICTOR_HORIZONTAL
         && TIFFGetField (file.get (), TIFFTAG_ICCPROFILE, &size, &data)
         && std::ranges::equal (std::span (data, size), bytes.bytes ()));
}
