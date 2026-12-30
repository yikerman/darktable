/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "session/jobs/derived_images.hpp"
#include "ui/bauhaus/controls.h"
#include "ui/gui/desktop/curve.h"
#include "ui/gui/desktop/theme.h"
#include "ui/gui/metadata_tags.hpp"
#include "ui/gui/preferences_ai.hpp"
#include "ui/gui/preferences_dialogs.hpp"
#include "ui/gui/view_router.hpp"
#include "ui/panels/variables.hpp"
#include "ui/views/darkroom.hpp"

#include <algorithm>
#include <cmath>
#include <expected>
#include <format>

namespace dt
{
namespace
{
std::vector<original_input>
_inputs (desk &host, std::span<const version_id> ids)
{
  auto live = host.editor () ? host.editor ()->current () : nullptr;
  return capture_originals (host.store (), ids,
                            live ? &live->document : nullptr);
}

void
_start (desk &d, std::vector<original_input> inputs,
        std::variant<hdr_settings, restore_settings> settings)
{
  using outcome = std::expected<derived_result, std::string>;
  const bool hdr = std::holds_alternative<hdr_settings> (settings);
  d.jobs ().start (
      hdr ? _ ("create HDR") : _ ("neural restore"),
      [path = d.store ().file (), inputs = std::move (inputs),
       settings = std::move (settings)] (std::stop_token stop,
                                         job_progress &progress) -> outcome
        {
          auto store = catalog_store::existing (path);
          try
            {
              return derive_images (store, inputs, settings, stop,
                                    std::ref (progress));
            }
          catch (const std::invalid_argument &error)
            {
              return std::unexpected (error.what ());
            }
        },
      [&d, hdr] (std::optional<outcome> result, bool) -> job_report
        {
          if (!result)
            return { _ ("canceled") };
          if (!*result)
            return { result->error (), severity::error };
          auto &created = result->value ();
          if (!created.imported.empty ())
            d.events ().publish (catalog_change{ created.imported });
          return { std::string (hdr ? _ ("wrote merged HDR ")
                                    : _ ("wrote restored image "))
                   + created.files.front ().filename ().string () };
        });
}

constexpr auto group = "plugins/lighttable/neural_restore";
const setting<int> preview_height{
  group, "preview_height", N_ ("preview height"), 200, 100, 800
};
const setting<bool> expand_output{ group, "expand_output",
                                   N_ ("output parameters") };
const setting<double> tooltip_zoom{
  group, "preview_tooltip_zoom", N_ ("preview zoom"), 2, 0, 8
};
const setting<int> page{ group, "active_page", N_ ("task"), 0, 0, 2 };
const setting<double> raw_amount{
  group, "raw_strength", N_ ("strength"), 100, 0, 100
};
const setting<double> amount{
  group, "strength", N_ ("strength"), 100, 0, 100
};
const setting<int> factor{
  group, "scale", N_ ("scale"), 2, 0, 0, { { 2, "2x" }, { 4, "4x" } }
};
const setting<int> depth{
  group,
  "bpp",
  N_ ("bit depth"),
  16,
  0,
  0,
  { { 8, N_ ("8 bit") }, { 16, N_ ("16 bit") }, { 32, N_ ("32 bit (float)") } }
};
const setting<int> compression{ group,
                                "compression",
                                N_ ("compression"),
                                2,
                                0,
                                0,
                                { { 0, N_ ("uncompressed") },
                                  { 1, N_ ("deflate") },
                                  { 2, N_ ("deflate with predictor") } } };
const setting<std::string> icc_file{ group, "icc_filename", N_ ("ICC file") };
const setting<bool> mark{ group, "mark_output",
                          N_ ("mark AI raw denoise output as denoised"),
                          true };
const setting<bool> preserve{ group, "preserve_wide_gamut",
                              N_ ("preserve wide-gamut colors"), true };
const setting<bool> add{ group, "add_catalog",
                         N_ ("add to the current collection"), true };
const std::array patterns{
  setting<std::string>{ group, "raw_denoise", N_ ("output path"),
                        "$(FILE_FOLDER)/$(FILE.NAME)_raw-denoise" },
  setting<std::string>{ group, "denoise", N_ ("output path"),
                        "$(FILE_FOLDER)/$(FILE.NAME)_denoise" },
  setting<std::string>{ group, "upscale", N_ ("output path"),
                        "$(FILE_FOLDER)/$(FILE.NAME)_upscale" }
};

struct restore_panel : std::enable_shared_from_this<restore_panel>
{
  desk &host;
  settings_store &store;
  setting<int> profile{ group,
                        "icc_type",
                        N_ ("profile"),
                        DT_COLORSPACE_NONE,
                        0,
                        0,
                        { { DT_COLORSPACE_NONE, N_ ("image settings") } } };
  GtkEntry *icc = nullptr;
  GtkWidget *box = gtk_box_new (GTK_ORIENTATION_VERTICAL, 4),
            *book = gtk_notebook_new (), *canvas = nullptr,
            *picker = bauhaus::picker_button (_ ("pick preview area")),
            *process = gtk_button_new_with_label (_ ("process")),
            *notice = gtk_label_new (""),
            *output = gtk_box_new (GTK_ORIENTATION_VERTICAL, 2),
            *stamp = nullptr, *wide = nullptr, *pattern = gtk_entry_new ();
  std::array<gtk::owned<GdkTexture>, 2> comparison;
  struct prepared
  {
    restoration_preview images;
    std::optional<bound_target> delivery;
  };
  std::optional<prepared> preview;
  std::optional<job<std::array<render_frame, 2>>> rendering;
  gtk::wakeup loaded{ [this]
                        {
                          if (auto ready = take_finished (rendering))
                            {
                              const auto frames = ready->get ();
                              comparison[0].reset (frame_texture (frames[0]));
                              comparison[1].reset (frame_texture (frames[1]));
                              gtk_widget_set_sensitive (picker, true);
                              gtk_widget_queue_draw (canvas);
                            }
                        } };
  double split = .5, zoom = 1;
  pixel_point center{ .5, .5 };
  std::optional<pixel_point> picking;
  bool dragging = false, recenter = false;
  std::optional<job<prepared>> pending;
  gtk::wakeup done{ [this] { finish (); } };
  gtk::source delay;
  gtk::connections links;

