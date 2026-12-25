/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ui/masks/editor.hpp"
#include "ui/masks/outline.hpp"

#include <algorithm>
#include <cmath>
#include <glib/gi18n.h>
#include <utility>

namespace dt
{
namespace
{
void
_options (GtkDropDown *widget, const std::vector<std::string> &items,
          guint selected)
{
  auto *prior = gtk_drop_down_get_model (widget);
  if (prior && g_list_model_get_n_items (prior) == items.size ())
    {
      bool equal = true;
      for (std::size_t i = 0; i < items.size (); ++i)
        equal &= items[i]
                 == gtk_string_list_get_string (GTK_STRING_LIST (prior), i);
      if (equal)
        {
          gtk_drop_down_set_selected (widget, selected);
          return;
        }
    }
  auto *list = gtk_string_list_new (nullptr);
  for (const auto &item : items)
    gtk_string_list_append (list, item.c_str ());
  gtk_drop_down_set_model (widget, G_LIST_MODEL (list));
  g_object_unref (list);
  gtk_drop_down_set_selected (widget, selected);
}

template <typename T>
guint
_index (const std::vector<T> &values, const std::optional<T> &current)
{
  if (current)
    {
      const auto found = std::ranges::find (values, *current);
      if (found != values.end ())
        return found - values.begin ();
    }
  return values.empty () ? GTK_INVALID_LIST_POSITION : values.size () - 1;
}

float
_value (GtkSpinButton *s)
{
  return gtk_spin_button_get_value (s);
}

GtkBox *
_section (GtkBox *parent, const char *name)
{
  auto *expander = gtk_expander_new (name);
  auto *contents = gtk_box_new (GTK_ORIENTATION_VERTICAL, 3);
  gtk_expander_set_child (GTK_EXPANDER (expander), contents);
  gtk_box_append (parent, expander);
  return GTK_BOX (contents);
}

GtkWidget *
_row (GtkBox *box, const char *label, GtkWidget *control)
{
  auto *row = gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 5);
  auto *title = gtk_label_new (label);
  gtk_label_set_xalign (GTK_LABEL (title), 0);
  gtk_widget_set_hexpand (title, true);
  gtk_label_set_ellipsize (GTK_LABEL (title), PANGO_ELLIPSIZE_END);
  gtk_box_append (GTK_BOX (row), title);
  gtk_box_append (GTK_BOX (row), control);
  gtk_box_append (box, row);
  gtk_accessible_update_property (GTK_ACCESSIBLE (control),
                                  GTK_ACCESSIBLE_PROPERTY_LABEL, label, -1);
  return control;
}

GtkDropDown *
_choice (GtkBox *box, const char *label,
         std::initializer_list<const char *> items = {})
{
  auto *select = gtk_drop_down_new (nullptr, nullptr);
  if (items.size ())
    _options (GTK_DROP_DOWN (select), { items.begin (), items.end () }, 0);
  return GTK_DROP_DOWN (_row (box, label, select));
}

GtkSpinButton *
_number (GtkBox *box, const char *label, double low, double high, double step,
         double value)
{
  auto *entry = gtk_spin_button_new_with_range (low, high, step);
  gtk_editable_set_width_chars (GTK_EDITABLE (entry), 6);
  gtk_spin_button_set_value (GTK_SPIN_BUTTON (entry), value);
  return GTK_SPIN_BUTTON (_row (box, label, entry));
}

GtkCheckButton *
_check (GtkBox *box, const char *label)
{
  auto *widget = gtk_check_button_new_with_label (label);
  gtk_box_append (box, widget);
  return GTK_CHECK_BUTTON (widget);
}

void
_disconnect (GtkWidget *w, gpointer data)
{
  g_signal_handlers_disconnect_by_data (w, data);
  for (auto *child = gtk_widget_get_first_child (w); child;
       child = gtk_widget_get_next_sibling (child))
    _disconnect (child, data);
}
}

