/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "core/work_queue.h"
#include "ui/bauhaus/controls.h"
#include "ui/gtk_ffi.hpp"
#include "ui/gui/desktop/input.h"
#include "ui/gui/preferences_dialogs.hpp"
#include "ui/panels/variables.hpp"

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

// a typed path can be incomplete. only delivery binds the file for export
struct profile_preview
{
  struct features
  {
    bool intents = false, linear = false;
  };
  profile_fields fields;
  work_queue &workers;
  features current;
  gtk::connections links;
  gtk::source pause;
  std::optional<job<features>> pending;
  gtk::wakeup ready{ [this]
                       {
                         if (auto done = take_finished (pending))
                           {
                             current = done->get ();
                             show ();
                           }
                       } };

  profile_preview (GtkBox *group, const profile_fields &profile,
                   work_queue &queue)
      : fields (profile), workers (queue)
  {
    links.push_back (gtk::connect (
        fields.type, "notify::selected",
        [this]
          {
            if (!fields.refreshing ())
              {
                const auto t = fields.settings ().type;
                gtk_spin_button_set_range (fields.peak, 203, 10000);
                gtk_spin_button_set_value (
                    fields.peak,
                    dt_colorspaces_hdr_transfer (t) == DT_HDR_PQ ? 1000 : 203);
              }
            update ();
          }));
    links.push_back (
        gtk::connect (fields.intent, "notify::selected", [this] { show (); }));
    links.push_back (gtk::connect (fields.icc, "changed",
                                   [this]
                                     {
                                       if (!fields.refreshing ())
                                         update ();
                                     }));
    links.push_back (gtk::connect (group, "unmap", [this] { cancel (); }));
    links.push_back (gtk::connect (group, "map", [this] { update (); }));
    update ();
  }
  ~profile_preview () { cancel (); }

  void
  cancel ()
  {
    pause = {};
    if (auto work = std::exchange (pending, {}))
      work->cancel ();
  }

  void
  show () const
  {
    const auto value = fields.settings ();
    gtk_widget_set_visible (gtk_widget_get_parent (GTK_WIDGET (fields.intent)),
                            current.intents);
    gtk_widget_set_visible (
        GTK_WIDGET (fields.bpc),
        current.intents && value.intent == DT_INTENT_RELATIVE_COLORIMETRIC);
    const bool pq = dt_colorspaces_hdr_transfer (value.type) == DT_HDR_PQ;
    gtk_widget_set_visible (gtk_widget_get_parent (GTK_WIDGET (fields.peak)),
                            pq || linear_working (value.type)
                                || current.linear);
    gtk_spin_button_set_range (fields.peak, pq ? 204 : 203, 10000);
  }

  static features
  inspect (const pinned_asset &asset)
  {
    return { profile_has_intents (asset), linear_profile (asset) };
  }

  static features
  inspect_file (const std::string &path)
  {
    std::error_code error;
    if (path.size () >= DT_IOP_COLOR_ICC_LEN
        || !std::filesystem::is_regular_file (path, error))
      return {};
    const auto asset = pinned_asset::read (path);
    if (!asset)
      return {};
    try
      {
        return inspect (*asset);
      }
    catch (const std::invalid_argument &)
      {
        return {};
      }
  }

  void
  update ()
  {
    cancel ();
    current = {};
    if (const auto profile = fields.installed ())
      current = inspect (*profile);
    else if (fields.settings ().type == DT_COLORSPACE_FILE
             && gtk_widget_get_mapped (GTK_WIDGET (fields.type)))
      pause = gtk::after (150,
                          [this]
                            {
                              pending = workers.submit (
                                  [path = read (fields.icc)] (std::stop_token)
                                    { return inspect_file (path); },
                                  ready.remote ());
                            });
    show ();
  }
};

