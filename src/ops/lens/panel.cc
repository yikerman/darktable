/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ops/lens/calibration.h"
#include "ui/gtk_ffi.hpp"
#include "ui/gui/guides.hpp"
#include "ui/gui/settings.hpp"
#include "ui/panels/operation_gui.hpp"
#include <charconv>
#include <format>
#include <glib/gi18n.h>
#include <numbers>
#include <utility>

namespace dt::ops
{
namespace
{
const setting<bool> vignette{ "plugins/darkroom/lens", "expand_vignette",
                              N_ ("manual vignette correction") };
const setting<bool> fine{ "plugins/darkroom/lens", "expand_fine_tune",
                          N_ ("fine-tuning") };

void
_menu (GtkWidget *button, const auto &matches, auto accept)
{
  std::map<std::string, std::vector<menu_action>> makers;
  for (const auto &match : matches)
    makers[match.maker].push_back (
        { match.label, [match, accept] { accept (match); } });
  std::vector<menu_action> actions;
  for (auto &[maker, models] : makers)
    actions.push_back ({ maker, [button, list = std::move (models)] () mutable
                           { popup_menu (button, std::move (list)); } });
  if (!actions.empty ())
    popup_menu (button, std::move (actions));
}

struct panel
{
  panel_context c;
  instance_id id;
  panel_content fields;
  input_facts empty{};
  const input_facts &facts = c.original ? c.original->facts : empty;
  pixel_rect bounds
      = facts.active.width ? facts.active : pixel_rect{ 0, 0, 1, 1 };
  gtk::connections links{};
  GtkWidget *method{}, *status{}, *warning{}, *corrections{}, *projection{},
      *override{}, *body{}, *metadata{}, *camera{}, *lens{}, *show{},
      *guides{};
  std::array<GtkWidget *, 3> properties{}, units{};
  std::vector<GtkWidget *> buttons{};
  std::optional<lens_match> match{};
  std::shared_ptr<canvas_claim> claim{};
  std::optional<gesture> drag{};
  guide_kind guide = guide_kind::thirds;
  bool attached = true, ending = false;

  panel (const panel_context &context, instance_id instance)
      : c (context), id (instance), fields (field_panel (c, id))
  {
  }

  GtkWidget *
  field (const char *key) const
  {
    return field_control (fields, key);
  }

  void
  change (auto update, bool resolve = true) const
  {
    if (!attached)
      return;
    auto saved = c.find<lens_settings> (id);
    if (!saved)
      return;
    auto p = resolve ? resolve_lens (*saved, facts, bounds) : *saved;
    if (update (p))
      c.actions.send (c.editor.id (), replace_settings{ id, p });
  }

  void
  adjust_scale (drag_phase phase, double v)
  {
    const auto session = c.editor.id ();
    if (phase == drag_phase::begin)
      drag = c.actions.begin (session, id);
    else if (phase == drag_phase::update)
      {
        const auto now = c.find<lens_settings> (id);
        if (!drag || !now)
          return;
        // freeze the detected lens before setting an explicit unit scale
        auto p = resolve_lens (*now, facts, bounds);
        p.scale = v;
        c.actions.send (session, replace_settings{ id, p, drag });
      }
    else if (const auto end = std::exchange (drag, {}))
      c.actions.send (session, end_drag{ *end, phase == drag_phase::cancel });
  }

  void
  search (GtkWidget *button, bool cameras, bool automatic) const
  {
    const auto saved = c.find<lens_settings> (id);
    if (!saved)
      return;
    const auto initial
        = resolve_lens ({ .method = lens_method::lensfun }, facts, bounds);
    if (cameras)
      _menu (button, lens_cameras (automatic ? initial.camera.model : ""),
             [this] (const camera_match &m)
               {
                 change (
                     [&] (auto &p)
                       {
                         p.camera = m.id;
                         return true;
                       });
               });
    else
      _menu (button,
             lens_models (resolve_lens (*saved, facts, bounds).camera,
                          automatic ? initial.lens : ""),
             [this] (const lens_match &m)
               {
                 change ([&] (auto &p) { return select_lens (p, m, bounds); });
               });
  }