mask_editor::mask_editor (GtkBox *page, GtkWidget *canvas,
                          std::shared_ptr<bound_image> image,
                          edit_events &events)
    : image (std::move (image)), canvas (GTK_WIDGET (g_object_ref (canvas))),
      root (GTK_BOX (gtk_box_new (GTK_ORIENTATION_VERTICAL, 5)))
{
  g_object_ref_sink (root);
  gtk_box_prepend (page, GTK_WIDGET (root));
  const auto button
      = [this] (GtkBox *parent, const char *label, GCallback click)
    {
      auto *b = gtk_button_new_with_label (label);
      gtk_box_append (parent, b);
      g_signal_connect (b, "clicked", click, this);
    };
  target = _choice (root, _ ("operation"));
  tools = _choice (root, _ ("tool"),
                   { _ ("pan"), _ ("brush"), _ ("circle"), _ ("ellipse"),
                     _ ("gradient"), _ ("path"), _ ("move shape") });
  gtk_widget_set_name (GTK_WIDGET (tools), "mask-tool");
  operation = _choice (root, _ ("combine"),
                       { _ ("replace"), _ ("maximum"), _ ("minimum"),
                         _ ("difference"), _ ("sum"), _ ("exclusion"),
                         _ ("product"), _ ("screen") });
  auto *brush = _section (root, _ ("brush and border"));
  radius = _number (brush, _ ("radius (%)"), .05, 100, .05, 5);
  hardness = _number (brush, _ ("hardness (%)"), 0, 100, 1, 75);
  density = _number (brush, _ ("density (%)"), 0, 100, 1, 100);
  pressure = _choice (
      brush, _ ("pen pressure"),
      { _ ("radius"), _ ("density"), _ ("hardness"), _ ("ignore") });

  auto *blend = _section (root, _ ("blending"));
  space = _choice (blend, _ ("space"),
                   { _ ("scene RGB"), _ ("display RGB"), _ ("Lab") });
  mode = _choice (blend, _ ("blend mode"));
  reverse = _check (blend, _ ("reverse"));
  mix = _number (blend, _ ("opacity (%)"), 0, 100, .1, 100);
  gain = _number (blend, _ ("gain (EV)"), -18, 18, .1, 0);
  button (blend, _ ("apply blending"),
          G_CALLBACK (
              +[] (GtkButton *, mask_editor *s)
                {
                  auto id = s->selected ();
                  const auto n = gtk_drop_down_get_selected (s->mode);
                  if (!id || n >= s->modes.size ())
                    return;
                  auto flags = s->modes[n];
                  if (gtk_check_button_get_active (s->reverse))
                    flags = dt_develop_blend_mode_t (
                        unsigned (flags) | unsigned (DEVELOP_BLEND_REVERSE));
                  s->send (set_blend{
                      *id, _value (s->mix) / 100, flags,
                      blend_space (gtk_drop_down_get_selected (s->space)),
                      _value (s->gain) });
                }));

  forms = _choice (root, _ ("mask"));
  auto *link = GTK_BOX (gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 4));
  gtk_box_append (root, GTK_WIDGET (link));
  button (link, _ ("use mask"),
          G_CALLBACK (+[] (GtkButton *, mask_editor *s)
                        {
                          const auto target = s->selected ();
                          const auto id = s->form ();
                          if (target && id && s->last_id < INT64_MAX)
                            s->send (s->compose (*target, *id,
                                                 mask_id{ ++s->last_id }, {}));
                        }));
  button (link, _ ("detach"),
          G_CALLBACK (+[] (GtkButton *, mask_editor *s)
                        {
                          if (auto target = s->selected ())
                            s->send (set_masks{ *target, {} });
                        }));
  button (link, _ ("delete"),
          G_CALLBACK (+[] (GtkButton *, mask_editor *s)
                        {
                          const auto target = s->selected ();
                          const auto id = s->form ();
                          const auto *entry
                              = target ? s->item (*target) : nullptr;
                          if (!entry || !id)
                            return;
                          auto coverage = entry->coverage;
                          if (coverage == id)
                            coverage.reset ();
                          s->send (set_masks{ *target, coverage, {}, id });
                        }));

  auto *params = _section (root, _ ("parametric mask"));
  source = _choice (params, _ ("sample"), { _ ("input"), _ ("candidate") });
  channel = _choice (params, _ ("channel"),
                     { _ ("gray"), _ ("red"), _ ("green"), _ ("blue"),
                       _ ("hue"), _ ("saturation"), _ ("lightness"), "Jz",
                       "Cz", "hz", "L*", "a*", "b*", "C*", "h" });
  const char *limit_names[]{ _ ("start"), _ ("fully in"), _ ("fully out"),
                             _ ("end") };
  const float values[]{ 0, .25f, .75f, 1 };
  for (int i = 0; i < 4; ++i)
    limits[i] = _number (params, limit_names[i], -64, 64, .001, values[i]);
  button (params, _ ("add channel"),
          G_CALLBACK (+[] (GtkButton *, mask_editor *s) { s->add_band (); }));
  auto *settings = _section (root, _ ("mask settings"));
  name = GTK_ENTRY (_row (settings, _ ("name"), gtk_entry_new ()));
  gtk_entry_set_max_length (name, 255);
  enabled = _check (settings, _ ("enabled"));
  invert = _check (settings, _ ("invert"));
  opacity = _number (settings, _ ("opacity (%)"), 0, 100, .1, 100);
  detail = _number (settings, _ ("details"), -1, 1, .01, 0);
  guide = _choice (settings, _ ("feather guide"),
                   { _ ("input"), _ ("candidate") });
  feather = _number (settings, _ ("feather"), 0, 1000, .1, 0);
  blur = _number (settings, _ ("blur"), 0, 1000, .1, 0);
  first = _check (settings, _ ("feather before blur"));
  contrast = _number (settings, _ ("contrast"), -1, 1, .01, 0);
  brightness = _number (settings, _ ("brightness"), -1, 1, .01, 0);
  button (settings, _ ("apply mask settings"),
          G_CALLBACK (+[] (GtkButton *, mask_editor *s) { s->apply (); }));
  error = GTK_LABEL (gtk_label_new (nullptr));
  gtk_label_set_wrap (error, true);
  gtk_box_append (root, GTK_WIDGET (error));
  g_signal_connect (
      target, "notify::selected",
      G_CALLBACK (+[] (GtkDropDown *, GParamSpec *, mask_editor *s)
                    {
                      if (!s->updating)
                        s->refresh ();
                    }),
      this);
  g_signal_connect (
      forms, "notify::selected",
      G_CALLBACK (+[] (GtkDropDown *, GParamSpec *, mask_editor *s)
                    {
                      if (s->updating)
                        return;
                      s->take_canvas ();
                      s->refresh (s->form ());
                    }),
      this);
  g_signal_connect (
      space, "notify::selected",
      G_CALLBACK (+[] (GtkDropDown *, GParamSpec *, mask_editor *s)
                    {
                      if (!s->updating)
                        s->refresh_modes (DEVELOP_BLEND_NORMAL2);
                    }),
      this);
  g_signal_connect (
      tools, "notify::selected",
      G_CALLBACK (+[] (GtkDropDown *, GParamSpec *, mask_editor *s)
                    {
                      s->cancel ();
                      if (gtk_drop_down_get_selected (s->tools))
                        s->take_canvas ();
                    }),
      this);
  g_signal_connect (
      root, "map",
      G_CALLBACK (+[] (GtkWidget *, mask_editor *s) { s->take_canvas (); }),
      this);
  g_signal_connect (
      root, "unmap",
      G_CALLBACK (+[] (GtkWidget *, mask_editor *s) { s->claim.reset (); }),
      this);
  subscription = events.subscribe (
      [this] (const edit_event &event)
        {
          const auto *change = std::get_if<live_edit> (&event);
          if (change && change->session == this->image->document.editor.id ()
              && !active)
            refresh ();
        });
  refresh ();
  take_canvas ();
}

