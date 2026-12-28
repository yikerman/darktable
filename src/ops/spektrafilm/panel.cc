/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "core/work_queue.h"
#include "ops/spektrafilm/pack.h"
#include "runtime/analysis.h"
#include "ui/gtk_ffi.hpp"
#include "ui/gui/settings.hpp"
#include "ui/panels/operation_gui.hpp"
#include <algorithm>
#include <cmath>
#include <format>
#include <glib/gi18n.h>

namespace dt::ops
{
namespace
{
using params = spektrafilm_settings;
constexpr const char *group = "plugins/darkroom/spektrafilm";
struct gauge
{
  const char *label;
  float edge;
};
constexpr gauge formats[]
    = { { N_ ("half-frame"), 24.0f },   { N_ ("35mm"), 36.0f },
        { N_ ("6x6"), 56.0f },          { N_ ("6x7"), 69.0f },
        { N_ ("6x9"), 84.0f },          { N_ ("4x5"), 120.0f },
        { N_ ("8x10"), 244.0f },        { N_ ("Super 8"), 5.79f },
        { N_ ("16mm"), 10.26f },        { N_ ("Super 16"), 12.52f },
        { N_ ("Super 35"), 24.89f },    { N_ ("VistaVision"), 37.72f },
        { N_ ("65mm 5-perf"), 52.63f }, { N_ ("IMAX 15-perf"), 69.6f } };
constexpr int custom = std::size (formats);
int
format (float edge)
{
  return int (
      std::ranges::find_if (formats, [=] (auto f)
                              { return std::abs (f.edge - edge) < .01f; })
      - formats);
}
GtkWidget *
box (GtkOrientation direction = GTK_ORIENTATION_VERTICAL)
{
  return gtk_box_new (direction, 4);
}
void
append (GtkWidget *parent, GtkWidget *w)
{
  gtk_box_append (GTK_BOX (parent), w);
}
struct loaded
{
  std::optional<pinned_asset> asset{};
  film::inventory index{};
  std::optional<film::release> update{};
  std::vector<film::method_source> methods{};
  std::optional<film::method_source> selection{};
};
struct panel : std::enable_shared_from_this<panel>
{
  panel_context c;
  instance_id id;
  GtkWidget *root = box (), *main = box (), *notice = gtk_label_new (nullptr),
            *button = gtk_button_new_with_label (_ ("download data pack"));
  GtkWidget *book = nullptr, *page = nullptr, *update = nullptr,
            *check = nullptr;
  std::map<std::string, GtkWidget *, std::less<>> controls;
  std::vector<GtkWidget *> sliders{};
  std::optional<job<loaded>> reading{};
  std::optional<job<float>> measuring{};
  std::optional<asset_id> requested{};
  std::optional<loaded> current{};
  std::optional<gesture> drag{};
  std::vector<film::method_source> remembered{};
  std::optional<edit_session::snapshot> switching{};
  gtk::connections links{}, body{};
  gtk::wakeup ready{ [this] { done (); } };
  gtk::source bind{}, rebuild{};
  std::shared_ptr<const edit_session::snapshot> pending{};
  bool bound = true, showing = false, quick = false, pick_scale = false;
  std::string emulsion{}, paper{};
  explicit panel (const panel_context &context, instance_id target, bool small)
      : c (context), id (target), quick (small)
  {
  }
  void
  send (operation_values p)
  {
    if (!bound || showing || !current || !c.find (id))
      return;
    p.fields.at ("pack") = current->asset->id ();
    c.actions.send (c.editor.id (),
                    replace_settings{ id, std::move (p), drag });
  }
  void
  modify (auto fn)
  {
    if (bound && !showing && current)
      if (auto p = c.find<params> (id))
        {
          fn (*p);
          send (*p);
        }
  }
  void
  finish (bool cancel)
  {
    if (auto end = std::exchange (drag, {}))
      c.actions.send (c.editor.id (), end_drag{ *end, cancel });
  }
  void
  clear ()
  {
    rebuild = {};
    body.clear ();
    for (auto *w : sliders)
      bauhaus::set_change (w, {});
    sliders.clear ();
    controls.clear ();
    while (auto *w = gtk_widget_get_first_child (main))
      gtk_box_remove (GTK_BOX (main), w);
    book = page = update = check = nullptr;
  }
  void
  unbind ()
  {
    bound = false;
    links.clear ();
    body.clear ();
    pending.reset ();
    bind = {};
    rebuild = {};
    if (reading)
      reading->cancel ();
    if (measuring)
      measuring->cancel ();
    for (auto *w : sliders)
      bauhaus::set_change (w, {});
    finish (true);
  }
  void
  pick (GtkWidget *button, bool scale)
  {
    if (!c.find (id))
      return;
    if (measuring)
      {
        measuring->cancel ();
        measuring.reset ();
      }
    c.pick_area ({ button, id, measurement_space::working },
                 [this, scale]
                   {
                     pending = std::make_shared<const edit_session::snapshot> (
                         c.editor.current ());
                     return [this, ticket = std::weak_ptr (pending),
                             scale] (const picked_colors &reading)
                       {
                         const auto &values = reading.input;
                         auto now = ticket.lock ();
                         if (!now || *now != c.editor.current () || !current)
                           return;
                         auto p = c.find<params> (id);
                         if (!p)
                           return;
                         if (measuring)
                           measuring->cancel ();
                         pick_scale = scale;
                         measuring = c.workers->submit (
                             [asset = *current->asset,
                              working = (*now)->working, rgb = values.maximum,
                              scale, p = *p] (std::stop_token)
                               {
                                 return film::match_white (asset, p, working,
                                                           rgb, scale);
                               },
                             ready.remote ());
                       };
                   });
  }
  void
  edit (const char *key, field_value v)
  {
    const auto *p = bound ? c.find<operation_values> (id) : nullptr;
    if (!p || showing)
      return;
    auto next = *p;
    next.fields.at (key) = std::move (v);
    send (std::move (next));
  }
  void
  control (GtkWidget *parent, const char *key)
  {
    if (std::string_view (key) == "upsampling")
      {
        std::vector<bauhaus::option> choices;
        for (const auto &m : current->methods)
          {
            const bool duplicate
                = std::ranges::count (current->methods, m.id,
                                      &film::method_source::id)
                  > 1;
            choices.emplace_back (
                int (choices.size ()),
                duplicate ? std::format ("{} ({:08x})", m.id, m.hash) : m.id);
          }
        append (parent, choice (key, _ ("spectral upsampling"), choices, 0));
        return;
      }
    const auto &fields = operation (params::name).fields;
    const auto &f = *std::ranges::find (fields, std::string_view (key),
                                        &field_spec::key);
    GtkWidget *w = nullptr;
    if (auto value = std::get_if<float> (&f.initial))
      {
        auto range = field_limits (f);
        auto p = present (c.find<params> (id));
        const auto &stock = current->index.negative (p);
        const auto *medium = current->index.paper (p);
        const std::string_view k = key;
        if (k == "couplers_diffusion_um")
          range.reset = stock.spread;
        if (k == "couplers_tail_um")
          range.reset = stock.tail;
        if (k == "couplers_tail_weight")
          range.reset = stock.weight;
        if (auto *dev = k == "development_min"         ? &stock
                        : k == "print_development_min" ? medium
                                                       : nullptr;
            dev && dev->times.size () > 1)
          {
            range.reset = dev->development ();
            range.soft_max = std::ranges::max (dev->times);
          }
        w = bauhaus::slider (
            _ (f.label), range, *value,
            [weak = weak_from_this (), key] (drag_phase phase, double value)
              {
                auto owner = weak.lock ();
                if (!owner || !owner->bound || !owner->c.find (owner->id))
                  return;
                if (phase == drag_phase::begin)
                  owner->drag = owner->c.actions.begin (owner->c.editor.id (),
                                                        owner->id);
                else if (phase == drag_phase::update)
                  {
                    if (owner->drag)
                      owner->edit (key, float (value));
                  }
                else
                  owner->finish (phase == drag_phase::cancel);
              });
        sliders.push_back (w);
        if (k == "output_luminance_boost" || k == "output_scale")
          {
            auto *picker = bauhaus::add_picker (w, _ ("pick a white point"));
            gtk_widget_set_sensitive (picker, bool (c.pick_area) && c.workers);
            body.push_back (gtk::connect (
                picker, "clicked", [this, picker, scale = k == "output_scale"]
                  { pick (picker, scale); }));
          }
      }
    else if (std::holds_alternative<bool> (f.initial))
      {
        w = gtk_check_button_new_with_label (_ (f.label));
        body.push_back (gtk::connect (
            w, "toggled", [this, key] (GtkCheckButton *toggle)
              { edit (key, bool (gtk_check_button_get_active (toggle))); }));
      }
    else
      {
        std::vector<bauhaus::option> choices;
        for (auto *name : f.choices)
          choices.emplace_back (int (choices.size ()), _ (name));
        w = bauhaus::chooser (_ (f.label), choices, 0,
                              [weak = weak_from_this (), key] (int v)
                                {
                                  if (auto s = weak.lock ())
                                    s->edit (key, int32_t (v));
                                });
      }
    if (f.tooltip)
      gtk_widget_set_tooltip_text (w, _ (f.tooltip));
    gtk::attach<field_address> (w, id, key);
    controls[key] = w;
    append (parent, w);
  }
  GtkWidget *
  choice (const char *key, const char *label,
          const std::vector<bauhaus::option> &options, int initial)
  {
    auto *w = bauhaus::chooser (
        label, options, initial,
        [weak = weak_from_this (), key] (int n)
          {
            auto s = weak.lock ();
            if (!s || !s->bound || !s->current)
              return;
            const auto &idx = s->current->index;
            const std::string_view k = key;
            if (k == "format" && n == custom)
              {
                gtk_widget_set_visible (s->controls.at ("film_format_mm"),
                                        true);
                return;
              }
            if (k == "upsampling")
              {
                const auto &method = s->current->methods.at (n);
                if (method.pinned != s->current->asset->id ())
                  {
                    s->start (false, method);
                    return;
                  }
              }
            s->modify (
                [&] (params &p)
                  {
                    if (k == "format")
                      p.film_format_mm = formats[n].edge;
                    else if (k == "upsampling")
                      p.upsampling = s->current->methods.at (n).id;
                    else
                      {
                        if (k == "film")
                          {
                            const auto &selected = idx.stocks.at (n);
                            const bool rebaseline
                                = selected.positive
                                  || idx.negative (p).positive;
                            p.film = selected.id;
                            p.development_min = selected.development ();
                            if (rebaseline && p.scan_film != selected.positive)
                              p.scan_black_correction = p.scan_white_correction
                                  = p.scan_film = selected.positive;
                            if (!p.paper.empty ())
                              return;
                          }
                        else
                          {
                            p.scan_film = n == -2;
                            p.paper = n < 0 ? "" : idx.stocks.at (n).id;
                          }
                        auto *print = idx.paper (p);
                        p.print_development_min = print && !p.scan_film
                                                      ? print->development ()
                                                      : 0;
                      }
                  });
          });
    const std::string_view field = key;
    if (field == "film")
      gtk_widget_set_tooltip_text (
          w, _ ("film emulsion (spektrafilm filming profile)"));
    if (field == "paper")
      gtk_widget_set_tooltip_text (
          w, _ ("print paper. \"none\" views the developed film "
                "directly\n\"auto\" uses the paper named in the film stock's "
                "profile"));
    if (field == "format")
      gtk_widget_set_tooltip_text (
          w, _ ("film format preset. sets the frame long edge slider below"));
    gtk::attach<field_address> (w, id, key);
    controls[key] = w;
    return w;
  }
  GtkWidget *
  tab (const char *title)
  {
    auto *content = box ();
    auto *label = gtk_label_new (title);
    gtk_widget_add_css_class (label, "caption");
    gtk_widget_set_tooltip_text (label, title);
    gtk_notebook_append_page (GTK_NOTEBOOK (book), content, label);
    g_object_set (gtk_notebook_get_page (GTK_NOTEBOOK (book), content),
                  "tab-expand", true, "tab-fill", true, nullptr);
    return content;
  }
  void
  section (GtkWidget *parent, const char *label, const std::string &pref,
           std::vector<const char *> keys)
  {
    auto *header = box (GTK_ORIENTATION_HORIZONTAL), *content = box ();
    auto *title = pref.empty () ? gtk_label_new (label)
                                : gtk_toggle_button_new_with_label (label);
    gtk_widget_set_hexpand (title, true);
    append (header, title);
    auto *reset = gtk_button_new_from_icon_name ("edit-undo-symbolic");
    gtk_widget_set_tooltip_text (reset, _ ("reset only this section"));
    gtk_widget_add_css_class (reset, "flat");
    append (header, reset);
    append (parent, header);
    append (parent, content);
    if (!pref.empty ())
      {
        const bool expand
            = c.preferences && c.preferences->text (group, pref) == "1";
        gtk_toggle_button_set_active (GTK_TOGGLE_BUTTON (title), expand);
        gtk_widget_set_visible (content, expand);
        body.push_back (gtk::connect (
            title, "toggled",
            [this, content, pref] (GtkToggleButton *b)
              {
                bool open = gtk_toggle_button_get_active (b);
                gtk_widget_set_visible (content, open);
                if (c.preferences)
                  c.preferences->set_text (group, pref, open ? "1" : "0");
              }));
      }
    for (auto key : keys)
      control (content, key);
    body.push_back (gtk::connect (
        reset, "clicked",
        [this, keys]
          {
            auto *now = c.find<operation_values> (id);
            if (!now)
              return;
            auto p = *now;
            auto defaults = dt::defaults (params::name);
            for (std::string_view k : keys)
              {
                if (k.ends_with ("_on"))
                  continue;
                auto key = std::string (k);
                auto v = defaults.fields.at (key);
                if (std::holds_alternative<float> (v))
                  v = float (
                      bauhaus::visible_limits (controls.at (key)).reset);
                p.fields.at (key) = v;
              }
            send (std::move (p));
          }));
  }
  void
  build (const params &p)
  {
    const auto &index = current->index;
    const auto *print = index.paper (p);
    emulsion = index.negative (p).id;
    paper = print ? print->id : "";
    const auto active
        = book ? gtk_notebook_get_current_page (GTK_NOTEBOOK (book)) : 0;
    clear ();
    if (quick)
      {
        control (main, "exposure_ev");
        return;
      }
    std::vector<bauhaus::option> films,
        papers{ { -1, print ? std::format ("{} ({})", _ ("auto"), print->name)
                            : _ ("auto") },
                { -2, _ ("none") } },
        sizes;
    for (size_t i = 0; i < index.stocks.size (); ++i)
      {
        const auto &stock = index.stocks[i];
        (stock.paper ? papers : films).emplace_back (int (i), stock.name);
      }
    for (auto f : formats)
      sizes.emplace_back (int (sizes.size ()), _ (f.label));
    sizes.emplace_back (custom, _ ("custom"));
    append (main, choice ("film", _ ("film stock"), films, films.front ().id));
    append (main, choice ("paper", _ ("print paper"), papers, -1));
    append (main, choice ("format", _ ("format"), sizes, 1));
    control (main, "film_format_mm");
    book = gtk_notebook_new ();
    gtk_widget_add_css_class (book, "selection-actions");
    append (main, book);
    page = tab (_ ("film"));
    section (page, _ ("exposure"), "", { "exposure_ev", "push_pull_stops" });
    section (page, _ ("chemistry"), "expand_film_chemistry",
             { "development_min", "film_gamma_factor",
               "film_gamma_factor_fast", "film_gamma_factor_slow",
               "film_developer_exhaustion" });
    section (page, _ ("DIR couplers"), "expand_film_dir_couplers",
             { "couplers_amount", "couplers_inhibition_same",
               "couplers_inhibition_inter", "couplers_diffusion_um",
               "couplers_tail_um", "couplers_tail_weight" });
    section (page, _ ("diffusion"), "expand_film_diffusion",
             { "diffusion_on", "diffusion_filter_family", "diffusion_strength",
               "diffusion_scale", "diffusion_warmth" });
    section (page, _ ("advanced"), "expand_film_advanced",
             { "upsampling", "adaptation_bandwidth", "adaptation_surface",
               "gamut_compress" });
    page = tab (_ ("print"));
    section (page, _ ("exposure"), "",
             { "print_exposure_ev", "print_auto_exposure", "print_contrast" });
    section (page, _ ("chemistry"), "expand_print_chemistry",
             { "print_development_min", "print_gamma_r", "print_gamma_g",
               "print_gamma_b" });
    section (page, _ ("filtration"), "expand_print_filtration",
             { "filter_m", "filter_y" });
    section (page, _ ("preflash"), "expand_print_preflash",
             { "preflash_exposure", "preflash_m_shift", "preflash_y_shift" });
    section (page, _ ("diffusion"), "expand_print_diffusion",
             { "print_diffusion_on", "print_diffusion_filter_family",
               "print_diffusion_strength", "print_diffusion_scale",
               "print_diffusion_warmth" });
    page = tab (_ ("grain"));
    control (page, "grain_on");
    section (page, _ ("emulsion"), "",
             { "grain_granularity", "grain_amount", "grain_uniformity",
               "grain_sublayer_scale", "grain_density_min" });
    section (page, _ ("texture"), "expand_grain_texture",
             { "grain_blur", "grain_dye_cloud", "grain_usm_sigma",
               "grain_usm_amount" });
    page = tab (_ ("halation"));
    control (page, "halation_on");
    section (page, _ ("scatter"), "", { "scatter_amount", "scatter_scale" });
    section (page, _ ("halation"), "",
             { "halation_amount", "halation_scale" });
    section (page, _ ("highlight boost"), "expand_halation_threshold",
             { "boost_ev", "boost_range", "protect_ev" });
    page = tab (_ ("scanner"));
    section (page, _ ("output"), "",
             { "output_luminance_boost", "output_scale" });
    section (page, _ ("sharpness"), "",
             { "scan_blur", "scan_usm_sigma", "scan_usm_amount" });
    section (page, _ ("glare"), "", { "glare_percent" });
    section (page, _ ("black and white point"), "expand_scan_bw",
             { "scan_black_correction", "scan_black_level",
               "scan_white_correction", "scan_white_level" });

    update = gtk_label_new (nullptr);
    check = gtk_button_new_with_label (_ ("check for data pack updates"));
    append (gtk_widget_get_parent (controls.at ("upsampling")), update);
    append (gtk_widget_get_parent (controls.at ("upsampling")), check);
    body.push_back (gtk::connect (check, "clicked", [this] { start (true); }));
    gtk_notebook_set_current_page (GTK_NOTEBOOK (book), active);
  }
  void
  refresh (const instance &item)
  {
    if (!bound)
      return;
    pending.reset ();
    auto p = item.params.as<params> ();
    if (p.pack != requested)
      {
        requested = p.pack;
        if (!current || !p.pack || current->asset->id () != p.pack)
          {
            bind = {};
            clear ();
            current.reset ();
            start (false);
            return;
          }
      }
    if (!current)
      return;
    if (item.enabled && !p.pack && !quick)
      {
        bind = gtk::idle (
            [this]
              {
                if (bound && current)
                  if (auto *now = c.find (id);
                      now && now->enabled && !now->params.as<params> ().pack)
                    send (now->params);
              });
      }
    showing = true;
    const auto &idx = current->index;
    const auto &selected = idx.negative (p);
    const auto *print = idx.paper (p);
    if (controls.empty ())
      build (p);
    else if (emulsion != selected.id || paper != (print ? print->id : ""))
      // GTK is still notifying the old stock selector
      rebuild = gtk::idle (
          [this]
            {
              if (bound && current)
                if (auto *now = c.find (id))
                  {
                    showing = true;
                    build (now->params.as<params> ());
                    showing = false;
                    refresh (*now);
                  }
            });
    gtk_widget_set_visible (main, true);
    for (auto &field : operation (params::name).fields)
      {
        auto it = controls.find (field.key);
        if (it == controls.end ())
          continue;
        auto *w = it->second;
        const auto &v = item.params.fields.at (field.key);
        if (auto *value = std::get_if<float> (&v))
          bauhaus::set_value (w, *value);
        else if (auto *flag = std::get_if<bool> (&v))
          gtk_check_button_set_active (GTK_CHECK_BUTTON (w), *flag);
        else if (auto *choice = std::get_if<int32_t> (&v))
          bauhaus::set_choice (w, *choice);
      }
    if (!quick)
      {
        bauhaus::set_choice (controls.at ("film"),
                             int (&selected - idx.stocks.data ()));
        bauhaus::set_choice (controls.at ("paper"),
                             p.scan_film ? -2
                             : !print || p.paper.empty ()
                                 ? -1
                                 : int (print - idx.stocks.data ()));
        bauhaus::set_choice (controls.at ("format"),
                             format (p.film_format_mm));
        gtk_widget_set_visible (controls.at ("film_format_mm"),
                                format (p.film_format_mm) == custom);
        const auto &method = idx.method (p);
        const auto it = std::ranges::find (current->methods, method.hash,
                                           &film::method_source::hash);
        bauhaus::set_choice (controls.at ("upsampling"),
                             int (it - current->methods.begin ()));
        const bool bw
            = p.scan_film ? selected.positive : print && !print->positive;
        for (const auto &[key, w] : controls)
          {
            bool enabled = true;
            if (key == "paper")
              enabled = !selected.positive;
            if (key == "adaptation_surface" || key == "adaptation_bandwidth")
              enabled = !method.reflectance;
            if (key == "development_min")
              enabled = selected.times.size () > 1;
            if (key.starts_with ("print_") || key.starts_with ("filter_")
                || key.starts_with ("preflash_") || key == "glare_percent")
              enabled = !p.scan_film;
            if (key == "print_development_min")
              enabled = enabled && print && print->times.size () > 1;
            if (key.starts_with ("print_diffusion_")
                && key != "print_diffusion_on")
              enabled = enabled && p.print_diffusion_on;
            if (key.starts_with ("diffusion_") && key != "diffusion_on")
              enabled = p.diffusion_on;
            if (key.starts_with ("grain_") && key != "grain_on")
              enabled = p.grain_on;
            if ((key.starts_with ("halation_") && key != "halation_on")
                || key.starts_with ("scatter_"))
              enabled = p.halation_on;
            if (key == "protect_ev" || key == "boost_range")
              enabled = p.boost_ev > 0;
            if (key.starts_with ("scan_black"))
              enabled = bw
                        && (key.ends_with ("correction")
                            || p.scan_black_correction);
            if (key.starts_with ("scan_white"))
              enabled = bw
                        && (key.ends_with ("correction")
                            || p.scan_white_correction);
            gtk_widget_set_sensitive (w, enabled);
          }
      }
    showing = false;
  }
  void
  start (bool fetch, std::optional<film::method_source> selection = {})
  {
    if (reading)
      {
        reading->cancel ();
        reading.reset ();
      }
    if (!bound || !c.workers || !c.own_asset || !c.find (id))
      {
        gtk_widget_set_sensitive (button, false);
        gtk_label_set_text (GTK_LABEL (notice),
                            _ ("no data pack installed -- the module's "
                               "controls appear once one is"));
        return;
      }
    switching = selection ? std::optional (c.editor.current ()) : std::nullopt;
    const auto key = selection ? selection->pinned : requested;
    auto file = key ? std::optional (c.asset (*key)) : std::nullopt;
    auto pref = [&] (const char *key, const char *value)
      {
        return c.preferences ? c.preferences->text (group, key, value)
                             : std::string (value);
      };
    std::filesystem::path path = std::filesystem::path (g_get_user_data_dir ())
                                 / "darktable" / "spektrafilm";
    gtk_widget_set_visible (notice, !current);
    gtk_widget_set_visible (button, !current);
    gtk_label_set_text (GTK_LABEL (notice), fetch ? _ ("fetching manifest")
                                                  : _ ("loading data pack"));
    gtk_widget_set_sensitive (button, false);
    if (check)
      gtk_widget_set_sensitive (check, false);
    reading = c.workers->submit (
        [file, path, fetch, selection, small = quick,
         repo = pref ("repository", "darktable-org/darktable-spektrafilm"),
         ref = pref ("ref", "main"), preferred = pref ("default_pack", ""),
         checking = current && !current->update] (std::stop_token stop)
          {
            loaded result;
            if (fetch)
              {
                auto get = [&] (const std::string &name)
                  { return film::download (repo, ref, name, stop); };
                auto release = film::available (get ("manifest.json"));
                if (checking)
                  result.update = std::move (release);
                else
                  result.asset = film::install (path, release, get);
              }
            else if (file)
              result.asset = file;
            else if (selection)
              result.asset
                  = film::pin (selection->directory, selection->published);
            else
              result.asset = film::installed (path, preferred);
            if (result.asset)
              {
                result.index = film::inspect (film::unpack (*result.asset));
                if (selection)
                  {
                    auto found = std::ranges::find (result.index.tables,
                                                    selection->hash,
                                                    &film::table::hash);
                    if (found == result.index.tables.end ())
                      throw std::invalid_argument (
                          "selected spectral table is no longer installed");
                    result.selection = selection;
                    result.selection->id = found->id;
                  }
                if (!small)
                  result.methods = film::installed_methods (path, preferred);
              }
            return result;
          },
        ready.remote ());
  }
  void
  combine (loaded &data, std::vector<film::method_source> others)
  {
    data.methods.clear ();
    for (const auto &method : data.index.tables)
      {
        film::method_source selected{
          method.id, method.hash, {}, false, data.asset->id ()
        };
        data.methods.push_back (selected);
        if (!std::ranges::contains (remembered, method.hash,
                                    &film::method_source::hash))
          remembered.push_back (selected);
      }
    for (const auto *more : { &remembered, &others })
      for (const auto &method : *more)
        if (!std::ranges::contains (data.methods, method.hash,
                                    &film::method_source::hash))
          data.methods.push_back (method);
  }
  void
  done ()
  {
    if (!bound || !c.find (id))
      return;
    try
      {
        if (auto m = take_finished (measuring))
          {
            if (pending && *pending == c.editor.current ())
              {
                auto value = m->get ();
                edit (pick_scale ? "output_scale" : "output_luminance_boost",
                      value);
              }
          }
        auto task = take_finished (reading);
        if (!task)
          return;
        gtk_widget_set_sensitive (button, true);
        if (check)
          gtk_widget_set_sensitive (check, true);
        auto result = task->get ();
        if (result.selection)
          {
            auto p = c.find<params> (id);
            if (!p || switching != c.editor.current ())
              return;
            c.own_asset (*result.asset);
            p->upsampling = result.selection->id;
            auto methods = std::move (result.methods);
            combine (result, std::move (methods));
            current = std::move (result);
            emulsion.clear ();
            send (*p);
            return;
          }
        if (current && check)
          {
            if (result.update && result.update->id != current->index.hash)
              {
                current->update = std::move (result.update);
                gtk_label_set_text (GTK_LABEL (update),
                                    _ ("a newer data pack is available"));
                gtk_button_set_label (GTK_BUTTON (check),
                                      _ ("download data pack"));
              }
            else
              {
                if (result.asset)
                  {
                    combine (*current, std::move (result.methods));
                    emulsion.clear ();
                    refresh (*c.find (id));
                  }
                gtk_label_set_text (
                    GTK_LABEL (update),
                    result.asset
                        ? _ ("data pack installed")
                        : _ ("the installed data packs are up to date"));
                gtk_button_set_label (GTK_BUTTON (check),
                                      _ ("check for data pack updates"));
                current->update.reset ();
              }
            return;
          }
        if (!result.asset)
          {
            gtk_label_set_text (GTK_LABEL (notice),
                                _ ("no data pack installed -- the module's "
                                   "controls appear once one is"));
            return;
          }
        c.own_asset (*result.asset);
        auto methods = std::move (result.methods);
        combine (result, std::move (methods));
        current = std::move (result);
        gtk_widget_set_visible (button, false);
        gtk_widget_set_visible (notice, false);
        refresh (*c.find (id));
      }
    catch (const std::exception &e)
      {
        if (current)
          refresh (*c.find (id));
        gtk_label_set_text (GTK_LABEL (update ? update : notice), e.what ());
      }
  }
};
panel_content
make_panel (const panel_context &c, instance_id id, bool quick)
{
  auto s = std::make_shared<panel> (c, id, quick);
  s->requested = present (c.find<params> (id)).pack;
  gtk_label_set_wrap (GTK_LABEL (s->notice), true);
  gtk_label_set_xalign (GTK_LABEL (s->notice), 0);
  append (s->root, s->notice);
  gtk_widget_set_tooltip_text (
      s->button, _ ("fetch the matching spectral data pack over the network"));
  append (s->root, s->button);
  append (s->root, s->main);
  s->links.push_back (gtk::connect (s->button, "clicked",
                                    [p = s.get ()] { p->start (true); }));
  s->start (false);
  return { s->root, [s] { s->unbind (); },
           [s] (const instance &item) { s->refresh (item); }, s->button,
           [s]
             {
               if (s->book)
                 gtk_notebook_set_current_page (GTK_NOTEBOOK (s->book), 0);
             } };
}
}
panel_content
spektrafilm_panel (const panel_context &c, instance_id id)
{
  return make_panel (c, id, false);
}
panel_content
spektrafilm_quick (const panel_context &c, instance_id id)
{
  return make_panel (c, id, true);
}
}