  GtkWidget *
  selector (bool cameras)
  {
    auto *row = gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 2);
    auto *button = gtk_button_new_with_label ("");
    auto *label = GTK_LABEL (gtk_button_get_child (GTK_BUTTON (button)));
    gtk_label_set_ellipsize (label, PANGO_ELLIPSIZE_MIDDLE);
    gtk_widget_set_hexpand (button, true);
    gtk_accessible_update_property (
        GTK_ACCESSIBLE (button), GTK_ACCESSIBLE_PROPERTY_LABEL,
        cameras ? _ ("camera model") : _ ("lens model"), -1);
    gtk::attach<field_address> (button, id, cameras ? "camera" : "lens");
    auto *find = gtk_button_new_from_icon_name ("pan-down-symbolic");
    gtk_widget_set_tooltip_text (find, cameras ? _ ("find camera")
                                               : _ ("find lens"));
    for (auto *b : { button, find })
      {
        buttons.push_back (b);
        gtk_box_append (GTK_BOX (row), b);
        links.push_back (gtk::connect (
            b, "clicked", [this, b, cameras, automatic = b == find]
              { search (b, cameras, automatic); }));
      }
    gtk_box_append (GTK_BOX (body), row);
    return button;
  }

  void
  options (GtkWidget *button, int i, float lens_settings::*member)
  {
    std::vector<float> values;
    if (i == 0)
      values = { 4.5, 8,   10,  12,  14,  15,   16,   17,   18,   20,
                 24,  28,  30,  31,  35,  38,   40,   43,   45,   50,
                 55,  60,  70,  75,  77,  80,   85,   90,   100,  105,
                 110, 120, 135, 150, 200, 210,  240,  250,  300,  400,
                 500, 600, 700, 800, 840, 1000, 1120, 1200, 1600, 2000 };
    else if (i == 1)
      values = { .7,  .8, .9,  1,  1.1, 1.2, 1.4, 1.8, 2,  2.2, 2.5, 2.8, 3.2,
                 3.4, 4,  4.5, 5,  5.6, 6.3, 7.1, 8,   9,  10,  11,  13,  14,
                 16,  18, 20,  22, 25,  29,  32,  38,  45, 50,  54,  64,  90 };
    else
      {
        for (float d = .25f; d < 1000; d *= std::numbers::sqrt2_v<float>)
          values.push_back (d);
        values.push_back (1000);
      }
    if (match && i != 2)
      {
        const auto minimum = i ? match->min_aperture : match->min_focal;
        std::erase_if (values,
                       [&] (float v)
                         {
                           return v <= minimum
                                  || (!i && match->max_focal
                                      && v > match->max_focal);
                         });
        if (minimum > 0)
          values.insert (values.begin (), minimum);
      }
    std::vector<menu_action> actions;
    for (float v : values)
      actions.push_back ({ std::format ("{:.3g}", v), [this, member, v]
                             {
                               change (
                                   [&] (auto &p)
                                     {
                                       p.*member = v;
                                       return true;
                                     });
                             } });
    popup_menu (button, std::move (actions));
  }

  void
  property (GtkWidget *row, int i, const char *key, const char *hint,
            float lens_settings::*member)
  {
    units[i] = gtk_label_new (i == 0 ? _ ("mm") : i == 1 ? _ ("f/") : _ ("d"));
    gtk_box_append (GTK_BOX (row), units[i]);
    auto *entry = properties[i] = gtk_entry_new ();
    gtk_editable_set_width_chars (GTK_EDITABLE (entry), 2);
    gtk_widget_set_hexpand (entry, true);
    gtk_widget_set_tooltip_text (entry, hint);
    gtk_entry_set_placeholder_text (GTK_ENTRY (entry), hint);
    gtk_accessible_update_property (GTK_ACCESSIBLE (entry),
                                    GTK_ACCESSIBLE_PROPERTY_LABEL, hint, -1);
    gtk::attach<field_address> (entry, id, key);
    gtk_entry_set_icon_from_icon_name (
        GTK_ENTRY (entry), GTK_ENTRY_ICON_SECONDARY, "pan-down-symbolic");
    buttons.push_back (entry);
    links.push_back (gtk::connect (entry, "icon-press",
                                   [this, entry, i, member]
                                     { options (entry, i, member); }));
    links.push_back (gtk::connect (
        entry, "activate",
        [this, entry, member]
          {
            const std::string_view text
                = gtk_editable_get_text (GTK_EDITABLE (entry));
            float v = 0;
            const auto end = text.data () + text.size ();
            const auto result = std::from_chars (text.data (), end, v);
            if (result.ec == std::errc{} && result.ptr == end)
              change (
                  [&] (auto &p)
                    {
                      p.*member = v;
                      return valid_operation (p);
                    });
            if (const auto *item = c.find (id))
              refresh (*item);
          }));
    gtk_box_append (GTK_BOX (row), entry);
  }

