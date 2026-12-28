/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "session/jobs/derived_images.hpp"
#include "ui/bauhaus/controls.h"
#include "ui/gui/preferences_ai.hpp"
#include "ui/gui/view_router.hpp"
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
                                0,
                                0,
                                0,
                                { { 0, N_ ("uncompressed") },
                                  { 6, N_ ("deflate") } } };
const setting<int> profile{
  group,
  "icc_type",
  N_ ("profile"),
  DT_COLORSPACE_NONE,
  0,
  0,
  { { DT_COLORSPACE_NONE, N_ ("image settings") },
    { DT_COLORSPACE_SRGB, N_ ("sRGB (web-safe)") },
    { DT_COLORSPACE_LIN_REC709, N_ ("linear Rec709 RGB") },
    { DT_COLORSPACE_LIN_REC2020, N_ ("linear Rec2020 RGB") },
    { DT_COLORSPACE_PROPHOTO_RGB, N_ ("linear ProPhoto RGB") } }
};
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
  GtkWidget *box = gtk_box_new (GTK_ORIENTATION_VERTICAL, 4),
            *book = gtk_notebook_new (), *canvas = nullptr,
            *process = gtk_button_new_with_label (_ ("process")),
            *notice = gtk_label_new (""),
            *output = gtk_box_new (GTK_ORIENTATION_VERTICAL, 2),
            *stamp = nullptr, *wide = nullptr, *pattern = gtk_entry_new ();
  std::array<gtk::owned<GdkTexture>, 2> comparison;
  std::optional<restoration_preview> preview;
  std::optional<job<std::array<render_frame, 2>>> rendering;
  gtk::wakeup loaded{ [this]
                        {
                          if (auto ready = take_finished (rendering))
                            {
                              const auto frames = ready->get ();
                              comparison[0].reset (frame_texture (frames[0]));
                              comparison[1].reset (frame_texture (frames[1]));
                              gtk_widget_queue_draw (canvas);
                            }
                        } };
  double split = .5, zoom = 1;
  std::optional<job<restoration_preview>> pending;
  gtk::wakeup done{ [this] { finish (); } };
  gtk::source delay;
  gtk::connections links;

  explicit restore_panel (desk &owner) : host (owner), store (host.settings ())
  {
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
    return { .ai = neural::preferences (store),
             .parameters
             = { task == 2 ? store.get (factor) : 1,
                 float (store.get (task == 0 ? raw_amount : amount) / 100),
                 store.get (preserve) },
             .raw = task == 0,
             .depth = bits == 8    ? precision::u8
                      : bits == 16 ? precision::u16
                                   : precision::f32,
             .compression = store.get (compression),
             .profile
             = dt_colorspaces_color_profile_type_t (store.get (profile)),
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
    gtk_widget_set_visible (wide, task == 1);
    gtk_widget_set_visible (stamp, task == 0);
    gtk_editable_set_text (GTK_EDITABLE (pattern),
                           store.get (patterns[task]).c_str ());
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
                 options = settings ()] (std::stop_token stop)
                  {
                    auto catalog = catalog_store::read_only (path);
                    return preview_restoration (catalog, source, options,
                                                stop);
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
    gtk_widget_queue_draw (canvas);
    if (preview)
      rendering = host.workers ().submit (
          [images = *preview, target = host.output ().device] (std::stop_token)
            {
              return std::array{ display_rgb (images.before, target),
                                 display_rgb (images.after, target) };
            },
          loaded.remote ());
  }
  void
  draw (GtkSnapshot *snapshot, int w, int h)
  {
    if (!comparison[0])
      return;
    for (int i = 0; i < 2; ++i)
      {
        auto *image = comparison[i].get ();
        const double width = gdk_texture_get_width (image),
                     height = gdk_texture_get_height (image);
        const double scale = zoom * std::min (w / width, h / height);
        graphene_rect_t clip, area;
        graphene_rect_init (&clip, i ? w * split : 0, 0,
                            w * (i ? 1 - split : split), h);
        graphene_rect_init (&area, (w - width * scale) * .5,
                            (h - height * scale) * .5, width * scale,
                            height * scale);
        gtk_snapshot_push_clip (snapshot, &clip);
        gtk_snapshot_append_texture (snapshot, image, &area);
        gtk_snapshot_pop (snapshot);
      }
    const GdkRGBA white{ 1, 1, 1, .85f };
    const auto bar = GRAPHENE_RECT_INIT (float (w * split), 0, 1, float (h));
    gtk_snapshot_append_color (snapshot, &white, &bar);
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
        _ ("restoration preview"), 0, 160,
        [weak = weak_from_this ()] (GtkSnapshot *snapshot, int w, int h, int)
          {
            if (auto self = weak.lock ())
              self->draw (snapshot, w, h);
          });
    gtk_widget_set_tooltip_text (
        canvas, _ ("drag to compare with the original, scroll to zoom"));
    bind_input (
        canvas,
        { .drag =
              [weak = weak_from_this ()] (drag_phase, pointer_sample p)
            {
              if (auto self = weak.lock ())
                {
                  self->split = std::clamp (
                      p.x / gtk_widget_get_width (self->canvas), 0., 1.);
                  gtk_widget_queue_draw (self->canvas);
                }
            },
          .scroll =
              [weak = weak_from_this ()] (pointer_sample, double, double dy)
            {
              if (auto self = weak.lock ())
                {
                  self->zoom
                      = std::clamp (self->zoom * std::pow (1.2, -dy), 1., 16.);
                  gtk_widget_queue_draw (self->canvas);
                }
              return true;
            } });
    append (box, canvas);
    gtk_label_set_wrap (GTK_LABEL (notice), true);
    gtk_label_set_wrap_mode (GTK_LABEL (notice), PANGO_WRAP_WORD_CHAR);
    append (box, notice);
    append (box, process);
    gtk_widget_set_tooltip_text (process, _ ("process selected images"));
    links.push_back (gtk::connect (
        process, "clicked",
        [this]
          {
            _start (host, _inputs (host, host.targets ().versions),
                    settings ());
          }));
    auto *parameters = gtk_expander_new (_ ("output parameters"));
    auto *body = gtk_box_new (GTK_ORIENTATION_VERTICAL, 2);
    append (body, output);
    append (output, choice (depth));
    append (output, choice (compression));
    append (output, choice (profile));
    wide = check (preserve);
    append (output, wide);
    stamp = check (mark);
    append (body, stamp);
    append (body, check (add));
    append (body, pattern);
    gtk_widget_set_tooltip_text (pattern,
                                 _ ("output path without the file extension"));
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