mask_editor::~mask_editor ()
{
  subscription.reset ();
  claim.reset ();
  _disconnect (GTK_WIDGET (root), this);
  if (auto *page = gtk_widget_get_parent (GTK_WIDGET (root)))
    gtk_box_remove (GTK_BOX (page), GTK_WIDGET (root));
  g_object_unref (root);
  g_object_unref (canvas);
}

std::optional<instance_id>
mask_editor::selected () const
{
  const auto n = gtk_drop_down_get_selected (target);
  if (n < targets.size ())
    return targets[n];
  return {};
}

std::optional<mask_id>
mask_editor::form () const
{
  const auto n = gtk_drop_down_get_selected (forms);
  if (n < ids.size ())
    return ids[n];
  return {};
}

const instance *
mask_editor::item (instance_id id) const
{
  return find_instance (*image->document.editor.current (), id);
}

void
mask_editor::refresh_modes (dt_develop_blend_mode_t flags)
{
  static const char *labels[]{ nullptr,
                               nullptr,
                               N_ ("lighten"),
                               N_ ("darken"),
                               N_ ("multiply"),
                               N_ ("average"),
                               N_ ("add"),
                               N_ ("subtract"),
                               N_ ("difference"),
                               N_ ("screen"),
                               N_ ("overlay"),
                               N_ ("soft light"),
                               N_ ("hard light"),
                               N_ ("vivid light"),
                               N_ ("linear light"),
                               N_ ("pin light"),
                               N_ ("lightness"),
                               N_ ("chromaticity"),
                               N_ ("hue"),
                               N_ ("color"),
                               nullptr,
                               nullptr,
                               N_ ("color adjustment"),
                               N_ ("absolute difference"),
                               N_ ("normal"),
                               N_ ("bounded"),
                               N_ ("Lab lightness"),
                               N_ ("Lab color"),
                               N_ ("HSV value"),
                               N_ ("HSV color"),
                               "L*",
                               "a*",
                               "b*",
                               N_ ("red"),
                               N_ ("green"),
                               N_ ("blue"),
                               nullptr,
                               N_ ("subtract inverse"),
                               N_ ("divide"),
                               N_ ("divide inverse"),
                               N_ ("geometric mean"),
                               N_ ("harmonic mean") };
  static_assert (std::size (labels) == DEVELOP_BLEND_HARMONIC_MEAN + 1);
  modes.clear ();
  std::vector<std::string> names;
  const auto model = blend_space (gtk_drop_down_get_selected (space));
  gtk_widget_set_sensitive (GTK_WIDGET (gain), model == blend_space::scene);
  guint n = 0;
  for (guint i = 0; i < std::size (labels); ++i)
    if (supports_blend (model, dt_develop_blend_mode_t (i)))
      {
        if (i == (flags & DEVELOP_BLEND_MODE_MASK))
          n = modes.size ();
        modes.push_back (dt_develop_blend_mode_t (i));
        names.push_back (_ (labels[i]));
      }
  _options (mode, names, n);
}