  void
  move (GtkWidget *parent, const char *key)
  {
    auto *w = field (key);
    auto keep = gtk::hold (w);
    gtk_box_remove (GTK_BOX (fields.widget), w);
    gtk_box_append (GTK_BOX (parent), w);
  }

  GtkWidget *
  section (const setting<bool> &pref, std::initializer_list<const char *> keys)
  {
    auto *expander = gtk_expander_new (_ (pref.label));
    auto *box = gtk_box_new (GTK_ORIENTATION_VERTICAL, 4);
    gtk_expander_set_child (GTK_EXPANDER (expander), box);
    for (auto key : keys)
      move (box, key);
    gtk_box_append (GTK_BOX (fields.widget), expander);
    if (c.preferences)
      {
        gtk_expander_set_expanded (GTK_EXPANDER (expander),
                                   c.preferences->get (pref));
        links.push_back (gtk::connect (
            expander, "notify::expanded",
            [this, expander, &pref]
              {
                c.preferences->set (pref, bool (gtk_expander_get_expanded (
                                              GTK_EXPANDER (expander))));
              }));
      }
    return expander;
  }

  void
  end_tool ()
  {
    // turning the two switches off must not take the canvas back
    ending = true;
    claim.reset ();
    gtk_check_button_set_active (GTK_CHECK_BUTTON (guides), false);
    gtk_toggle_button_set_active (GTK_TOGGLE_BUTTON (show), false);
    ending = false;
  }

  void
  preview ()
  {
    if (ending || !c.take_canvas || !c.find (id))
      return;
    const bool mask = gtk_toggle_button_get_active (GTK_TOGGLE_BUTTON (show));
    const bool grid = gtk_check_button_get_active (GTK_CHECK_BUTTON (guides));
    claim.reset ();
    if (!mask && !grid)
      return;
    claim = c.take_canvas (
        { .overlay =
              [this, grid] (GtkSnapshot *snapshot, const canvas_frame &frame)
            {
              if (!grid)
                return;
              const auto &b = frame.map.bounds;
              const auto corner = frame.map.forward ({ b.x - .5, b.y - .5 });
              const double w = b.width * frame.map.scale,
                           h = b.height * frame.map.scale;
              const auto rect = GRAPHENE_RECT_INIT (
                  float (corner.x), float (corner.y), float (w), float (h));
              auto *cr = gtk_snapshot_append_cairo (snapshot, &rect);
              draw_guides (cr, { guide }, corner.x, corner.y, w, h);
              cairo_destroy (cr);
            },
          .view =
              [this, mask] (render_options &options)
            {
              const auto *item = c.find (id);
              if (mask && item && item->enabled)
                {
                  options.view
                      = view_of<lens_settings> (id, lens_view{ true });
                  options.through = id;
                }
            },
          .ended = [this] { end_tool (); } });
    if (claim)
      claim->render ();
  }

