/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ui/gtk_ffi.hpp"
#include "ui/gui/preferences_dialogs.hpp"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <glib/gi18n.h>

namespace dt
{
namespace
{
using namespace files;
using enum export_format;
using enum precision;

using configure = std::function<void (export_settings &)>;

configure
_format (GtkBox *body, const export_format_info &selected,
         const export_settings &initial, bool allow_xyz)
{
  while (auto *child = gtk_widget_get_first_child (GTK_WIDGET (body)))
    gtk_box_remove (body, child);
  const auto f = selected.format;
  if (f == copy)
    return [] (export_settings &s) { s.output.format = copy; };
  auto *group = section (body, _ ("encoding"));
  const bool restore = initial.output.format == f;
  const export_output defaults = restore ? initial.output : export_output{};
  const char *names[]{ _ ("8-bit"),  _ ("10-bit"),       _ ("12-bit"),
                       _ ("16-bit"), _ ("16-bit float"), _ ("32-bit float") };
  std::vector<const char *> labels;
  unsigned index = 0;
  for (auto depth : selected.depths)
    {
      if (restore && depth == initial.delivery.depth)
        index = labels.size ();
      labels.push_back (names[unsigned (depth)]);
    }
  auto *depth = choice (group, _ ("precision"), labels, index);
  auto *dithering = toggle (group, _ ("automatic dithering"),
                            initial.delivery.dithering == dither::automatic);
  changed (depth,
           [=] (unsigned n)
             {
               gtk_widget_set_sensitive (GTK_WIDGET (dithering),
                                         !floating_point (selected.depths[n]));
             });
  const bool drop_alpha = selected.opaque;
  if (drop_alpha)
    gtk_box_append (group,
                    gtk_label_new (_ ("this format discards transparency")));

  std::vector<configure> settings;
  if (f == jpeg || f == j2k || f == jxl || f == avif || f == heif || f == webp)
    {
      auto *q = number (group, _ ("quality"), (f == jpeg || f == j2k) ? 1 : 0,
                        100, defaults.quality.value_or (f == jxl ? 100 : 95));
      settings.push_back ([=] (auto &s) { s.output.quality = read (q); });
    }
  if (f == tiff || f == png || f == pdf || f == avif || f == jxl)
    {
      const auto label = f == avif  ? _ ("encoder speed")
                         : f == jxl ? _ ("effort")
                                    : _ ("compression");
      auto *c = number (group, label, f == jxl, f == avif || f == jxl ? 10 : 9,
                        defaults.compression.value_or (f == tiff   ? 0
                                                       : f == avif ? 8
                                                       : f == jxl  ? 7
                                                                   : 6));
      settings.push_back ([=] (auto &s) { s.output.compression = read (c); });
    }
  if (f == jpeg || f == heif || f == avif)
    {
      std::vector<const char *> modes{ _ ("automatic"), "4:4:4", "4:2:2",
                                       "4:2:0" };
      std::vector<jpeg_sampling> values{ jpeg_sampling::automatic,
                                         jpeg_sampling::yuv444,
                                         jpeg_sampling::yuv422,
                                         jpeg_sampling::yuv420 };
      if (f == jpeg)
        {
          modes.push_back ("4:4:0");
          values.push_back (jpeg_sampling::yuv440);
        }
      auto *sampling = choice (group, _ ("chroma subsampling"), modes,
                               std::ranges::find (values, defaults.sampling)
                                   - values.begin ());
      settings.push_back ([=] (auto &s)
                            { s.output.sampling = values[read (sampling)]; });
    }
  if (f == avif)
    {
      auto *mono = toggle (group, _ ("monochrome"), defaults.monochrome);
      settings.push_back ([=] (auto &s)
                            { s.output.monochrome = read (mono); });
    }
  if (f == jxl)
    {
      auto *speed = number (group, _ ("decoding speed"), 0, 4,
                            defaults.decoding_speed);
      auto *keep
          = toggle (group, _ ("keep original profile"), defaults.keep_profile);
      settings.push_back (
          [=] (auto &s)
            {
              s.output.decoding_speed = read (speed);
              s.output.keep_profile = read (keep);
            });
    }
  if (f == webp)
    {
      auto *lossless
          = toggle (group, _ ("lossless"), defaults.compression.value_or (0));
      auto *hint = choice (
          group, _ ("image type"),
          { _ ("automatic"), _ ("picture"), _ ("photo"), _ ("graphic") },
          unsigned (defaults.webp));
      settings.push_back (
          [=] (auto &s)
            {
              s.output.webp = webp_hint (read (hint));
              s.output.compression = read (lossless);
            });
    }
  if (f == j2k)
    {
      auto *cinema = choice (group, _ ("cinema"),
                             { _ ("none"), "2K 24", "2K 48", "4K 24" },
                             unsigned (defaults.cinema));
      settings.push_back (
          [=] (auto &s) { s.output.cinema = cinema_preset (read (cinema)); });
    }
  if (f == xcf)
    {
      auto *zlib = toggle (group, _ ("compress layers"),
                           defaults.compression.value_or (2));
      settings.push_back ([=] (auto &s)
                            { s.output.compression = read (zlib) ? 2 : 0; });
    }
  if (f == exr)
    {
      auto *compression = choice (group, _ ("compression"),
                                  { _ ("none"), "RLE", "ZIPS", "ZIP", "PIZ",
                                    "PXR24", "B44", "B44A", "DWAA", "DWAB" },
                                  defaults.compression.value_or (4));
      settings.push_back ([=] (auto &s)
                            { s.output.compression = read (compression); });
    }
  if (f == pdf)
    {
      const auto p = defaults.pdf.value_or (pdf_page{});
      auto *w = number (group, _ ("page width (mm)"), 1, 5080,
                        std::lround (p.width_points * 25.4 / 72));
      auto *h = number (group, _ ("page height (mm)"), 1, 5080,
                        std::lround (p.height_points * 25.4 / 72));
      auto *m = number (group, _ ("margin (mm)"), 0, 2539,
                        std::lround (p.margin_points * 25.4 / 72));
      auto *dpi = number (group, _ ("resolution (dpi)"), 1, 5000, p.dpi);
      auto *rotate = toggle (group, _ ("rotate to fit"), p.rotate_to_fit);
      auto *mode = choice (group, _ ("mode"),
                           { _ ("image"), _ ("draft"), _ ("debug") },
                           unsigned (p.mode));
      settings.push_back (
          [=] (auto &s)
            {
              s.output.pdf
                  = pdf_page{ read (w) * 72. / 25.4, read (h) * 72. / 25.4,
                              read (m) * 72. / 25.4, double (read (dpi)),
                              read (rotate),         pdf_mode (read (mode)) };
            });
    }
  if (f == tiff || f == exr || f == xcf)
    {
      auto *id = text (group, _ ("optional mask ID"),
                       defaults.mask_name && initial.delivery.plane
                           ? std::to_string (initial.delivery.plane->value)
                           : "");
      auto *name = text (group, _ ("mask layer name"),
                         defaults.mask_name.value_or (""));
      settings.push_back (
          [=] (auto &s)
            {
              auto value = read (id);
              if (value.empty () && read (name).empty ())
                return;
              mask_id mask;
              auto end = value.data () + value.size ();
              auto result = std::from_chars (value.data (), end, mask.value);
              if (result.ec != std::errc{} || result.ptr != end
                  || mask.value <= 0 || read (name).empty ())
                throw std::invalid_argument (
                    _ ("enter a mask ID and a layer name"));
              s.delivery.plane = mask;
              s.output.mask_name = read (name);
            });
    }

  auto *size = section (body, _ ("fit within bounds (0 for unlimited)"));
  auto *width = number (size, _ ("width (pixels)"), 0, 1000000,
                        initial.delivery.max_width);
  auto *height = number (size, _ ("height (pixels)"), 0, 1000000,
                         initial.delivery.max_height);
  auto *upscale
      = toggle (size, _ ("allow enlargement"), initial.delivery.upscale);
  const bool netpbm = f == ppm || f == pfm;
  auto target = initial.delivery.profile ? initial.delivery.profile->settings
                                         : DT_COLOR_TARGET_NONE;
  if (selected.profile && (netpbm || !restore))
    target = *selected.profile;
  auto *color = section (body, _ ("output color"));
  profile_fields profile (color, target, true, allow_xyz);
  gtk_widget_set_sensitive (GTK_WIDGET (profile.type), !netpbm);
  if (!netpbm)
    {
      metadata_selection metadata (section (body, _ ("include metadata")),
                                   initial.metadata);
      settings.push_back ([=] (auto &s) { s.metadata = metadata.get (); });
    }

  return [=] (export_settings &s)
    {
      s.output.format = f;
      s.output.discard_alpha = drop_alpha;
      s.delivery.profile = profile.target ();
      s.delivery.depth = selected.depths[read (depth)];
      s.delivery.dithering
          = read (dithering) && !floating_point (s.delivery.depth)
                ? dither::automatic
                : dither::none;
      s.delivery.max_width = read (width);
      s.delivery.max_height = read (height);
      s.delivery.upscale = read (upscale);
      for (const auto &get : settings)
        get (s);
    };
}
}

void
show_export (GtkWindow *parent, const export_settings &initial, bool allow_xyz,
             std::function<void (export_settings, export_destination)> submit)
{
  using namespace files;
  form dialog (parent, _ ("export photographs"));
  auto *destination = section (dialog.body, _ ("destination"));
  auto *where = choice (destination, _ ("target storage"),
                        { _ ("file on disk"), _ ("website gallery"),
                          _ ("LaTeX book"), _ ("email"), "Piwigo" },
                        0);
  auto *folder = path (destination, _ ("folder"), file_choice::folder,
                       initial.output.path);
  auto *pattern = text (destination, _ ("filename"), initial.pattern);
  gtk_widget_set_tooltip_text (
      GTK_WIDGET (pattern),
      _ ("use {name} and {version}, the extension is added automatically"));
  auto *replace
      = toggle (destination, _ ("replace existing exports"),
                initial.output.collision == collision_policy::replace);
  auto *clipboard = toggle (
      destination, _ ("copy delivered files to clipboard"), initial.clipboard);
  changed (where,
           [weak = gtk::weak (GTK_WIDGET (clipboard))] (unsigned index)
             {
               if (weak)
                 gtk_widget_set_sensitive (weak.get (), index == 0);
             });
  std::vector<const export_format_info *> choices;
  std::vector<const char *> labels;
  unsigned current = 0;
  for (const auto &f : export_formats ())
    if (format_available (f.format))
      {
        if (initial.output.format == f.format)
          current = choices.size ();
        choices.push_back (&f);
        labels.push_back (f.format == export_format::copy ? _ ("copy original")
                                                          : f.name);
      }
  auto *format = choice (destination, _ ("format"), labels, current);
  auto *body = GTK_BOX (gtk_box_new (GTK_ORIENTATION_VERTICAL, 12));
  gtk_box_append (dialog.body, GTK_WIDGET (body));
  auto configure
      = std::make_shared<std::function<void (export_settings &)>> ();
  changed (
      format, [=] (unsigned n)
        { *configure = _format (body, *choices[n], initial, allow_xyz); });

  dialog.accept (_ ("export"),
                 [=]
                   {
                     export_settings s;
                     s.output.path = read (folder);
                     if (!std::filesystem::is_directory (s.output.path))
                       throw std::invalid_argument (
                           _ ("choose an existing export folder"));
                     s.output.path = std::filesystem::absolute (s.output.path);
                     s.output.collision = read (replace)
                                              ? collision_policy::replace
                                              : collision_policy::skip;
                     s.pattern = read (pattern);
                     s.clipboard = read (where) == 0 && read (clipboard);
                     (*configure) (s);
                     submit (std::move (s), export_destination (read (where)));
                   });
}
}