void
mask_editor::refresh (std::optional<mask_id> focus)
{
  const auto &doc = *image->document.editor.current ();
  const auto prior = selected ();
  updating = true;
  std::vector<std::string> names;
  targets.clear ();
  bool sensor = doc.input != input_kind::rgb;
  for (const auto &entry : doc.stack)
    {
      if (std::holds_alternative<demosaic> (entry.params))
        {
          sensor = false;
          continue;
        }
      if (sensor || std::holds_alternative<white_balance> (entry.params))
        continue;
      const auto *op = std::get_if<operation_values> (&entry.params);
      if (op && !dt::operation (op->name).blend)
        continue;
      targets.push_back (entry.id);
      const auto *title
          = op ? _ (dt::operation (op->name).label)
            : std::holds_alternative<exposure> (entry.params) ? _ ("exposure")
            : std::holds_alternative<color_contrast> (entry.params)
                ? _ ("color contrast")
                : _ ("operation");
      names.push_back ((entry.name.empty () ? std::string (title) : entry.name)
                       + " " + std::to_string (entry.id.value));
    }
  _options (target, names, _index (targets, prior));
  gtk_widget_set_sensitive (GTK_WIDGET (root), !targets.empty ());
  if (auto id = selected ())
    {
      const auto &entry = present (find_instance (doc, *id));
      if (!focus)
        focus = entry.coverage;
      gtk_drop_down_set_selected (space, unsigned (entry.space));
      refresh_modes (entry.mode);
      gtk_check_button_set_active (reverse,
                                   (entry.mode & DEVELOP_BLEND_REVERSE) != 0);
      gtk_spin_button_set_value (mix, entry.opacity * 100);
      gtk_spin_button_set_value (gain, entry.blend_ev);
    }
  names.clear ();
  ids.clear ();
  for (const auto &[id, part] : doc.masks)
    {
      last_id = std::max (last_id, id.value);
      ids.push_back (id);
      names.push_back (std::to_string (id.value) + " "
                       + (part.name.empty () ? _ ("mask") : part.name));
    }
  _options (forms, names, _index (ids, focus));
  if (auto id = form ())
    {
      const auto &part = doc.masks.at (*id);
      gtk_editable_set_text (GTK_EDITABLE (name), part.name.c_str ());
      gtk_check_button_set_active (enabled, part.enabled);
      gtk_check_button_set_active (invert, part.invert);
      gtk_spin_button_set_value (opacity, 100 * part.opacity);
      const auto &r = part.refine;
      gtk_spin_button_set_value (feather, r.feather);
      gtk_spin_button_set_value (blur, r.blur);
      gtk_spin_button_set_value (contrast, r.contrast);
      gtk_spin_button_set_value (brightness, r.brightness);
      gtk_spin_button_set_value (detail, r.details);
      gtk_check_button_set_active (first, r.feather_first);
      const auto *p = std::get_if<parametric> (&part.value);
      gtk_drop_down_set_selected (guide, unsigned (r.from));
      if (p)
        {
          gtk_drop_down_set_selected (source, unsigned (p->from));
          gtk_drop_down_set_selected (channel, unsigned (p->component));
          for (int i = 0; i < 4; ++i)
            gtk_spin_button_set_value (limits[i], p->limits[i]);
        }
    }
  updating = false;
  gtk_widget_queue_draw (canvas);
}