  explicit restore_panel (desk &owner) : host (owner), store (host.settings ())
  {
    // older panels saved the deflate level in place of the compression mode
    if (store.text (group, compression.key) == "6")
      store.set (compression, 1);
    const bool xyz = store.get (files::allow_lab_output);
    for (auto [type, label] : files::profiles)
      if (files::output_choice (type, xyz))
        profile.choices.push_back ({ type, label });
  }
  ~restore_panel ()
  {
    if (pending)
      pending->cancel ();
  }
  void
  append (GtkWidget *parent, GtkWidget *child)
  {
    gtk_box_append (GTK_BOX (parent), child);
  }
  restore_settings
  settings () const
  {
    int task = store.get (page);
    auto bits = store.get (depth);
    const int mode = store.get (compression);
    return { .ai = neural::preferences (store),
             .parameters
             = { task == 2 ? store.get (factor) : 1,
                 float (store.get (task == 0 ? raw_amount : amount) / 100),
                 store.get (preserve) },
             .raw = task == 0,
             .depth = bits == 8    ? precision::u8
                      : bits == 16 ? precision::u16
                                   : precision::f32,
             .compression = mode ? 6 : 0,
             .predictor = mode == 2,
             .delivery = preview ? preview->delivery : std::nullopt,
             .pattern = store.get (patterns[task]),
             .add_to_catalog = store.get (add),
             .mark_output = store.get (mark) };
  }
  void
  message (const char *text)
  {
    gtk_label_set_text (GTK_LABEL (notice), text);
    gtk_widget_set_visible (notice, *text != 0);
  }
  void
  update ()
  {
    if (pending)
      pending->cancel ();
    pending.reset ();
    delay = {};
    preview.reset ();
    display ();
    gtk_widget_set_sensitive (process, false);
    const int task = store.get (page);
    gtk_widget_set_visible (output, task != 0);
    gtk_widget_set_visible (gtk_widget_get_parent (GTK_WIDGET (icc)),
                            store.get (profile) == DT_COLORSPACE_FILE);
    gtk_widget_set_visible (wide, task == 1);
    gtk_widget_set_visible (stamp, task == 0);
    const auto path = store.get (patterns[task]);
    if (path != gtk_editable_get_text (GTK_EDITABLE (pattern)))
      {
        gtk_editable_set_text (GTK_EDITABLE (pattern), path.c_str ());
        gtk_editable_set_position (GTK_EDITABLE (pattern), -1);
      }
    if (!store.get (neural::enabled))
      {
        message (_ ("enable AI features in preferences"));
        return;
      }
    auto ids = host.targets ().versions;
    if (ids.empty ())
      {
        message (_ ("select a photograph"));
        return;
      }
    message (_ ("preparing preview..."));
    delay = gtk::after (
        180,
        [this]
          {
            auto ids = host.targets ().versions;
            if (ids.empty ())
              return;
            auto inputs = _inputs (host, std::span (ids).first (1));
            pending = host.workers ().submit (
                [source = inputs.front (), path = host.store ().file (),
                 options = settings (), type = store.get (profile),
                 file = store.get (icc_file)] (std::stop_token stop) mutable
                  {
                    if (!options.raw && type != DT_COLORSPACE_NONE)
                      {
                        auto output = DT_COLOR_TARGET_NONE;
                        output.type
                            = dt_colorspaces_color_profile_type_t (type);
                        options.delivery = files::bind_profile (output, file);
                      }
                    auto catalog = catalog_store::read_only (path);
                    return prepared{ preview_restoration (catalog, source,
                                                          options, stop),
                                     std::move (options.delivery) };
                  },
                done.remote ());
          });
  }
  void
  finish ()
  {
    if (auto work = take_finished (pending))
      {
        try
          {
            preview = work->get ();
            display ();
            gtk_widget_set_sensitive (process, true);
            message ("");
          }
        catch (const std::exception &e)
          {
            message (e.what ());
          }
      }
  }
  void
  display ()
  {
    if (rendering)
      rendering->cancel ();
    rendering.reset ();
    comparison = {};
    gtk_widget_set_sensitive (picker, false);
    dragging = false;
    pick ({});
    if (preview)
      rendering = host.workers ().submit (
          [images = preview->images,
           target = host.output ().device] (std::stop_token)
            {
              return std::array{ display_rgb (images.before, target),
                                 display_rgb (images.after, target) };
            },
          loaded.remote ());
  }
  static graphene_rect_t
  fit (double w, double h, double width, double height)
  {
    const double scale = std::min (w / width, h / height);
    return GRAPHENE_RECT_INIT (float ((w - width * scale) / 2),
                               float ((h - height * scale) / 2),
                               float (width * scale), float (height * scale));
  }