  void
  refresh (const instance &item)
  {
    if (!attached)
      return;
    fields.refresh (item);
    const operation_frame frame{ tag<space::input> (bounds), 1, &facts };
    const lens_calibration cal (item.params.as<lens_settings> (), frame);
    const auto &p = cal.settings;
    const bool lf = p.method == lens_method::lensfun;
    const bool md = p.method == lens_method::metadata;
    const bool color = facts.kind () != input_kind::monochrome;
    bauhaus::set_choice (method, int (p.method));
    bauhaus::set_choice (corrections, p.modify_flags);
    gtk_widget_set_visible (corrections, lf || md);
    gtk_widget_set_visible (status, lf || md);
    const auto &names = slider_spec ("lens", "modify_flags").choices;
    const auto message
        = std::string (_ ("corrections done: ")) + _ (names.at (cal.applied));
    gtk_label_set_text (GTK_LABEL (status), message.c_str ());
    gtk_widget_set_tooltip_text (status, message.c_str ());
    gtk_widget_set_visible (body, lf);
    gtk_widget_set_visible (metadata, md);
    gtk_widget_set_visible (override, color);
    gtk_check_button_set_active (GTK_CHECK_BUTTON (override), p.tca_override);
    for (auto key : { "tca_r", "tca_b" })
      gtk_widget_set_visible (field (key), color && p.tca_override);
    const auto *dng = std::get_if<dng_lens> (&facts.correction);
    gtk_widget_set_visible (field ("cor_dist_ft"),
                            !dng || !dng->warp.empty ());
    gtk_widget_set_visible (field ("cor_vig_ft"),
                            !dng || dng->vignette.has_value ());
    for (auto key : { "cor_ca_r_ft", "cor_ca_b_ft" })
      gtk_widget_set_visible (field (key), !dng);
    gtk_widget_set_visible (warning, false);
    if (!lf)
      return;
    bauhaus::set_choice (projection, int (p.target_geom));
    bauhaus::set_value (field ("scale"), p.scale);
    auto cameras = p.camera.model.empty () ? std::vector<camera_match>{}
                                           : lens_cameras (p.camera.model);
    std::erase_if (cameras,
                   [&] (const camera_match &m) { return m.id != p.camera; });
    auto lenses = p.lens.empty () ? std::vector<lens_match>{}
                                  : lens_models (p.camera, p.lens);
    std::erase_if (lenses, [&] (const lens_match &m)
                     { return m.model != p.lens || m.maker != p.lens_maker; });
    match = lenses.empty () ? std::nullopt : std::optional (lenses.front ());
    const auto camera_name
        = cameras.empty ()
              ? (p.camera.maker.empty ()
                     ? p.camera.model
                     : p.camera.maker + ", " + p.camera.model)
              : cameras.front ().maker + ", " + cameras.front ().label;
    const auto lens_name = match ? match->maker + ", " + match->label : p.lens;
    gtk_label_set_text (GTK_LABEL (gtk_button_get_child (GTK_BUTTON (camera))),
                        camera_name.c_str ());
    gtk_label_set_text (GTK_LABEL (gtk_button_get_child (GTK_BUTTON (lens))),
                        lens_name.c_str ());
    const auto camera_details
        = cameras.empty ()
              ? std::string{}
              : std::vformat (
                    _ ("maker: {}\nmodel: {}\nmount: {}\ncrop factor: {:.1f}"),
                    std::make_format_args (
                        cameras.front ().maker, cameras.front ().label,
                        cameras.front ().mount, cameras.front ().crop));
    std::string lens_details;
    if (match)
      {
        const auto range = [] (float lo, float hi)
          {
            return hi > lo ? std::format ("{}-{}", lo, hi)
                           : std::format ("{}", lo);
          };
        const auto focal = range (match->min_focal, match->max_focal);
        const auto aperture = range (match->min_aperture, match->max_aperture);
        lens_details = std::vformat (
            _ ("maker: {}\nmodel: {}\nfocal range: {}mm\naperture: {}"),
            std::make_format_args (match->maker, match->label, focal,
                                   aperture));
      }
    gtk_widget_set_tooltip_text (
        camera, cameras.empty ()
                    ? (p.camera.model.empty ()
                           ? _ ("no camera information found\nclick to "
                                "pick one manually")
                           : _ ("this camera is not in the Lensfun "
                                "database\nclick to pick one manually"))
                    : camera_details.c_str ());
    gtk_widget_set_tooltip_text (
        lens, match ? lens_details.c_str ()
                    : _ ("no matching lens in the Lensfun database\nclick to "
                         "pick one from the full list"));
    const bool shading = facts.shading_compensation
                         && p.inverse == lens_mode::correct
                         && (cal.applied & 2);
    gtk_label_set_text (GTK_LABEL (warning),
                        shading ? _ ("vignetting may be overcorrected")
                                : _ ("camera/lens not found"));
    gtk_widget_set_tooltip_text (
        warning, shading ? _ ("the camera's shading compensation already "
                              "corrected vignetting in the raw data")
                         : _ ("pick a camera or lens from the buttons below"));
    gtk_widget_set_visible (warning, item.enabled && (!match || shading));
    int i = 0;
    for (float value : { p.focal, p.aperture, p.distance })
      {
        gtk_widget_set_visible (units[i], match.has_value ());
        auto *entry = properties[i++];
        if (!gtk_widget_has_focus (entry))
          gtk_editable_set_text (GTK_EDITABLE (entry),
                                 match || (value != 1000 && value != 0)
                                     ? std::format ("{:.4g}", value).c_str ()
                                     : "");
      }
  }

