/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ops/exposure/settings.h"
#include "ops/rgblevels/settings.h"
#include "session/jobs/export_batch.h"
#include "session/prepare_import.h"
#include "tests/unit/DESK/steps.h"
#include "tests/unit/INPUT/fixtures.h"
#include "tests/unit/support/profile.h"

using namespace dt;
using namespace dt::cases;
namespace fs = std::filesystem;

static GtkWidget *
_field (GtkWidget *panel, const char *title)
{
  auto *control = find (
      panel,
      [title] (GtkWidget *w)
        {
          if (!GTK_IS_DROP_DOWN (w) && !GTK_IS_ENTRY (w))
            return false;
          g_autofree auto *mismatch = gtk_test_accessible_check_property (
              GTK_ACCESSIBLE (w), GTK_ACCESSIBLE_PROPERTY_LABEL, title, -1);
          return !mismatch;
        });
  check (control);
  return control;
}

static GtkWidget *
_reveal (desktop &d)
{
  check (d.panels ().reveal ("export"));
  auto *panel = d.panels ().widget ("export");
  wait ([&] { return button (panel, "export"); });
  return panel;
}

static auto
_picture (const fs::path &path, std::initializer_list<const char *> masks)
{
  std::unique_ptr<TIFF, decltype (&TIFFClose)> input (
      TIFFOpen (path.c_str (), "r"), TIFFClose);
  auto *t = input.get ();
  std::array<std::uint16_t, 4 * 4 * 2> pixels{};
  check (t && TIFFNumberOfDirectories (t) == masks.size () + 1);
  std::uint32_t width = 0, height = 0;
  check (TIFFGetField (t, TIFFTAG_IMAGEWIDTH, &width) && width == 4
         && TIFFGetField (t, TIFFTAG_IMAGELENGTH, &height) && height == 2);
  check (TIFFScanlineSize (t) == 4 * 4 * sizeof (std::uint16_t));
  for (int row = 0; row < 2; ++row)
    check (TIFFReadScanline (t, pixels.data () + row * 16, row) >= 0);
  for (const auto *name : masks)
    {
      char *actual = nullptr;
      check (TIFFReadDirectory (t)
             && TIFFGetField (t, TIFFTAG_PAGENAME, &actual)
             && !g_strcmp0 (actual, name));
    }
  return pixels;
}