  pixel_rect
  crop () const
  {
    auto *photo = comparison[1].get ();
    const int width = gdk_texture_get_width (photo),
              height = gdk_texture_get_height (photo);
    const double w = gtk_widget_get_width (canvas),
                 h = gtk_widget_get_height (canvas);
    const double scale
        = zoom * std::max (1., std::min (w / width, h / height));
    const auto at = picking.value_or (center);
    const int cw = std::clamp (int (std::round (w / scale)), 1, width);
    const int ch = std::clamp (int (std::round (h / scale)), 1, height);
    return { std::clamp (int (at.x * width) - cw / 2, 0, width - cw),
             std::clamp (int (at.y * height) - ch / 2, 0, height - ch), cw,
             ch };
  }

  graphene_rect_t
  thumbnail () const
  {
    auto *photo = comparison[0].get ();
    return fit (gtk_widget_get_width (canvas), gtk_widget_get_height (canvas),
                gdk_texture_get_width (photo), gdk_texture_get_height (photo));
  }

  void
  pick (std::optional<pixel_point> point)
  {
    picking = point;
    if (picking)
      gtk_widget_set_state_flags (picker, GTK_STATE_FLAG_CHECKED, false);
    else
      gtk_widget_unset_state_flags (picker, GTK_STATE_FLAG_CHECKED);
    gtk_accessible_update_state (
        GTK_ACCESSIBLE (picker), GTK_ACCESSIBLE_STATE_PRESSED,
        picking ? GTK_ACCESSIBLE_TRISTATE_TRUE : GTK_ACCESSIBLE_TRISTATE_FALSE,
        -1);
    gtk_widget_set_cursor_from_name (canvas, nullptr);
    gtk_widget_queue_draw (canvas);
  }

  void
  point_at (pointer_sample p, bool commit)
  {
    const auto thumb = thumbnail ();
    const pixel_point at{ (p.x - thumb.origin.x) / thumb.size.width,
                          (p.y - thumb.origin.y) / thumb.size.height };
    if (at.x < 0 || at.x > 1 || at.y < 0 || at.y > 1)
      return;
    if (commit)
      {
        center = at;
        pick ({});
      }
    else
      {
        picking = at;
        gtk_widget_queue_draw (canvas);
      }
  }