bool
mask_editor::send (edit_command change)
{
  const auto result
      = image->actions.send (image->document.editor.id (), std::move (change));
  const bool ok = result != action_result::rejected;
  gtk_label_set_text (
      error,
      ok ? "" : _ ("invalid selection, mask values or operation order"));
  return ok;
}

set_masks
mask_editor::compose (instance_id target, mask_id id, mask_id group,
                      std::optional<mask> addition) const
{
  set_masks out{ target, id };
  if (addition)
    out.changes.emplace (id, std::move (*addition));
  const auto current = image->document.editor.accepted ();
  const auto *entry = find_instance (*current, target);
  if (!entry)
    return out; // rejected when sent
  const auto base = entry->coverage;
  const auto op = dt_masks_combine_t (gtk_drop_down_get_selected (operation));
  if (base && op != DT_MASKS_COMBINE_REPLACE)
    {
      out.coverage = group;
      out.changes.emplace (
          group, mask{ target, mask_group{ { *base, DT_MASKS_COMBINE_REPLACE },
                                           { id, op } } });
    }
  return out;
}

void
mask_editor::apply ()
{
  const auto target = selected ();
  const auto id = form ();
  const auto *entry = target ? item (*target) : nullptr;
  if (!entry || !id)
    return;
  auto part = image->document.editor.current ()->masks.at (*id);
  part.enabled = gtk_check_button_get_active (enabled);
  part.invert = gtk_check_button_get_active (invert);
  part.name = gtk_editable_get_text (GTK_EDITABLE (name));
  part.opacity = _value (opacity) / 100;
  part.refine = { dt::guide (gtk_drop_down_get_selected (guide)),
                  _value (feather),
                  _value (blur),
                  _value (contrast),
                  _value (brightness),
                  _value (detail),
                  bool (gtk_check_button_get_active (first)) };
  if (auto *p = std::get_if<parametric> (&part.value))
    {
      p->from = dt::guide (gtk_drop_down_get_selected (source));
      p->component = mask_channel (gtk_drop_down_get_selected (channel));
      for (int i = 0; i < 4; ++i)
        p->limits[i] = _value (limits[i]);
    }
  if (send (set_masks{
          *target, entry->coverage, { { *id, std::move (part) } } }))
    refresh (*id);
}