int
main ()
{
  profile paths;
  g_autoptr (GtkApplication) app = gtk_application_new (
      "org.darktable.test.export.controls", G_APPLICATION_NON_UNIQUE);
  check (g_application_register (G_APPLICATION (app), nullptr, nullptr));
  const auto file = paths.home / "sample.tif";
  write_chart (file);
  auto photo = prepare_import (file);
  auto image = *photo.defaults;
  ops::rgblevels_settings levels;
  levels.preserve = ops::preserve_colors::none;
  levels.levels[0] = { 0, .7f, 1 };
  image.stack = { { { 1 }, ops::exposure_settings{ 1 }, true, mask_id{ 1 } },
                  { { 2 }, levels, true, mask_id{ 2 } } };
  image.masks = {
    { mask_id{ 1 }, mask{ .producer = { 1 }, .value = .25f, .name = "sky" } },
    { mask_id{ 2 }, mask{ .producer = { 2 }, .value = .75f, .name = "land" } }
  };
  photo.defaults = checked (validate_order (std::move (image)));
  const std::string group = "plugins/lighttable/export";
  version_id id{};
  {
    desktop d (app, paths.database);
    wait ([&] { return !d.busy (); });
    id = import_photos (d.store (), d.events (), std::array{ photo }).front ();
    auto settings = default_export ();
    settings.size.width = 4;
    settings.pattern = (paths.output / "reduced").string ();
    d.settings ().set_text (group, "current", encode_export (settings));
    wait ([&] { return !d.busy (); });
    auto *panel = _reveal (d);
    const auto quality = [&]
      { return GTK_DROP_DOWN (_field (panel, "high quality resampling")); };
    const auto masks
        = [&] { return GTK_DROP_DOWN (_field (panel, "store masks")); };
    const auto choose = [&] (const char *field, std::string_view name)
      {
        auto *drop = GTK_DROP_DOWN (_field (panel, field));
        auto *items = GTK_STRING_LIST (gtk_drop_down_get_model (drop));
        for (unsigned i = 0;
             i < g_list_model_get_n_items (G_LIST_MODEL (items)); ++i)
          if (gtk_string_list_get_string (items, i) == name)
            {
              gtk_drop_down_set_selected (drop, i);
              return;
            }
        g_error ("missing choice for %s", field);
      };
    check (!gtk_drop_down_get_selected (quality ())
           && !gtk_drop_down_get_selected (masks ()));
    check (!gtk_widget_is_sensitive (GTK_WIDGET (masks ())));
    gtk_drop_down_set_selected (quality (), 1);
    choose ("file format", "TIFF");
    check (gtk_widget_is_sensitive (GTK_WIDGET (masks ())));
    gtk_drop_down_set_selected (masks (), 2);
    gtk_editable_set_text (GTK_EDITABLE (_field (panel, "mask name")), "sky");
    const auto current = [&]
      { return decode_export (d.settings ().text (group, "current")); };
    check (current ().delivery.mask == "sky"
           && !current ().delivery.all_masks);
    save_setting (d.store (), "export", "single", encode_export (current ()));
    gtk_drop_down_set_selected (masks (), 1);
    check (current ().delivery.all_masks && current ().delivery.mask.empty ());
    choose ("file format", "PNG");
    check (!gtk_widget_is_sensitive (GTK_WIDGET (masks ()))
           && !gtk_drop_down_get_selected (masks ()));
    check (current ().delivery.high_quality && !current ().delivery.all_masks);
    if (format_available (export_format::exr))
      {
        choose ("file format", "OpenEXR");
        check (current ().delivery.all_masks);
      }
    if (format_available (export_format::xcf))
      {
        choose ("file format", "XCF");
        check (current ().delivery.all_masks);
      }
    choose ("file format", "PPM");
    gtk_drop_down_set_selected (quality (), 0);
    choose ("file format", "TIFF");
    choose ("profile", "image output");
    check (!gtk_drop_down_get_selected (quality ())
           && gtk_drop_down_get_selected (masks ()) == 1);
    gtk_drop_down_set_selected (quality (), 1);
    check (current ().delivery.high_quality && current ().delivery.all_masks);
    d.settings ().save ();
  }
  {
    desktop d (app, paths.database);
    wait ([&] { return !d.busy (); });
    check (d.browse ().select ({ d.browse ().generation (), id }));
    auto *panel = _reveal (d);
    for (auto *name : { "high quality resampling", "store masks" })
      check (gtk_drop_down_get_selected (GTK_DROP_DOWN (_field (panel, name)))
             == 1);
    save_setting (d.store (), "export", "both",
                  d.settings ().text (group, "current"));
    click (panel, "export");
    wait ([&] { return !d.busy (); }, 15);
  }
  const auto cli = [&] (const char *args)
    {
      int status;
      const auto command
          = std::format ("'{}' --export '{}' {} {}", DT_CLI_PATH,
                         paths.database.string (), id.value, args);
      check (g_spawn_command_line_sync (command.c_str (), nullptr, nullptr,
                                        &status, nullptr));
      return status == 0;
    };
  const auto output = [&] (const char *suffix)
    { return paths.output / std::format ("reduced{}.tif", suffix); };
  const auto desktop_picture = _picture (output (""), { "sky", "land" });
  check (cli ("--preset both"));
  check (_picture (output ("_01"), { "sky", "land" }) == desktop_picture);
  check (cli ("--hq 0 --preset both --export_masks FALSE"));
  const auto reduced = _picture (output ("_02"), {});
  check (reduced != desktop_picture);
  const auto sparse = R"(--settings '{"format":"tiff","width":4}')";
  check (cli (sparse));
  const auto folder = paths.home / "darktable_exported";
  check (_picture (folder / "sample.tif", {}) == reduced);
  check (cli (
      R"(--settings '{"format":"tiff","width":4}' --hq TruE --export_masks 1)"));
  check (_picture (folder / "sample_01.tif", { "sky", "land" })
         == desktop_picture);
  check (cli ("--preset single"));
  check (_picture (output ("_03"), { "sky" }) == desktop_picture);
  check (!cli ("--preset single --export_masks 1"));
  check (!cli ("--preset both --hq yes"));
  check (!cli ("--preset both --export_masks 2"));
  check (!cli (
      R"(--preset both --settings '{"format":"jpeg"}' --export_masks true)"));
  check (!fs::exists (output ("_04")) && !fs::exists (folder / "sample.jpg"));
}