  void
  draw_picker (GtkSnapshot *snapshot, int w, int h)
  {
    const auto thumb = thumbnail ();
    const auto patch = crop ();
    gtk_snapshot_append_texture (snapshot, comparison[0].get (), &thumb);
    const double sx
        = thumb.size.width / gdk_texture_get_width (comparison[1].get ()),
        sy = thumb.size.height / gdk_texture_get_height (comparison[1].get ());
    const auto area = GRAPHENE_RECT_INIT (0, 0, float (w), float (h));
    auto *cr = gtk_snapshot_append_cairo (snapshot, &area);
    const auto outline = [&]
      {
        cairo_rectangle (cr, thumb.origin.x + patch.x * sx,
                         thumb.origin.y + patch.y * sy, patch.width * sx,
                         patch.height * sy);
      };
    cairo_rectangle (cr, 0, 0, w, h);
    outline ();
    cairo_set_fill_rule (cr, CAIRO_FILL_RULE_EVEN_ODD);
    cairo_set_source_rgba (cr, 0, 0, 0, .5);
    cairo_fill (cr);
    outline ();
    cairo_set_source_rgba (cr, 1, 1, 1, .8);
    cairo_set_line_width (cr, 1.5);
    cairo_stroke (cr);
    cairo_destroy (cr);
    caption (snapshot, w, h, _ ("click to select preview area"), true);
  }

  void
  caption (GtkSnapshot *snapshot, int w, int h, const char *text,
           bool centered)
  {
    g_autoptr (PangoLayout) layout
        = gtk_widget_create_pango_layout (canvas, text);
    int width, height;
    pango_layout_get_pixel_size (layout, &width, &height);
    const float x = centered ? 0 : w - width - 8, y = h - height - 6;
    const auto area = GRAPHENE_RECT_INIT (x, y, w - x, h - y);
    const GdkRGBA black{ 0, 0, 0, .6f }, white{ 1, 1, 1, 1 };
    gtk_snapshot_append_color (snapshot, &black, &area);
    const auto offset
        = GRAPHENE_POINT_INIT (centered ? (w - width) * .5f : x + 4, y + 3);
    gtk_snapshot_save (snapshot);
    gtk_snapshot_translate (snapshot, &offset);
    gtk_snapshot_append_layout (snapshot, layout, &white);
    gtk_snapshot_restore (snapshot);
  }

  void
  draw (GtkSnapshot *snapshot, int w, int h, bool inspector = false)
  {
    const auto bounds = GRAPHENE_RECT_INIT (0, 0, float (w), float (h));
    const GdkRGBA gray{ .15f, .15f, .15f, 1 };
    gtk_snapshot_append_color (snapshot, &gray, &bounds);
    if (!comparison[0])
      return;
    if (picking)
      return draw_picker (snapshot, w, h);
    const auto patch = crop ();
    const auto frame = fit (w, h, patch.width, patch.height);
    const double scale = frame.size.width / patch.width;
    const double x = frame.origin.x, y = frame.origin.y;
    const double divider = x + frame.size.width * split;
    auto *photo = comparison[1].get ();
    const auto area = GRAPHENE_RECT_INIT (
        float (x - patch.x * scale), float (y - patch.y * scale),
        float (gdk_texture_get_width (photo) * scale),
        float (gdk_texture_get_height (photo) * scale));
    for (int i = 0; i < 2; ++i)
      {
        const auto clip
            = GRAPHENE_RECT_INIT (float (i ? divider : x), float (y),
                                  float (i ? w - x - divider : divider - x),
                                  float (patch.height * scale));
        gtk_snapshot_push_clip (snapshot, &clip);
        if ((inspector && scale >= 1)
            || gdk_texture_get_width (comparison[i].get ())
                   < gdk_texture_get_width (photo))
          gtk_snapshot_append_scaled_texture (snapshot, comparison[i].get (),
                                              GSK_SCALING_FILTER_NEAREST,
                                              &area);
        else
          gtk_snapshot_append_texture (snapshot, comparison[i].get (), &area);
        gtk_snapshot_pop (snapshot);
      }
    const GdkRGBA white{ 1, 1, 1, .85f };
    const auto bar = GRAPHENE_RECT_INIT (float (divider), float (y), 1.5f,
                                         float (patch.height * scale));
    gtk_snapshot_append_color (snapshot, &white, &bar);
    if (inspector || zoom != 1)
      {
        auto percent = std::lround (scale * 100);
        const auto text
            = std::vformat (_ ("zoom {}%"), std::make_format_args (percent));
        caption (snapshot, w, h, text.c_str (), false);
      }
  }