void
mask_editor::add_band ()
{
  const auto id = selected ();
  if (!id || last_id > INT64_MAX - 2)
    return;
  parametric band{ dt::guide (gtk_drop_down_get_selected (source)),
                   mask_channel (gtk_drop_down_get_selected (channel)) };
  for (int i = 0; i < 4; ++i)
    band.limits[i] = _value (limits[i]);
  const mask_id child{ ++last_id }, parent{ ++last_id };
  send (compose (*id, child, parent, mask{ *id, band }));
}

void
mask_editor::take_canvas ()
{
  if (!gtk_widget_get_mapped (GTK_WIDGET (root))
      || (claim && claim->active ()))
    return;
  claim = claim_canvas (
      canvas,
      { .drag = [this] (drag_phase phase, pointer_sample p,
                        const canvas_frame &frame)
          { return drag (phase, p, frame); },
        .overlay = [this] (GtkSnapshot *snapshot, const canvas_frame &frame)
          { overlay (snapshot, frame); },
        .ended = [this] { gtk_drop_down_set_selected (tools, 0); } });
}

void
mask_editor::cancel ()
{
  if (auto prior = std::exchange (active, {}))
    {
      send (end_drag{ prior->token, true });
      refresh ();
    }
}

void
mask_editor::preview (pointer_sample event, const canvas_frame &shown)
{
  auto &d = *active;
  const auto target = d.token.instance;
  const auto coordinates = shown.project (d.anchor).value ();
  const auto p
      = coordinates.normalize (shown.map.reverse ({ event.x, event.y }));
  const auto frame = coordinates.bounds;
  const float side = std::min (frame.width, frame.height);
  const float dx = (p.x - d.origin.x) * frame.width / side;
  const float dy = (p.y - d.origin.y) * frame.height / side;
  const float size = _value (radius) / 100;
  const float distance = std::hypot (dx, dy);
  const float edge = (1 - _value (hardness) / 100) * size;
  mask shape{ target, 1.f };
  switch (d.kind)
    {
    case tool::circle:
      {
        const float r = distance > 0 ? distance : size;
        shape.value = ellipse{ d.origin, r, r, 0, edge };
        break;
      }
    case tool::ellipse:
      shape.value = ellipse{ d.origin, dx ? std::abs (dx) : size,
                             dy ? std::abs (dy) : size, 0, edge };
      break;
    case tool::gradient:
      shape.value = gradient{ d.origin, std::atan2 (dx, -dy),
                              distance > 0 ? distance : size };
      break;
    case tool::brush:
    case tool::path:
      {
        const bool path = d.kind == tool::path;
        mask_knot next{ p, path ? edge : size,
                        path ? 0.f : _value (hardness) / 100,
                        _value (density) / 100 };
        const auto force = std::clamp (float (event.pressure), 0.f, 1.f);
        if (!path)
          switch (gtk_drop_down_get_selected (pressure))
            {
            case 0:
              next.radius *= std::max (.01f, force);
              break;
            case 1:
              next.density *= force;
              break;
            case 2:
              next.hardness *= force;
              break;
            }
        if (d.paint.knots.empty () || d.paint.knots.back () != next)
          d.paint.knots.push_back (next);
        d.paint.closed = path && d.paint.knots.size () >= 3;
        if (path && !d.paint.closed)
          {
            gtk_widget_queue_draw (canvas);
            return;
          }
        shape.value = d.paint;
        break;
      }
    case tool::move:
      {
        shape = image->document.editor.accepted ()->masks.at (d.id);
        auto shift = [&] (mask_point &point)
          {
            point.x += p.x - d.origin.x;
            point.y += p.y - d.origin.y;
          };
        if (auto *e = std::get_if<ellipse> (&shape.value))
          shift (e->center);
        else if (auto *g = std::get_if<gradient> (&shape.value))
          shift (g->center);
        else if (auto *s = std::get_if<stroke> (&shape.value))
          for (auto &k : s->knots)
            {
              shift (k.point);
              if (k.in)
                shift (*k.in);
              if (k.out)
                shift (*k.out);
            }
        else
          return;
        if (const auto *entry = item (target))
          send (set_masks{ target,
                           entry->coverage,
                           { { d.id, std::move (shape) } },
                           {},
                           d.token });
        return;
      }
    case tool::pan:
      return;
    }
  auto command = compose (target, d.id, d.group, std::move (shape));
  command.drag = d.token;
  send (std::move (command));
}