configure
_format (GtkBox *body, const export_format_info &selected,
         const export_settings &initial, bool allow_xyz,
         const std::vector<std::string> &styles, work_queue &workers,
         profile_library &installed)
{
  while (auto *child = gtk_widget_get_first_child (GTK_WIDGET (body)))
    gtk_box_remove (body, child);
  const auto f = selected.format;
  if (f == copy)
    return [] (export_settings &s) { s.output.format = copy; };
  auto *group = body;
  const bool restore = initial.output.format == f;
  const export_output defaults = restore ? initial.output : export_output{};
  const std::array names{
    _ ("8-bit"),  _ ("10-bit"),       _ ("12-bit"),
    _ ("16-bit"), _ ("16-bit float"), _ ("32-bit float")
  };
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
  if (selected.depths.size () == 1)
    gtk_widget_set_visible (gtk_widget_get_parent (GTK_WIDGET (depth)), false);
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

  auto *size = section (body, _ ("global options"));
  auto *unit
      = choice (size, _ ("set size"),
                { _ ("in pixels (for file)"), _ ("in cm (for print)"),
                  _ ("in inch (for print)"), _ ("by scale (for file)") },
                unsigned (initial.size.unit));
  auto *row = GTK_BOX (gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 2));
  gtk_box_append (size, GTK_WIDGET (row));
  const auto extent = [&] (const char *name, double v)
    {
      auto *spin
          = GTK_SPIN_BUTTON (gtk_spin_button_new_with_range (0, 1000000, .01));
      gtk_spin_button_set_value (spin, v);
      gtk_editable_set_width_chars (GTK_EDITABLE (spin), 4);
      gtk_widget_set_hexpand (GTK_WIDGET (spin), true);
      gtk_accessible_update_property (GTK_ACCESSIBLE (spin),
                                      GTK_ACCESSIBLE_PROPERTY_LABEL, name, -1);
      bind_input (GTK_WIDGET (spin),
                  { .middle = [spin] (pointer_sample)
                      { gtk_spin_button_set_value (spin, 0); } });
      gtk_box_append (row, GTK_WIDGET (spin));
      return spin;
    };
  auto *width = extent (_ ("width"), initial.size.width);
  gtk_box_append (row, gtk_label_new ("x"));
  auto *height = extent (_ ("height"), initial.size.height);
  auto *dpi = number (size, _ ("dpi"), 72, 9600, initial.size.dpi);
  auto *scale = text (size, _ ("scale"), initial.size.factor);
  bind_input (GTK_WIDGET (scale),
              { .middle = [scale] (pointer_sample)
                  { gtk_editable_set_text (GTK_EDITABLE (scale), "1"); } });
  changed (
      unit,
      [=, previous = initial.size.unit] (unsigned n) mutable
        {
          const auto selected_unit = size_unit (n);
          const auto dimensions = convert_export_size (
              { previous, gtk_spin_button_get_value (width),
                gtk_spin_button_get_value (height), read (dpi), read (scale) },
              selected_unit);
          previous = selected_unit;
          gtk_spin_button_set_value (width, dimensions.width);
          gtk_spin_button_set_value (height, dimensions.height);
          bool ratio = n == unsigned (size_unit::scale);
          gtk_widget_set_visible (GTK_WIDGET (row), !ratio);
          gtk_widget_set_visible (gtk_widget_get_parent (GTK_WIDGET (dpi)),
                                  n && !ratio);
          gtk_widget_set_visible (gtk_widget_get_parent (GTK_WIDGET (scale)),
                                  ratio);
          for (auto *spin : { width, height })
            {
              gtk_spin_button_set_digits (spin, n ? 2 : 0);
              gtk_spin_button_set_increments (spin, n ? .01 : 1, n ? 1 : 10);
            }
        });
  auto *upscale
      = toggle (size, _ ("allow upscaling"), initial.delivery.upscale);
  std::vector<bauhaus::option> modes{ { 0, _ ("no") }, { 1, _ ("yes") } };
  auto *quality = bauhaus::chooser (_ ("high quality resampling"), modes,
                                    initial.delivery.high_quality, {}, 0);
  gtk_widget_set_tooltip_text (quality,
                               _ ("do high quality resampling during export"));
  gtk_box_append (size, quality);
  const bool layers = supports_masks (f);
  const bool single
      = restore && (initial.delivery.plane || !initial.delivery.mask.empty ());
  const auto selected_masks = initial.delivery.all_masks ? 1 : single ? 2 : 0;
  modes.push_back ({ 2, _ ("by name or ID") });
  auto *store = bauhaus::chooser (_ ("store masks"), modes,
                                  layers ? selected_masks : 0, {}, 0);
  gtk_widget_set_tooltip_text (store,
                               _ ("store masks as layers in exported images"));
  gtk_widget_set_sensitive (store, layers);
  gtk_box_append (size, store);
  if (layers)
    {
      auto *masks = GTK_BOX (gtk_box_new (GTK_ORIENTATION_VERTICAL, 6));
      gtk_box_append (size, GTK_WIDGET (masks));
      changed (GTK_DROP_DOWN (store),
               [fields = gtk::weak (GTK_WIDGET (masks))] (unsigned mode)
                 {
                   if (fields)
                     gtk_widget_set_visible (fields.get (), mode == 2);
                 });
      auto *source = text (masks, _ ("mask name"),
                           restore ? initial.delivery.mask : "");
      auto *id = text (masks, _ ("optional mask ID"),
                       defaults.mask_name && initial.delivery.plane
                           ? std::to_string (initial.delivery.plane->value)
                           : "");
      auto *name = text (masks, _ ("mask layer name"),
                         defaults.mask_name.value_or (""));
      settings.push_back (
          [=] (auto &s)
            {
              const auto mode = read (GTK_DROP_DOWN (store));
              s.delivery.all_masks = mode == 1;
              if (mode != 2)
                return;
              auto value = read (id);
              if (!read (source).empty ())
                {
                  if (!value.empty ())
                    throw std::invalid_argument (
                        _ ("choose a mask by name or ID"));
                  s.delivery.mask = read (source);
                  if (!read (name).empty ())
                    s.output.mask_name = read (name);
                  return;
                }
              if (value.empty () && read (name).empty ())
                throw std::invalid_argument (
                    _ ("choose a mask by name or ID"));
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

  const bool netpbm = f == ppm || f == pfm;
  auto target = initial.target;
  if (selected.profile && (netpbm || !restore))
    target = *selected.profile;
  profile_fields profile (size, target, true,
                          allow_xyz || target.type == DT_COLORSPACE_XYZ);
  profile.install (installed);
  gtk_widget_set_sensitive (GTK_WIDGET (profile.type), !netpbm);
  if (!target.peak && dt_colorspaces_hdr_transfer (target.type) != DT_HDR_PQ)
    gtk_spin_button_set_value (profile.peak, 203);
  gtk::attach<profile_preview> (size, size, profile, workers);
  auto names_of_styles = styles;
  if (!initial.style.empty ()
      && !std::ranges::contains (names_of_styles, initial.style))
    names_of_styles.push_back (initial.style);
  std::vector<const char *> names_for_style{ _ ("none") };
  unsigned style_index = 0;
  for (const auto &name : names_of_styles)
    {
      if (name == initial.style)
        style_index = names_for_style.size ();
      names_for_style.push_back (name.c_str ());
    }
  auto *style = choice (size, _ ("style"), names_for_style, style_index);
  auto *mode = choice (size, _ ("mode"),
                       { _ ("replace history"), _ ("append history") },
                       initial.style_mode == paste_mode::append);
  changed (style,
           [=] (unsigned n)
             {
               gtk_widget_set_visible (
                   gtk_widget_get_parent (GTK_WIDGET (mode)), n != 0);
             });
  if (supported_metadata (f).xmp)
    {
      auto fields = supported_metadata (initial.output.format).xmp
                        ? initial
                        : default_export (f);
      fields.output.format = f;
      settings.push_back (
          metadata_selection (files::group (body, _ ("metadata")), fields));
    }
  return [=] (export_settings &s)
    {
      s.output.format = f;
      s.output.discard_alpha = drop_alpha;
      s.target = profile.settings ();
      if (const auto asset = profile.installed ())
        s.delivery.profile = bind_target (s.target, asset);
      if (s.target.type == DT_COLORSPACE_FILE
          && read (profile.icc).size () >= sizeof s.target.filename)
        throw std::invalid_argument (_ ("ICC filename too long"));
      s.delivery.depth = selected.depths[read (depth)];
      s.delivery.dithering
          = read (dithering) && !floating_point (s.delivery.depth)
                ? dither::automatic
                : dither::none;
      s.size
          = { size_unit (read (unit)), gtk_spin_button_get_value (width),
              gtk_spin_button_get_value (height), read (dpi), read (scale) };
      s.delivery.upscale = read (upscale);
      s.delivery.high_quality = read (GTK_DROP_DOWN (quality));
      if (read (style))
        s.style = names_of_styles.at (read (style) - 1);
      s.style_mode = read (mode) ? paste_mode::append : paste_mode::overwrite;
      for (const auto &get : settings)
        get (s);
    };
}

void
_watch (GtkWidget *w, const std::function<void ()> &change)
{
  if (GTK_IS_SPIN_BUTTON (w))
    gtk::on (w, "value-changed", change);
  else if (GTK_IS_ENTRY (w))
    gtk::on (w, "changed", change);
  else if (GTK_IS_DROP_DOWN (w))
    gtk::on (w, "notify::selected", change);
  else if (GTK_IS_CHECK_BUTTON (w))
    gtk::on (w, "toggled", change);
  else if (GTK_IS_TEXT_VIEW (w))
    gtk::on (gtk_text_view_get_buffer (GTK_TEXT_VIEW (w)), "changed", change);
  else if (GTK_IS_EXPANDER (w))
    _watch (gtk_expander_get_child (GTK_EXPANDER (w)), change);
  else if (GTK_IS_BOX (w))
    for (auto *child = gtk_widget_get_first_child (w); child;
         child = gtk_widget_get_next_sibling (child))
      _watch (child, change);
}
}

export_reader
export_controls (GtkBox *parent, const export_settings &initial,
                 bool allow_xyz, const std::vector<std::string> &styles,
                 work_queue &workers,
                 std::shared_ptr<files::profile_library> installed,
                 std::function<void ()> change)
{
  using namespace files;
  auto *destination = section (parent, _ ("storage options"));
  auto *where = choice (destination, _ ("target storage"),
                        { _ ("file on disk"), _ ("website gallery"),
                          _ ("LaTeX book"), _ ("email"), "Piwigo" },
                        unsigned (initial.destination));
  const bool inline_panel = bool (change);
  auto *folder = inline_panel
                     ? nullptr
                     : path (destination, _ ("folder"), file_choice::folder,
                             initial.output.path);
  auto *pattern
      = text (destination, _ ("filename"),
              inline_panel ? (initial.output.path / initial.pattern).string ()
                           : initial.pattern);
  complete_variables (pattern);
  if (inline_panel)
    {
      auto *row = GTK_BOX (gtk_widget_get_parent (GTK_WIDGET (pattern)));
      auto *browse = gtk_button_new_from_icon_name ("folder-open-symbolic");
      gtk_widget_set_tooltip_text (browse, _ ("choose folder"));
      gtk_box_append (row, browse);
      clicked (
          browse,
          [pattern]
            {
              choose_files (
                  GTK_WIDGET (pattern), file_choice::folder,
                  _ ("choose folder"),
                  [pattern] (file_reply reply)
                    {
                      if (!reply.error.empty ())
                        throw std::runtime_error (reply.error);
                      if (!reply.paths.empty ())
                        gtk_editable_set_text (
                            GTK_EDITABLE (pattern),
                            (reply.paths.front () / "$(FILE_NAME)").c_str ());
                    });
            });
    }
  gtk_widget_set_tooltip_text (
      GTK_WIDGET (pattern),
      _ ("use $(FILE_NAME), $(SEQUENCE) or metadata variables - the extension "
         "is added automatically"));
  if (folder)
    gtk::on (
        folder, "changed",
        [=]
          {
            if (!read (folder).empty ()
                && read (pattern)
                       == "$(FILE_FOLDER)/darktable_exported/$(FILE_NAME)")
              gtk_editable_set_text (GTK_EDITABLE (pattern), "$(FILE_NAME)");
          });
  auto *replace = choice (destination, _ ("on conflict"),
                          { _ ("create unique filename"), _ ("overwrite"),
                            _ ("overwrite if changed"), _ ("skip") },
                          unsigned (initial.conflict));
  auto *clipboard = toggle (
      destination, _ ("copy delivered files to clipboard"), initial.clipboard);
  changed (where, [=] (unsigned n)
             { gtk_widget_set_sensitive (GTK_WIDGET (clipboard), n == 0); });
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
  auto *formats = section (parent, _ ("format options"));
  auto *format
      = choice (formats, inline_panel ? _ ("file format") : _ ("format"),
                labels, current);
  auto *body = GTK_BOX (gtk_box_new (GTK_ORIENTATION_VERTICAL, 3));
  gtk_box_append (parent, GTK_WIDGET (body));
  auto configure
      = std::make_shared<std::function<void (export_settings &)>> ();
  changed (format,
           [=, &workers, state = initial, previous = current,
            remembered
            = std::map<export_format, export_settings>{}] (unsigned n) mutable
             {
               if (*configure)
                 {
                   if (n == previous)
                     return;
                   export_settings last;
                   try
                     {
                       (*configure) (last);
                     }
                   catch (const std::invalid_argument &)
                     {
                       gtk_drop_down_set_selected (format, previous);
                       throw;
                     }
                   if (last.output.format != export_format::copy)
                     {
                       remembered.insert_or_assign (last.output.format, last);
                       if (!supports_masks (last.output.format))
                         last.delivery.all_masks = state.delivery.all_masks;
                       const auto support
                           = supported_metadata (last.output.format);
                       if (support.xmp)
                         {
                           if (!support.exif)
                             last.exif = state.exif;
                           if (!support.iptc)
                             last.iptc = state.iptc;
                           state = std::move (last);
                         }
                       else
                         {
                           state.size = last.size;
                           state.delivery.upscale = last.delivery.upscale;
                           state.delivery.high_quality
                               = last.delivery.high_quality;
                           state.delivery.all_masks = last.delivery.all_masks;
                           state.style = last.style;
                           state.style_mode = last.style_mode;
                         }
                     }
                 }
               previous = n;
               auto selected = state;
               if (const auto it = remembered.find (choices.at (n)->format);
                   it != remembered.end ())
                 {
                   selected.output = it->second.output;
                   selected.delivery.depth = it->second.delivery.depth;
                   selected.delivery.plane = it->second.delivery.plane;
                   selected.delivery.mask = it->second.delivery.mask;
                 }
               *configure = _format (body, *choices.at (n), selected,
                                     allow_xyz, styles, workers, *installed);
               if (change)
                 _watch (GTK_WIDGET (body), change);
             });
  if (change)
    {
      _watch (GTK_WIDGET (destination), change);
      _watch (GTK_WIDGET (format), change);
    }
  return [=]
    {
      export_settings s;
      if (folder)
        s.output.path = read (folder);
      s.conflict = export_conflict (read (replace));
      s.pattern = read (pattern);
      if (!folder
          && s.pattern == (initial.output.path / initial.pattern).string ())
        {
          s.pattern = initial.pattern;
          s.output.path = initial.output.path;
        }
      s.destination = export_destination (read (where));
      s.clipboard = read (where) == 0 && read (clipboard);
      (*configure) (s);
      return s;
    };
}
}