  bool
  tooltip (GtkTooltip *tip)
  {
    const auto magnification = store.get (tooltip_zoom);
    if (!comparison[0] || picking || dragging || magnification <= 0)
      return false;
    const auto patch = crop ();
    const double scale
        = std::min (std::max (magnification, 1.),
                    1024. / std::max (patch.width, patch.height));
    auto *area = snapshot_area (
        _ ("restoration preview"), int (patch.width * scale),
        int (patch.height * scale),
        [weak = weak_from_this ()] (GtkSnapshot *snapshot, int w, int h, int)
          {
            if (auto self = weak.lock ())
              self->draw (snapshot, w, h, true);
          });
    gtk_tooltip_set_custom (tip, area);
    return true;
  }

  graphene_rect_t
  viewport () const
  {
    const auto patch = crop ();
    return fit (gtk_widget_get_width (canvas), gtk_widget_get_height (canvas),
                patch.width, patch.height);
  }

  bool
  near_divider (double x) const
  {
    const auto frame = viewport ();
    return std::abs (x - frame.origin.x - frame.size.width * split) < 3;
  }

  void
  drag (drag_phase phase, pointer_sample p)
  {
    if (!comparison[0])
      return;
    if (phase == drag_phase::begin)
      {
        if (picking)
          return point_at (p, true);
        dragging = true;
      }
    if (!dragging)
      return;
    if (phase == drag_phase::cancel || phase == drag_phase::end)
      {
        dragging = false;
        return;
      }
    if (phase == drag_phase::begin && near_divider (p.x))
      return;
    const auto frame = viewport ();
    split = std::clamp ((p.x - frame.origin.x) / frame.size.width, 0., 1.);
    gtk_widget_queue_draw (canvas);
  }
  GtkWidget *
  choice (const setting<int> &s)
  {
    std::vector<bauhaus::option> labels;
    for (auto &v : s.choices)
      labels.push_back ({ v.value, _ (v.label) });
    return bauhaus::chooser (
        _ (s.label), labels, store.get (s),
        [weak = weak_from_this (), &s] (int next)
          {
            if (auto self = weak.lock ())
              {
                self->store.set (s, next);
                if (&s != &compression && &s != &depth)
                  self->update ();
              }
          },
        s.initial);
  }
  GtkWidget *
  check (const setting<bool> &s)
  {
    auto *w = gtk_check_button_new_with_label (_ (s.label));
    gtk_check_button_set_active (GTK_CHECK_BUTTON (w), store.get (s));
    links.push_back (gtk::connect (
        w, "toggled",
        [this, &s] (GtkCheckButton *b)
          {
            store.set (s, bool (gtk_check_button_get_active (b)));
            if (&s == &preserve)
              update ();
          }));
    return w;
  }
  GtkWidget *
  strength (const setting<double> &s)
  {
    return bauhaus::slider (
        _ (s.label), { 0, 100, 1, 100, 0, 0, 100, "%" }, store.get (s),
        [weak = weak_from_this (), &s] (drag_phase phase, double value)
          {
            if (auto self = weak.lock (); self && phase == drag_phase::end)
              {
                self->store.set (s, value);
                self->update ();
              }
          });
  }
  void
  build ()
  {
    gtk_widget_add_css_class (book, "selection-actions");
    append (box, book);
    for (auto [label, widget] :
         { std::pair{ _ ("raw denoise"), strength (raw_amount) },
           std::pair{ _ ("denoise"), strength (amount) },
           std::pair{ _ ("upscale"), choice (factor) } })
      {
        auto *title = gtk_label_new (label);
        gtk_widget_set_tooltip_text (title, label);
        gtk_widget_add_css_class (title, "caption");
        gtk_notebook_append_page (GTK_NOTEBOOK (book), widget, title);
        auto *tab = gtk_notebook_get_page (GTK_NOTEBOOK (book), widget);
        g_object_set (tab, "tab-expand", true, "tab-fill", true, nullptr);
      }
    gtk_notebook_set_current_page (GTK_NOTEBOOK (book), store.get (page));
    links.push_back (
        gtk::connect (book, "switch-page",
                      [this] (GtkNotebook *, GtkWidget *, guint tab)
                        {
                          store.set (page, int (tab));
                          update ();
                        }));
    canvas = snapshot_area (
        _ ("restoration preview"), 0, preview_height.initial,
        [weak = weak_from_this ()] (GtkSnapshot *snapshot, int w, int h,
                                    int scale)
          {
            if (auto self = weak.lock ())
              {
                self->draw (snapshot, w, h);
                const auto area
                    = GRAPHENE_RECT_INIT (0, 0, float (w), float (h));
                auto *cr = gtk_snapshot_append_cairo (snapshot, &area);
                draw_graph_handle (self->canvas, { cr, w, h, scale, {}, {} });
                cairo_destroy (cr);
              }
          });
    gtk_widget_set_has_tooltip (canvas, true);
    links.push_back (
        gtk::connect (canvas, "query-tooltip",
                      [this] (GtkWidget *self, int, int, bool, GtkTooltip *tip)
                        { return tooltips_enabled (self) && tooltip (tip); }));
    bind_graph (
        canvas,
        { store.get (preview_height), preview_height.minimum,
          preview_height.maximum,
          [weak = weak_from_this ()] (int h)
            {
              if (auto self = weak.lock ())
                self->store.set (preview_height, h);
            } },
        { .drag =
              [weak = weak_from_this ()] (drag_phase phase, pointer_sample p)
            {
              if (auto self = weak.lock ())
                self->drag (phase, p);
            },
          .motion =
              [weak = weak_from_this ()] (pointer_sample p)
            {
              if (auto self = weak.lock (); self && self->comparison[0])
                {
                  if (self->picking)
                    return self->point_at (p, false);
                  gtk_widget_set_cursor_from_name (
                      self->canvas,
                      self->near_divider (p.x) ? "col-resize" : nullptr);
                }
            },
          .scroll =
              [weak = weak_from_this ()] (pointer_sample, double, double dy)
            {
              if (auto self = weak.lock ();
                  self && self->comparison[0] && !self->picking)
                {
                  self->zoom
                      = std::clamp (self->zoom * std::pow (1.2, -dy), 1., 16.);
                  gtk_widget_queue_draw (self->canvas);
                  return true;
                }
              return false;
            } });
    append (box, canvas);
    gtk_label_set_wrap (GTK_LABEL (notice), true);
    gtk_label_set_wrap_mode (GTK_LABEL (notice), PANGO_WRAP_WORD_CHAR);
    append (box, notice);
    auto *actions = gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 4);
    append (box, actions);
    gtk_widget_set_hexpand (process, true);
    append (actions, process);
    append (actions, picker);
    gtk_widget_set_tooltip_text (
        picker, _ ("click to pick preview area on the image "
                   "thumbnail\ndouble-click to reset to center"));
    // the button also emits clicked after a captured double click
    bind_input (picker,
                { .click =
                      [weak = weak_from_this ()] (pointer_sample, int clicks)
                    {
                      if (auto self = weak.lock ())
                        self->recenter = clicks == 2;
                    },
                  .capture = true });
    links.push_back (gtk::connect (
        picker, "clicked",
        [this]
          {
            if (std::exchange (recenter, false))
              {
                center = { .5, .5 };
                pick ({});
              }
            else
              pick (picking ? std::nullopt : std::optional (center));
          }));