bool
mask_editor::drag (drag_phase phase, pointer_sample point,
                   const canvas_frame &frame)
{
  auto &editor = image->document.editor;
  if (phase == drag_phase::begin)
    {
      const auto kind = tool (gtk_drop_down_get_selected (tools));
      const auto target = selected ();
      if (!target || kind == tool::pan || last_id > INT64_MAX - 2)
        return false;
      const auto pick = frame.map.reverse ({ point.x, point.y });
      const auto b = frame.map.bounds;
      if (pick.x < b.x - .5 || pick.x >= b.x + b.width - .5
          || pick.y < b.y - .5 || pick.y >= b.y + b.height - .5)
        return false;
      if (kind == tool::move && !form ())
        return false;
      const auto anchor
          = kind == tool::move
                ? editor.accepted ()->masks.at (*form ()).producer
                : *target;
      const auto coordinates = frame.project (anchor);
      if (!coordinates)
        return false;
      const auto token = image->actions.begin (editor.id (), *target);
      if (!token)
        return false;
      const auto id = kind == tool::move ? *form () : mask_id{ ++last_id };
      active.emplace (*token, kind, id, mask_id{ ++last_id }, anchor,
                      coordinates->normalize (pick));
    }
  if (!active)
    return false;
  if (phase == drag_phase::cancel || editor.dragging () != active->token)
    {
      cancel ();
      return true;
    }
  if (phase != drag_phase::end || point.pressure > 0)
    preview (point, frame);
  if (phase == drag_phase::end)
    {
      const auto token = active->token;
      active.reset ();
      send (end_drag{ token });
      refresh ();
    }
  return true;
}

void
mask_editor::overlay (GtkSnapshot *snapshot, const canvas_frame &frame)
{
  const auto &map = frame.map;
  const auto doc = image->document.editor.current ();
  auto id = active ? std::optional{ active->id } : form ();
  if (!id || !doc->masks.contains (*id))
    return;
  const auto &part = doc->masks.at (*id);
  const auto coordinates = frame.project (part.producer);
  const auto shape = dt::drawing (part);
  if (!coordinates || !shape)
    return;
  const auto rect
      = GRAPHENE_RECT_INIT (0, 0, float (gtk_widget_get_width (canvas)),
                            float (gtk_widget_get_height (canvas)));
  auto *cr = gtk_snapshot_append_cairo (snapshot, &rect);
  trace_shape (cr, *shape, *coordinates, map);
  paint_trace (cr);
  cairo_destroy (cr);
}
}