  void
  build (const std::shared_ptr<panel> &self)
  {
    auto *box = GTK_BOX (fields.widget);
    std::vector<bauhaus::option> methods;
    if (!std::holds_alternative<std::monostate> (facts.correction))
      methods.push_back ({ 1, _ ("embedded metadata") });
    methods.push_back ({ 2, _ ("Lensfun database") });
    methods.push_back ({ 3, _ ("only manual vignette") });
    method = bauhaus::chooser (
        _ ("correction method"), methods, methods.front ().id,
        [weak = std::weak_ptr (self)] (int v)
          {
            if (auto s = weak.lock ())
              s->change (
                  [&] (auto &p)
                    {
                      p.method = lens_method (v);
                      return true;
                    },
                  false);
          },
        methods.front ().id);
    gtk::attach<field_address> (method, id, "method");
    gtk_box_prepend (box, method);
    const auto &flags = slider_spec ("lens", "modify_flags");
    std::vector<bauhaus::option> kinds;
    for (int bits : { 0, 7, 5, 6, 3, 4, 1, 2 })
      kinds.push_back ({ bits, _ (flags.choices.at (bits)) });
    corrections = bauhaus::chooser (
        _ (flags.label), kinds, 7,
        [weak = std::weak_ptr (self)] (int bits)
          {
            if (auto s = weak.lock ())
              s->change (
                  [&] (auto &p)
                    {
                      p.modify_flags = bits;
                      return true;
                    });
          },
        7);
    gtk::attach<field_address> (corrections, id, "modify_flags");
    gtk_widget_set_tooltip_text (corrections, _ (flags.tooltip));
    gtk_box_insert_child_after (box, corrections, method);
    status = gtk_label_new ("");
    gtk_label_set_xalign (GTK_LABEL (status), 0);
    gtk_label_set_ellipsize (GTK_LABEL (status), PANGO_ELLIPSIZE_END);
    gtk_box_insert_child_after (box, status, corrections);
    warning = gtk_label_new ("");
    gtk_widget_add_css_class (warning, "warning");
    gtk_label_set_wrap (GTK_LABEL (warning), true);
    gtk_box_prepend (box, warning);
    body = gtk_box_new (GTK_ORIENTATION_VERTICAL, 3);
    gtk_box_insert_child_after (box, body, status);
    camera = selector (true);
    lens = selector (false);
    auto *row = gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 3);
    gtk_box_append (GTK_BOX (body), row);
    property (row, 0, "focal", _ ("focal length (mm)"), &lens_settings::focal);
    property (row, 1, "aperture", _ ("f-number (aperture)"),
              &lens_settings::aperture);
    property (row, 2, "distance", _ ("distance to subject"),
              &lens_settings::distance);
    const auto &geometry = slider_spec ("lens", "target_geom");
    std::vector<bauhaus::option> targets;
    for (const auto *name : geometry.choices)
      targets.push_back ({ int (targets.size ()), _ (name) });
    projection = bauhaus::chooser (
        _ (geometry.label), targets, 0,
        [weak = std::weak_ptr (self)] (int v)
          {
            if (auto s = weak.lock ())
              s->change (
                  [&] (auto &p)
                    {
                      p.target_geom = lens_target (v);
                      return true;
                    });
          },
        0);
    gtk::attach<field_address> (projection, id, "target_geom");
    gtk_box_append (GTK_BOX (body), projection);
    for (auto key : { "scale", "inverse" })
      move (body, key);
    bauhaus::set_change (field ("scale"), [this] (drag_phase phase, double v)
                           { adjust_scale (phase, v); });
    override = gtk_check_button_new_with_label (_ ("TCA override"));
    gtk::attach<field_address> (override, id, "tca_override");
    gtk_box_append (GTK_BOX (body), override);
    links.push_back (gtk::connect (override, "toggled",
                                   [this]
                                     {
                                       const bool active
                                           = gtk_check_button_get_active (
                                               GTK_CHECK_BUTTON (override));
                                       change (
                                           [&] (auto &p)
                                             {
                                               if (p.tca_override == active)
                                                 return false;
                                               p.tca_override = active;
                                               return true;
                                             });
                                     }));
    for (auto key : { "tca_r", "tca_b" })
      move (body, key);
    metadata = section (fine, { "cor_dist_ft", "cor_vig_ft", "cor_ca_r_ft",
                                "cor_ca_b_ft", "scale_md" });
    section (vignette, { "v_strength", "v_radius", "v_steepness" });
    for (bool md : { false, true })
      {
        auto *button = gtk_button_new_from_icon_name ("view-refresh-symbolic");
        gtk_widget_set_tooltip_text (
            button, _ ("automatic scale to available image size"));
        gtk_widget_add_css_class (button, "flat");
        gtk_box_append (GTK_BOX (field (md ? "scale_md" : "scale")), button);
        links.push_back (gtk::connect (button, "clicked",
                                       [this, md]
                                         {
                                           change (
                                               [&] (auto &p)
                                                 {
                                                   if (md)
                                                     p.scale_md = 1;
                                                   else
                                                     p.scale = lens_autoscale (
                                                         p, bounds);
                                                   return true;
                                                 });
                                         }));
      }
    show = gtk_toggle_button_new ();
    gtk_button_set_icon_name (GTK_BUTTON (show), "view-reveal-symbolic");
    gtk_widget_set_tooltip_text (
        show, _ ("show applied optical vignette correction mask"));
    gtk_box_append (GTK_BOX (field ("v_strength")), show);
    links.push_back (gtk::connect (show, "toggled", [this] { preview (); }));
    auto *tools = gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 2);
    guides = gtk_check_button_new_with_label (_ ("show guides"));
    gtk_widget_set_hexpand (guides, true);
    gtk_box_append (GTK_BOX (tools), guides);
    links.push_back (gtk::connect (guides, "toggled", [this] { preview (); }));
    auto *kind = gtk_button_new_from_icon_name ("view-grid-symbolic");
    buttons.push_back (kind);
    links.push_back (gtk::connect (
        kind, "clicked",
        [this, kind]
          {
            std::vector<menu_action> actions;
            for (auto name : guide_names ())
              actions.push_back ({ _ (name), [this, index = actions.size ()]
                                     {
                                       guide = guide_kind (index);
                                       if (claim)
                                         claim->redraw ();
                                     } });
            popup_menu (kind, std::move (actions));
          }));
    gtk_box_append (GTK_BOX (tools), kind);
    gtk_box_append (box, tools);
    gtk_widget_set_sensitive (tools, bool (c.take_canvas));
    gtk_widget_set_sensitive (show, bool (c.take_canvas));
    refresh (present (c.find (id)));
  }

  void
  unbind ()
  {
    attached = false;
    claim.reset ();
    links.clear ();
    for (auto *button : buttons)
      cancel_dialog (button);
    fields.unbind ();
    if (drag)
      adjust_scale (drag_phase::cancel, 0);
  }
};
}

panel_content
lens_panel (const panel_context &c, instance_id id)
{
  auto state = std::make_shared<panel> (c, id);
  state->build (state);
  return { state->fields.widget, [state] { state->unbind (); },
           [state] (const instance &item) { state->refresh (item); },
           state->method, [state] { state->end_tool (); } };
}
}