    gtk_widget_set_tooltip_text (process, _ ("process selected images"));
    links.push_back (gtk::connect (
        process, "clicked",
        [this]
          {
            auto options = settings ();
            export_settings fields;
            labels::filter_metadata (store, fields);
            options.hidden = std::move (fields.hidden);
            _start (host, _inputs (host, host.targets ().versions),
                    std::move (options));
          }));
    auto *parameters = gtk_expander_new (_ (expand_output.label));
    gtk_expander_set_expanded (GTK_EXPANDER (parameters),
                               store.get (expand_output));
    links.push_back (gtk::connect (
        parameters, "notify::expanded",
        [this, parameters]
          {
            store.set (expand_output, bool (gtk_expander_get_expanded (
                                          GTK_EXPANDER (parameters))));
          }));
    auto *body = gtk_box_new (GTK_ORIENTATION_VERTICAL, 2);
    append (body, output);
    auto *bits = choice (depth);
    gtk_widget_set_tooltip_text (bits, _ ("output TIFF bit depth"));
    append (output, bits);
    auto *compress = choice (compression);
    gtk_widget_set_tooltip_text (compress, _ ("output TIFF compression"));
    append (output, compress);
    auto *profiles = choice (profile);
    gtk_widget_set_tooltip_text (
        profiles, _ ("color profile embedded in the output TIFF"));
    append (output, profiles);
    icc = files::path (GTK_BOX (output), _ ("ICC file"), file_choice::open,
                       store.get (icc_file));
    links.push_back (gtk::connect (icc, "changed",
                                   [this]
                                     {
                                       store.set (icc_file, files::read (icc));
                                       update ();
                                     }));
    wide = check (preserve);
    append (output, wide);
    stamp = check (mark);
    append (body, stamp);
    append (body, check (add));
    auto *directory = gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 2);
    append (body, directory);
    append (directory, pattern);
    gtk_widget_set_hexpand (pattern, true);
    gtk_widget_set_tooltip_text (
        pattern, _ ("output path without the file extension\n"
                    "$(FILE_FOLDER) = source image folder\n"
                    "$(FILE.NAME) = source name without extension"));
    complete_variables (GTK_ENTRY (pattern));
    auto *browse = gtk_button_new_from_icon_name ("folder-open-symbolic");
    gtk_widget_set_tooltip_text (browse, _ ("select directory"));
    append (directory, browse);
    links.push_back (gtk::connect (
        browse, "clicked",
        [this, browse]
          {
            const int task = store.get (page);
            const std::filesystem::path current = store.get (patterns[task]);
            auto name = current.filename ();
            if (name.empty () || name == ".")
              name
                  = std::filesystem::path (patterns[task].initial).filename ();
            choose_files (
                browse, file_choice::folder, _ ("select directory"),
                [weak = weak_from_this (), task, name] (file_reply reply)
                  {
                    if (!reply.error.empty ())
                      throw std::runtime_error (reply.error);
                    if (auto self = weak.lock ();
                        self && !reply.paths.empty ()
                        && self->store.get (page) == task)
                      {
                        auto *entry = GTK_EDITABLE (self->pattern);
                        gtk_editable_set_text (
                            entry, (reply.paths.front () / name).c_str ());
                        gtk_editable_set_position (entry, -1);
                      }
                  },
                current.is_absolute () ? current.parent_path ()
                                       : std::filesystem::path{});
          }));
    links.push_back (gtk::connect (
        pattern, "changed",
        [this]
          {
            store.set (
                patterns[store.get (page)],
                std::string (gtk_editable_get_text (GTK_EDITABLE (pattern))));
          }));
    gtk_expander_set_child (GTK_EXPANDER (parameters), body);
    append (box, parameters);
    update ();
  }
};

panel_instance
_build (desk &d)
{
  auto panel = std::make_shared<restore_panel> (d);
  panel->build ();
  return { .widget = panel->box,
           .owner = panel,
           .update = [panel] { panel->update (); },
           .display = [panel] { panel->display (); } };
}
}

void
neural::apply (desk &owner)
{
  struct registration
  {
    panel_host::handle panel;
  };
  auto *window = owner.window ();
  const bool active
      = ai::inference_available () && owner.settings ().get (enabled);
  if (bool (gtk::attached<registration> (window)) == active)
    return;
  if (active)
    gtk::attach<registration> (
        window, owner.panels ().add ({ .name = "neural_restore",
                                       .label = N_ ("neural restore"),
                                       .views = { "lighttable", "darkroom" },
                                       .side = panel_side::right,
                                       .position = 400,
                                       .build = _build,
                                       .expanded = false }));
  else
    {
      gtk::detach<registration> (window);
      if (!owner.view ().empty ())
        owner.panels ().open (owner.view ());
    }
}

namespace parts
{
extern const part neural_restore{
  .actions = { { .name = "image/hdr",
                 .label = N_ ("create HDR"),
                 .run =
                     [] (const action_call &call)
                   {
                     _start (call.host,
                             _inputs (call.host, call.photos.versions),
                             neural::alignment (call.host.settings ()));
                   },
                 .views = { "lighttable" },
                 .enabled = [] (const action_call &call)
                   { return !call.photos.versions.empty (); } } },
};
}
}
