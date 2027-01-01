/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ui/masks/editor.hpp"
#include "catalog/catalog_facts.h"
#include "codecs/input.h"
#include "codecs/render_assets.h"
#include "runtime/coverage.h"
#include "runtime/frame_output.h"
#include "ui/dtgtk/paint.hpp"
#include "ui/gui/desktop/transfer.h"
#include "ui/masks/outline.hpp"
#include "ui/panels/operation_gui.hpp"

#include <cmath>
#include <glib/gi18n.h>
#include <numbers>
#include <ranges>

namespace dt
{
namespace
{
using blend_option = std::pair<dt_develop_blend_mode_t, const char *>;
static constexpr blend_option _modes[]{
  { DEVELOP_BLEND_NORMAL2, N_ ("normal") },
  { DEVELOP_BLEND_MULTIPLY, N_ ("multiply") },
  { DEVELOP_BLEND_AVERAGE, N_ ("average") },
  { DEVELOP_BLEND_ADD, N_ ("add") },
  { DEVELOP_BLEND_SUBTRACT, N_ ("subtract") },
  { DEVELOP_BLEND_DIFFERENCE, N_ ("difference") },
  { DEVELOP_BLEND_DIFFERENCE2, N_ ("absolute difference") },
  { DEVELOP_BLEND_LIGHTNESS, N_ ("lightness") },
  { DEVELOP_BLEND_CHROMATICITY, N_ ("chromaticity") },
  { DEVELOP_BLEND_RGB_R, N_ ("red") },
  { DEVELOP_BLEND_RGB_G, N_ ("green") },
  { DEVELOP_BLEND_RGB_B, N_ ("blue") },
  { DEVELOP_BLEND_SUBTRACT_INVERSE, N_ ("subtract inverse") },
  { DEVELOP_BLEND_DIVIDE, N_ ("divide") },
  { DEVELOP_BLEND_DIVIDE_INVERSE, N_ ("divide inverse") },
  { DEVELOP_BLEND_GEOMETRIC_MEAN, N_ ("geometric mean") },
  { DEVELOP_BLEND_HARMONIC_MEAN, N_ ("harmonic mean") }
};

static constexpr blend_option _raw_modes[]{
  { DEVELOP_BLEND_NORMAL2, N_ ("normal") },
  { DEVELOP_BLEND_AVERAGE, N_ ("average") },
  { DEVELOP_BLEND_DIFFERENCE2, N_ ("difference") },
  { DEVELOP_BLEND_BOUNDED, N_ ("normal bounded") },
  { DEVELOP_BLEND_LIGHTEN, N_ ("lighten") },
  { DEVELOP_BLEND_ADD, N_ ("addition") },
  { DEVELOP_BLEND_SCREEN, N_ ("screen") },
  { DEVELOP_BLEND_DARKEN, N_ ("darken") },
  { DEVELOP_BLEND_SUBTRACT, N_ ("subtract") },
  { DEVELOP_BLEND_MULTIPLY, N_ ("multiply") },
  { DEVELOP_BLEND_OVERLAY, N_ ("overlay") },
  { DEVELOP_BLEND_SOFTLIGHT, N_ ("softlight") },
  { DEVELOP_BLEND_HARDLIGHT, N_ ("hardlight") },
  { DEVELOP_BLEND_VIVIDLIGHT, N_ ("vividlight") },
  { DEVELOP_BLEND_LINEARLIGHT, N_ ("linearlight") },
  { DEVELOP_BLEND_PINLIGHT, N_ ("pinlight") }
};

bool
_sensor (const instance &item, const edit &image)
{
  return operation (item.params.name).formats (image.input.kind).reads
         == picture::mosaic;
}

GtkBox *
_box (GtkBox *parent, bool row = true)
{
  auto *box = gtk_box_new (
      row ? GTK_ORIENTATION_HORIZONTAL : GTK_ORIENTATION_VERTICAL, 1);
  gtk_box_append (parent, box);
  return GTK_BOX (box);
}

void
_brush_icon (const paint_context &p)
{
  auto *cr = p.cr;
  cairo_scale (cr, p.width / 16., p.height / 16.);
  cairo_set_line_width (cr, 1.25);
  cairo_move_to (cr, 6, 10);
  cairo_line_to (cr, 15, 1);
  cairo_line_to (cr, 9, 12);
  cairo_arc (cr, 5, 12, 2, 0, 2 * std::numbers::pi);
  cairo_stroke (cr);
}

void
_pending_brush (GtkBox *box, int depth)
{
  auto *line = _box (box);
  gtk_widget_set_margin_start (GTK_WIDGET (line), 8 * std::min (depth, 8));
  gtk_box_append (line, drawing_area (nullptr, 18, 18, _brush_icon));
  gtk_box_append (line, gtk_label_new (_ ("new brush")));
  gtk_widget_set_tooltip_text (GTK_WIDGET (line),
                               _ ("this shape has not been added yet -- "
                                  "finish drawing it on canvas to add it"));
}

GtkBox *
_controls_box (GtkBox *box)
{
  auto *controls = GTK_BOX (gtk_box_new (GTK_ORIENTATION_VERTICAL, 1));
  auto *expander = gtk_expander_new (_ ("controls"));
  gtk_expander_set_expanded (GTK_EXPANDER (expander), true);
  gtk_expander_set_child (GTK_EXPANDER (expander), GTK_WIDGET (controls));
  gtk_box_append (box, expander);
  return controls;
}

void
_space (GtkBox *box)
{
  auto *s = gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 0);
  gtk_widget_set_hexpand (s, true);
  gtk_box_append (box, s);
}

GtkWidget *
_icon (GtkBox *box, const char *icon, const char *label)
{
  auto *w = gtk_button_new_from_icon_name (icon);
  gtk_widget_add_css_class (w, "flat");
  gtk_widget_set_tooltip_text (w, label);
  gtk_accessible_update_property (GTK_ACCESSIBLE (w),
                                  GTK_ACCESSIBLE_PROPERTY_LABEL, label, -1);
  gtk_box_append (box, w);
  return w;
}

void
_pressed (GtkWidget *button, bool pressed)
{
  if (pressed)
    gtk_widget_set_state_flags (button, GTK_STATE_FLAG_CHECKED, false);
  else
    gtk_widget_unset_state_flags (button, GTK_STATE_FLAG_CHECKED);
}

GtkWidget *
_title (GtkBox *box, const std::string &name)
{
  auto *w = gtk_button_new_with_label (name.c_str ());
  auto *l = GTK_LABEL (gtk_button_get_child (GTK_BUTTON (w)));
  gtk_label_set_ellipsize (l, PANGO_ELLIPSIZE_END);
  gtk_label_set_xalign (l, 0);
  gtk_widget_add_css_class (w, "flat");
  gtk_widget_set_hexpand (w, true);
  gtk_box_append (box, w);
  return w;
}

const char *
_channel (mask_channel c)
{
  static constexpr std::array names{ "g",  "R",  "G", "B", "H", "S", "L", "Jz",
                                     "Cz", "hz", "L", "a", "b", "C", "h" };
  return names[std::size_t (c)];
}

bool
_drawn (const mask &part)
{
  return std::holds_alternative<ellipse> (part.value)
         || std::holds_alternative<gradient> (part.value)
         || std::holds_alternative<stroke> (part.value);
}

std::string
_name (mask_id id, const mask &part)
{
  if (!part.name.empty ())
    return part.name;
  if (const auto *p = std::get_if<parametric> (&part.value))
    return _channel (p->component);
  if (std::holds_alternative<mask_group> (part.value))
    return _ ("group");
  if (std::holds_alternative<operation_raster> (part.value))
    return std::format ("{} #{}", _ ("raster mask"), part.producer.value);
  const auto *k = std::get_if<stroke> (&part.value);
  const auto *e = std::get_if<ellipse> (&part.value);
  const char *label = k   ? (k->closed ? _ ("path") : _ ("brush"))
                      : e ? (e->rx == e->ry ? _ ("circle") : _ ("ellipse"))
                      : std::holds_alternative<gradient> (part.value)
                          ? _ ("gradient")
                          : _ ("mask");
  return std::format ("{} #{}", label, id.value);
}

const char *
_operator (dt_masks_combine_t rule)
{
  static constexpr std::array names{ N_ ("replace"), N_ ("maximum"),
                                     N_ ("minimum"), N_ ("difference"),
                                     N_ ("sum"),     N_ ("exclusion"),
                                     N_ ("product"), N_ ("screen") };
  return _ (names[rule]);
}

void
_assign (mask &part, const drawn_shape &shape)
{
  std::visit ([&] (const auto &s) { part.value = s; }, shape);
}

void
_properties (masks::tree &t, masks::row at, const auto &edit)
{
  if (at.parent
      && (t.read (at.id).producer != t.change.target
          || !std::holds_alternative<mask_group> (t.read (at.id).value)))
    edit (t.edge (at));
  else
    edit (t.write (at.id));
}

void
_cancel_job (auto &pending)
{
  if (auto old = std::exchange (pending, {}))
    old->cancel ();
}
}

mask_editor::mask_editor (GtkWidget *canvas,
                          std::shared_ptr<bound_image> image,
                          edit_events &events, catalog_store &store,
                          work_queue &workers,
                          std::shared_ptr<const decoded_image> original,
                          std::shared_ptr<render_view> view,
                          std::shared_ptr<render_dispatch> engine,
                          action reveal, settings_store *preferences)
    : canvas (canvas), image (std::move (image)),
      editor (this->image->document.editor), database (store.file ()),
      workers (workers), original (std::move (original)),
      primary (std::move (view)), engine (std::move (engine)),
      reveal (std::move (reveal)), preferences (preferences),
      root (gtk::hold (GTK_BOX (gtk_box_new (GTK_ORIENTATION_VERTICAL, 1))))
{
  auto *panel = GTK_WIDGET (root.get ());
  gtk_widget_set_name (panel, "mask-panel");
  gtk_widget_set_margin_start (panel, 5);
  gtk_widget_set_margin_end (panel, 5);
  error = GTK_LABEL (gtk_label_new (nullptr));
  gtk_label_set_wrap (error, true);
  gtk_box_append (root.get (), GTK_WIDGET (error));
  gtk_widget_set_visible (GTK_WIDGET (error), false);
  body = _box (root.get (), false);
  links.push_back (gtk::connect (panel, "unmap", [this] { cancel (); }));
  shape_settings (false);
  library = masks::load_presets ();
  if (preferences)
    {
      default_layout = preferences->text ("plugins/darkroom/masks",
                                          "default_group_preset", "drawn");
      read_layouts ();
    }
  subscription = events.subscribe (
      [this] (const edit_event &e)
        {
          if (const auto *change = std::get_if<live_edit> (&e);
              change && change->session == editor.id () && !token)
            update ();
        });
}

mask_editor::~mask_editor ()
{
  subscription.reset ();
  close_presets ();
  close_options ();
  remove_dock ();
  binding.reset ();
  cancel ();
  headers.clear ();
  links.clear ();
  controls.clear ();
  if (auto *host = gtk_widget_get_parent (GTK_WIDGET (root.get ())))
    gtk_box_remove (GTK_BOX (host), GTK_WIDGET (root.get ()));
}

void
mask_editor::attach (GtkBox *header, GtkBox *parent, instance_id id)
{
  std::erase_if (headers, [] (const auto &e) { return !e.second.body; });
  auto &h = headers[id];
  h.links.clear ();
  h.lifetime = std::make_shared<int> (0);
  auto *bar = _box (parent);
  auto button
      = [&] (GtkBox *box, const char *icon, const char *label, action run)
    {
      auto *w = _icon (box, icon, label);
      h.links.push_back (gtk::connect (w, "clicked",
                                       [this, id, run = std::move (run)]
                                         {
                                           if (editor.control (id))
                                             {
                                               activate (id);
                                               run ();
                                             }
                                         }));
      return w;
    };
  h.indicator = button (header, "changes-prevent-symbolic", _ ("unlock mask"),
                        [this, id] { send (set_mask_lock{ id, false }); });
  h.toggle = button (bar, "face-glasses-symbolic", _ ("enable mask"),
                     [this]
                       {
                         const auto *op = item ();
                         if (op->mask_locked)
                           return;
                         if (!mask_active (*op))
                           enable_mask (false);
                         else
                           {
                             cancel ();
                             set_masks off{ *target, item ()->coverage };
                             off.blend_enabled = false;
                             send (std::move (off));
                           }
                       });
  bind_input (h.toggle, { .secondary = [this, weak = gtk::weak (h.toggle),
                                        life = std::weak_ptr (h.lifetime),
                                        id] (pointer_sample)
                            {
                              if (life.expired () || !editor.control (id))
                                return;
                              activate (id);
                              options (weak.get ());
                            } });
  _space (bar);
  const auto overlay_toggle = [this]
    {
      if (!overlay && !enable_mask (true))
        return;
      overlay = !overlay;
      empty_hint.reset ();
      take_canvas ();
      update ();
    };
  h.show
      = button (bar, "view-reveal-symbolic", _ ("show mask"), overlay_toggle);
  h.suppress = button (
      bar, "view-conceal-symbolic", _ ("temporarily switch off the mask"),
      [this]
        {
          if (const auto *op = item (); op && op->enabled && mask_active (*op))
            {
              suppress = !suppress;
              take_canvas ();
              update ();
            }
        });
  gtk_widget_set_sensitive (h.suppress, false);
  h.mark = button (header, "view-reveal-symbolic", _ ("mask applied"),
                   overlay_toggle);
  h.edit = button (bar, "document-edit-symbolic", _ ("edit shapes"),
                   [this]
                     {
                       if (mode == tool::edit)
                         use (tool::pan);
                       else if (!item ()->mask_locked && enable_mask (false))
                         use (tool::edit);
                     });
  gtk_widget_set_name (h.edit, "mask-edit");
  h.solo
      = button (bar, "zoom-fit-best-symbolic", _ ("edit selected shape only"),
                [this]
                  {
                    if (item ()->mask_locked || !enable_mask (false))
                      return;
                    solo = !solo;
                    use (tool::edit);
                  });
  h.lock = button (bar, "changes-prevent-symbolic", _ ("lock mask"),
                   [this, id]
                     {
                       const bool locked = item ()->mask_locked;
                       if (!locked && !mask_active (*item ()))
                         return;
                       cancel ();
                       send (set_mask_lock{ id, !locked });
                     });
  h.expand = button (bar, "pan-start-symbolic", _ ("blending and masks"),
                     [this] { fold (expanded); });
  h.body = _box (parent, false);
  for (const char *signal : { "map", "unmap" })
    h.links.push_back (gtk::connect (
        parent, signal,
        [this, id]
          {
            if (target == id && position == masks::placement::canvas
                && !always)
              place_later = gtk::idle ([this] { relocate (); });
          }));
  for (auto *part : { header, parent })
    {
      auto *controller = gtk_event_controller_focus_new ();
      h.links.push_back (gtk::connect (controller, "enter",
                                       [this, id]
                                         {
                                           if (editor.control (id))
                                             activate (id);
                                         }));
      gtk_widget_add_controller (GTK_WIDGET (part), controller);
    }
  if (!target && find_instance (*editor.current (), id))
    target = id;
  update ();
}

const instance *
mask_editor::item () const
{
  return target ? editor.control (*target) : nullptr;
}

bool
mask_editor::enable_mask (bool display)
{
  const auto doc = editor.current ();
  const auto *op = item ();
  if (!op)
    return false;
  if (!mask_active (*op))
    {
      if (op->mask_locked)
        return false;
      tree t (*doc, *op, last_id);
      if (!op->coverage)
        focus_one (default_group (t));
      if (!send (std::move (t.change)))
        return false;
      if (position == masks::placement::embedded && !expanded && preferences
          && !preferences->get (masks::folded))
        fold (false);
      return true;
    }
  return !display || op->enabled || send (set_enabled{ op->id, true });
}

void
mask_editor::blur (instance_id id)
{
  if (target == id && std::exchange (suppress, false))
    {
      claim->render ();
      update ();
    }
}

void
mask_editor::activate (instance_id id)
{
  if (target == id)
    return;
  binding.reset ();
  controls.clear ();
  cancel ();
  focus_one ({});
  collapsed.clear ();
  target = id;
  if (position == masks::placement::embedded)
    expanded = false;
  relocate ();
}

bool
mask_editor::send (edit_command command)
{
  const auto ok = image->actions.send (editor.id (), std::move (command))
                  != action_result::rejected;
  if (!ok)
    gtk_label_set_text (error, _ ("invalid mask or module order"));
  gtk_widget_set_visible (GTK_WIDGET (error), !ok);
  return ok;
}

bool
mask_editor::change (std::function<void (tree &)> modify)
{
  const auto doc = editor.accepted ();
  const auto *op = item ();
  // a row is an occurrence in the snapshot that built its controls.
  // an undo can replace that snapshot before the queued refresh runs
  if (!op || op->mask_locked || editor.dragging () != token || !binding
      || *binding != doc)
    return false;
  tree t (*doc, *op, last_id);
  t.change.drag = token;
  modify (t);
  const auto ok = send (std::move (t.change));
  if (!ok)
    update ();
  return ok;
}

bool
mask_editor::begin ()
{
  if (!target || token || !binding || *binding != editor.accepted ())
    return false;
  token = image->actions.begin (editor.id (), *target);
  return bool (token);
}

void
mask_editor::end (bool stop)
{
  active.reset ();
  if (auto current = std::exchange (token, {}))
    {
      send (end_drag{ *current, stop });
      update ();
    }
}

void
mask_editor::focus_one (std::optional<row> at)
{
  picks.clear ();
  dragged.reset ();
  focus = at;
}

void
mask_editor::select (std::optional<row> next)
{
  focus_one (next);
  channel.reset ();
  if (next && item () && item ()->blend_enabled
      && editor.current ()->masks.contains (next->id)
      && dt::drawing (editor.current ()->masks.at (next->id)))
    use (tool::edit);
  else
    use (tool::pan);
}

bool
mask_editor::has_elements (std::optional<mask_id> root) const
{
  const auto &doc = *editor.current ();
  return std::ranges::any_of (
      masks::rows (doc, root),
      [&] (const masks::entry &node)
        {
          const auto &part = doc.masks.at (node.at.id);
          return !std::holds_alternative<mask_group> (part.value)
                 || (node.at.parent
                     && doc.masks.at (*node.at.parent).producer
                            != part.producer);
        });
}

std::optional<mask_editor::row>
mask_editor::selected_group () const
{
  if (!focus)
    return {};
  const auto &doc = *editor.current ();
  const auto &part = doc.masks.at (focus->id);
  if (part.producer == target
      && std::holds_alternative<mask_group> (part.value))
    return focus;
  if (!focus->parent)
    return {};
  const auto rows = masks::rows (doc, item ()->coverage);
  return std::ranges::find_if (rows, [&] (const auto &node)
                                 { return node.at.id == *focus->parent; })
      ->at;
}

mask_id
mask_editor::destination (tree &t) const
{
  if (const auto group = selected_group ())
    return group->id;
  return t.change.coverage ? t.root () : default_group (t).id;
}

void
mask_editor::add (mask form, float opacity)
{
  change (
      [&] (tree &t)
        {
          const auto at = t.add (destination (t), std::move (form));
          t.edge (at).opacity = opacity;
          focus_one (at);
        });
}

mask_editor::action
mask_editor::bound_action (action run) const
{
  return [this, life = std::weak_ptr (binding), id = target, at = focus,
          run = std::move (run)]
    {
      if (const auto doc = life.lock (); doc && doc == binding
                                         && *doc == editor.current ()
                                         && id == target && at == focus)
        run ();
    };
}

void
mask_editor::reset_mask ()
{
  if (!binding || *binding != editor.current () || !item ()
      || item ()->mask_locked)
    return;
  const auto reset = bound_action (
      [this]
        { change ([this] (tree &t) { focus_one (default_group (t)); }); });
  if (has_elements (item ()->coverage))
    confirm (GTK_WIDGET (root.get ()), _ ("reset the mask?"),
             _ ("this removes every member from this module's mask, starting "
                "over from the default group layout. continue?"),
             reset);
  else
    reset ();
}

void
mask_editor::remove ()
{
  if (mode == tool::brush || !focus)
    return;
  if (!focus->parent)
    {
      reset_mask ();
      return;
    }
  change (
      [&] (tree &t)
        {
          if (picks.empty ())
            t.remove (*focus);
          else
            {
              std::ranges::sort (picks, std::greater{}, &row::index);
              for (auto at : picks)
                t.remove (at);
            }
          focus_one ({});
        });
}

bool
mask_editor::key (guint key, GdkModifierType mods)
{
  if (key == GDK_KEY_Escape && resizing.busy ())
    {
      resizing.cancel ();
      update ();
      return true;
    }
  if (key != GDK_KEY_Delete || mods || !focus
      || !gtk_widget_get_mapped (GTK_WIDGET (root.get ())))
    return false;
  if (auto *window = gtk_widget_get_root (canvas))
    {
      auto *input = gtk_root_get_focus (window);
      if (GTK_IS_EDITABLE (input) || GTK_IS_TEXT_VIEW (input))
        return false;
    }
  remove ();
  return true;
}

GtkWidget *
mask_editor::button (GtkBox *box, const char *icon, const char *label,
                     action run)
{
  auto *w = _icon (box, icon, label);
  controls.push_back (gtk::connect (w, "clicked", std::move (run)));
  return w;
}

void
mask_editor::slider (GtkBox *box, const char *label, bauhaus::limits limits,
                     double value, std::function<void (double)> apply)
{
  auto *w = bauhaus::slider (
      label, std::move (limits), value,
      [this, life = std::weak_ptr (binding),
       apply = std::move (apply)] (drag_phase p, double v)
        {
          if (life.expired ())
            return;
          if (p == drag_phase::begin)
            {
              begin ();
              return;
            }
          if (!token)
            return;
          if (p != drag_phase::cancel)
            apply (v);
          if (p == drag_phase::end || p == drag_phase::cancel)
            end (p == drag_phase::cancel);
        });
  gtk_box_append (box, w);
}

void
mask_editor::refresh ()
{
  if (token)
    return;
  const auto doc = editor.current ();
  const auto previous = target;
  if (!item () || !headers.contains (*target) || !headers.at (*target).body)
    {
      target.reset ();
      for (const auto &op : doc->stack)
        if (headers.contains (op.id) && headers.at (op.id).body)
          {
            target = op.id;
            break;
          }
    }
  if (previous != target)
    {
      cancel ();
      focus_one ({});
      collapsed.clear ();
      if (position == masks::placement::embedded)
        expanded = false;
      relocate ();
    }
  for (const auto &[id, h] : headers)
    {
      const auto *control = editor.control (id);
      if (!control || !h.body)
        continue;
      const auto &op = *control;
      gtk_widget_set_visible (h.indicator, op.mask_locked);
      _pressed (h.lock, op.mask_locked);
      const bool on = mask_active (op);
      _pressed (h.toggle, on);
      const bool display = !_sensor (op, *doc);
      gtk_widget_set_has_tooltip (h.show, display);
      gtk_widget_set_visible (h.mark, display && on);
      _pressed (h.mark, op.id == target && overlay);
      _pressed (h.show, op.id == target && overlay);
      gtk_widget_set_sensitive (h.suppress, op.enabled && on);
      _pressed (h.suppress, op.id == target && suppress && op.enabled && on);
      _pressed (h.edit, op.id == target && mode == tool::edit);
      _pressed (h.solo, op.id == target && solo);
      gtk_widget_set_sensitive (h.show, display && (on || !op.mask_locked));
      gtk_widget_set_sensitive (h.lock, on || op.mask_locked);
      const bool editable
          = !op.mask_locked && op.params.name != "retouch"
            && std::ranges::any_of (
                masks::rows (*doc, op.coverage), [&] (const masks::entry &node)
                  { return _drawn (doc->masks.at (node.at.id)); });
      gtk_widget_set_sensitive (h.edit, editable);
      gtk_widget_set_sensitive (h.solo, editable);
    }
  if ((!path.knots.empty () || mode == tool::object)
      && !same_control_input (*binding, doc, *item ()))
    {
      path = {};
      sharp.clear ();
      if (mode == tool::object)
        clear_object ();
    }
  binding = std::make_shared<const valid_edit> (doc);
  dragged.reset ();
  controls.clear ();
  close_presets ();
  menu = nullptr;
  for (auto *section : { body, lower })
    if (section)
      while (auto *w = gtk_widget_get_first_child (GTK_WIDGET (section)))
        gtk_box_remove (section, w);
  const auto *op = item ();
  if (!op)
    return;
  if (folded_by_reset && op->enabled && mask_active (*op))
    {
      folded_by_reset = false;
      configure ();
    }
  if ((op->mask_locked && mode != tool::pan)
      || (!op->blend_enabled && mode == tool::edit)
      || (overlay && (!op->enabled || !mask_active (*op))))
    cancel ();
  const auto list = masks::rows (*doc, op->coverage);
  const auto contains = [&] (row at)
    { return std::ranges::contains (list, at, &masks::entry::at); };
  if (focus && !contains (*focus))
    {
      focus_one ({});
      cancel ();
    }
  else if (!std::ranges::all_of (picks, contains))
    picks.clear ();
  if (!focus && op->coverage)
    focus = row{ *op->coverage };
  if (!mask_active (*op))
    overlay = false;
  if (!op->enabled || !mask_active (*op))
    suppress = false;
  if (!gtk_widget_get_parent (GTK_WIDGET (root.get ())) && expanded
      && position == masks::placement::embedded)
    {
      relocate ();
      return;
    }
  if (focused_row
      && (position != masks::placement::embedded
          || (page && gtk_widget_get_mapped (GTK_WIDGET (page)))))
    {
      const auto label = std::string (_ (operation (op->params.name).label))
                         + (op->name.empty () ? "" : " - " + op->name);
      auto *title = gtk_label_new (label.c_str ());
      gtk_widget_set_name (title, "mask-module");
      gtk_label_set_ellipsize (GTK_LABEL (title), PANGO_ELLIPSIZE_END);
      gtk_box_append (body, title);
    }
  blending (*op);
  auto *area = _box (body, false);
  gtk_widget_set_sensitive (GTK_WIDGET (area), !op->mask_locked);
  if (list.empty ())
    {
      auto *line = _box (area);
      auto create = [this]
        { change ([this] (tree &t) { focus_one (default_group (t)); }); };
      button (line, "pan-end-symbolic", _ ("show group"), create);
      auto *label = _title (line, _ ("whole mask"));
      controls.push_back (gtk::connect (label, "clicked", create));
      for (const auto &[icon, caption] : std::array{
               std::pair{ "view-grid-symbolic", _ ("maximum") },
               std::pair{ "object-flip-vertical-symbolic", _ ("invert") },
               std::pair{ "view-reveal-symbolic", _ ("enable") } })
        gtk_widget_set_sensitive (_icon (line, icon, caption), false);
      if (mode == tool::brush)
        _pending_brush (area, 1);
    }
  else
    {
      const auto pending
          = mode == tool::brush ? selected_group () : std::nullopt;
      int hidden = INT_MAX;
      for (const auto &node : list)
        {
          if (node.depth > hidden)
            continue;
          branch (area, node);
          if (pending == node.at)
            _pending_brush (area, node.depth + 1);
          hidden = collapsed.contains (node.at.id) ? node.depth : INT_MAX;
        }
    }
  if (position == masks::placement::canvas)
    {
      area = _box (lower, false);
      gtk_widget_set_sensitive (GTK_WIDGET (area), !op->mask_locked);
    }
  toolbar (area);
  if (mode == tool::brush)
    brush_controls (area);
  else if (focus && picks.empty ())
    settings (area, *focus, doc->masks.at (focus->id));
  if (claim)
    claim->redraw ();
}

void
mask_editor::blending (const instance &op)
{
  auto *bar = _box (body);
  const auto set
      = [this] (float opacity, dt_develop_blend_mode_t mode, float gain)
    {
      const auto *op = item ();
      if (!op)
        return;
      // the first blend adjustment also installs the chosen mask layout
      const bool fresh = !op->coverage && !op->mask_locked;
      const bool start = fresh && !token;
      if (start && !begin ())
        return;
      const bool ok
          = (!fresh
             || change ([this] (tree &t) { focus_one (default_group (t)); }))
            && send (set_blend{ *target, opacity, mode, gain, token });
      if (start)
        end (!ok);
    };
  std::vector<bauhaus::option> choices;
  const bool raw = _sensor (op, *editor.current ());
  using modes = std::span<const blend_option>;
  for (const auto &[rule, label] : raw ? modes (_raw_modes) : modes (_modes))
    choices.push_back ({ int (rule), _ (label) });
  auto *choice = bauhaus::chooser (
      _ ("blend mode"), choices, op.mode & DEVELOP_BLEND_MODE_MASK,
      [this, set, life = std::weak_ptr (binding)] (int n)
        {
          if (life.expired ())
            return;
          if (const auto *current = item ())
            set (current->opacity,
                 dt_develop_blend_mode_t (
                     n | (current->mode & DEVELOP_BLEND_REVERSE)),
                 current->blend_ev);
        },
      DEVELOP_BLEND_NORMAL2);
  gtk_widget_set_hexpand (choice, true);
  gtk_box_append (bar, choice);
  _pressed (button (bar, "object-flip-horizontal-symbolic", _ ("reverse"),
                    [set, op]
                      {
                        set (op.opacity,
                             dt_develop_blend_mode_t (op.mode
                                                      ^ DEVELOP_BLEND_REVERSE),
                             op.blend_ev);
                      }),
            op.mode & DEVELOP_BLEND_REVERSE);
  if (!raw && (op.mode & DEVELOP_BLEND_MODE_MASK) != DEVELOP_BLEND_NORMAL2)
    slider (body, _ ("blend fulcrum"), { -18, 18, .1, 0, 2 }, op.blend_ev,
            [set, op] (double v) { set (op.opacity, op.mode, v); });
  slider (body, _ ("opacity"), { 0, 100, 1, 100, 0, 0, 100, "%" },
          100 * op.opacity,
          [set, op] (double v) { set (v / 100, op.mode, op.blend_ev); });
}

void
mask_editor::branch (GtkBox *box, masks::entry node)
{
  const auto at = node.at;
  const auto &m = editor.current ()->masks.at (at.id);
  const auto *g
      = m.producer == target ? std::get_if<mask_group> (&m.value) : nullptr;
  auto *line = _box (box);
  gtk_widget_set_margin_start (GTK_WIDGET (line),
                               std::min (node.depth, 8) * 8);
  const auto name = at.parent ? _name (at.id, m) : _ ("whole mask");
  if (g)
    button (line,
            collapsed.contains (at.id) ? "pan-end-symbolic"
                                       : "pan-down-symbolic",
            _ ("show group"),
            [this, at]
              {
                if (!collapsed.erase (at.id))
                  collapsed.insert (at.id);
                update ();
              });
  auto *slot = _box (line);
  auto *title = _title (slot, name);
  if (at.parent || g)
    {
      const std::weak_ptr life (binding);
      bind_transfer (
          title,
          [this, life, at, inside = bool (g)] (transfer_payload payload,
                                               std::optional<drop_point>)
            {
              const auto *source = std::get_if<mask_transfer> (&payload);
              if (life.expired () || !source || source->session != editor.id ()
                  || source->instance != target || !dragged
                  || dragged->id != source->mask || *dragged == at
                  || *binding != editor.current ())
                return false;
              const auto before = editor.current ();
              change ([&] (tree &t)
                        { focus_one (t.drop (*dragged, at, inside)); });
              return editor.current () != before;
            },
          [this, life, at] () -> std::optional<transfer_payload>
            {
              if (life.expired () || !at.parent || !item ()
                  || item ()->mask_locked)
                return {};
              dragged = at;
              return mask_transfer{ editor.id (), *target, at.id };
            });
    }
  _pressed (title,
            picks.empty () ? focus == at : std::ranges::contains (picks, at));
  controls.push_back (
      gtk::connect (title, "clicked", [this, at] { select (at); }));
  bind_input (
      GTK_WIDGET (slot),
      { .capture = true,
        .press = [this, at, title, slot, name,
                  life = std::weak_ptr (binding)] (pointer_sample p)
          {
            if (life.expired () || !p.modifiers)
              return false;
            const auto mods = p.modifiers;
            if (mods == (GDK_SHIFT_MASK | GDK_CONTROL_MASK))
              {
                focus_one (at);
                remove ();
              }
            else if (mods == GDK_SHIFT_MASK && at.parent && focus
                     && focus->parent == at.parent)
              {
                if (picks.empty ())
                  picks.push_back (*focus);
                if (!std::erase (picks, at))
                  picks.push_back (at);
                if (picks.size () == 1)
                  focus_one (picks.front ());
                else if (!picks.empty ()
                         && !std::ranges::contains (picks, *focus))
                  focus = picks.front ();
                update ();
              }
            else if (mods == GDK_CONTROL_MASK)
              {
                auto *entry = gtk_entry_new ();
                gtk_editable_set_width_chars (GTK_EDITABLE (entry), 5);
                gtk_widget_set_hexpand (entry, true);
                gtk_editable_set_text (GTK_EDITABLE (entry), name.c_str ());
                gtk_widget_set_visible (title, false);
                gtk_box_insert_child_after (slot, entry, title);
                controls.push_back (gtk::connect (
                    entry, "activate",
                    [this, at, entry]
                      {
                        change (
                            [&] (tree &t)
                              {
                                t.write (at.id).name = gtk_editable_get_text (
                                    GTK_EDITABLE (entry));
                              });
                        update ();
                      }));
                gtk_widget_grab_focus (entry);
              }
            return true;
          } });
  if (g)
    {
      auto *op
          = button (line, "view-grid-symbolic", _operator (g->combine), [] {});
      controls.push_back (gtk::connect (
          op, "clicked",
          [this, op, at]
            {
              std::vector<menu_action> choices;
              for (int i = DT_MASKS_COMBINE_MAXIMUM;
                   i <= DT_MASKS_COMBINE_SCREEN; ++i)
                {
                  const auto rule = dt_masks_combine_t (i);
                  choices.push_back ({ _operator (rule), [this, at, rule]
                                         {
                                           change (
                                               [=] (tree &t)
                                                 { t.combine (at.id, rule); });
                                         } });
                }
              popup_menu (op, std::move (choices));
            }));
    }
  const auto *edge = at.parent && !g
                         ? &std::get<mask_group> (
                                editor.current ()->masks.at (*at.parent).value)
                                .members[at.index]
                         : nullptr;
  const bool inverted = edge ? edge->invert : m.invert,
             enabled = edge ? edge->enabled : m.enabled;
  _pressed (button (line, "object-flip-vertical-symbolic", _ ("invert"),
                    [this, at, inverted]
                      {
                        change (
                            [=] (tree &t)
                              {
                                _properties (t, at, [=] (auto &part)
                                               { part.invert = !inverted; });
                              });
                      }),
            inverted);
  button (line, enabled ? "view-reveal-symbolic" : "view-conceal-symbolic",
          _ ("enable"),
          [this, at, enabled]
            {
              change (
                  [=] (tree &t)
                    {
                      _properties (t, at, [=] (auto &part)
                                     { part.enabled = !enabled; });
                    });
            });
}

void
mask_editor::toolbar (GtkBox *box)
{
  const auto doc = editor.current ();
  auto *line = _box (box);
  const bool nested = mode != tool::brush && focus && focus->parent;
  gtk_widget_set_sensitive (button (line, "user-trash-symbolic",
                                    _ ("delete selection"),
                                    [this] { remove (); }),
                            mode != tool::brush && focus);
  if (nested)
    {
      button (line, "folder-new-symbolic", _ ("wrap in group"),
              [this]
                {
                  change (
                      [this] (tree &t)
                        {
                          focus_one (t.wrap (
                              picks.empty () ? std::vector{ *focus } : picks));
                        });
                });
      if (picks.empty ())
        {
          for (int delta : { 1, -1 })
            button (line, delta > 0 ? "go-up-symbolic" : "go-down-symbolic",
                    delta > 0 ? _ ("move up") : _ ("move down"),
                    [this, delta]
                      {
                        change ([this, delta] (tree &t)
                                  { focus_one (t.move (*focus, delta)); });
                      });
          if (dt::drawing (doc->masks.at (focus->id)))
            button (line, "edit-copy-symbolic", _ ("make independent"),
                    [this]
                      {
                        change ([this] (tree &t)
                                  { focus_one (t.unlink (*focus)); });
                      });
        }
    }
  auto *label = gtk_label_new (
      mode == tool::brush ? _ ("new brush")
      : picks.empty ()
          ? (nested ? _name (focus->id, doc->masks.at (focus->id)).c_str ()
                    : _ ("whole mask"))
          : _ ("selection"));
  gtk_label_set_ellipsize (GTK_LABEL (label), PANGO_ELLIPSIZE_END);
  gtk_widget_set_hexpand (label, true);
  gtk_box_append (line, label);
  menu = button (line, "open-menu-symbolic", _ ("mask layouts"),
                 [this] { presets (); });
  gtk_box_append (box, gtk_separator_new (GTK_ORIENTATION_HORIZONTAL));
  auto *bar = _box (box);
  button (bar, "list-add-symbolic", _ ("add group"),
          [this] { add (mask{ *target, mask_group{} }); });
  auto *source
      = button (bar, "document-open-symbolic", _ ("import mask"), [] {});
  controls.push_back (
      gtk::connect (source, "clicked", [this, source] { sources (source); }));
  _space (bar);
  if (item ()->params.name != "retouch")
    {
      const auto make = [&] (tool kind, const char *label, const char *id)
        {
          auto *w = icon_button (
              label,
              [kind] (const paint_context &p)
                {
                  if (kind == tool::brush)
                    return _brush_icon (p);
                  auto *cr = p.cr;
                  cairo_scale (cr, p.width / 16., p.height / 16.);
                  cairo_set_line_width (cr, 1.25);
                  if (kind == tool::circle || kind == tool::ellipse)
                    {
                      cairo_translate (cr, 8, 8);
                      if (kind == tool::ellipse)
                        cairo_scale (cr, .63, 1);
                      cairo_arc (cr, 0, 0, 6, 0, 2 * std::numbers::pi);
                    }
                  if (kind == tool::path)
                    {
                      cairo_move_to (cr, 1, 15);
                      cairo_curve_to (cr, 3, 6, 18, 11, 13, 1);
                      cairo_move_to (cr, 8, 8);
                      cairo_line_to (cr, 5, 1);
                    }
                  if (kind == tool::gradient)
                    {
                      auto *r = cairo_pattern_create_linear (0, 1, 0, 15);
                      cairo_pattern_add_color_stop_rgb (r, 0, 1, 1, 1);
                      cairo_pattern_add_color_stop_rgb (r, 1, 0, 0, 0);
                      cairo_set_source (cr, r);
                      cairo_rectangle (cr, 1, 1, 14, 14);
                      cairo_fill (cr);
                      cairo_pattern_destroy (r);
                    }
                  cairo_stroke (cr);
                });
          gtk_widget_add_css_class (w, "flat");
          gtk_widget_set_name (w, id);
          controls.push_back (gtk::connect (
              w, "clicked",
              [this, kind, w]
                {
                  if (kind == tool::brush)
                    brush_panel.repeat = masks::continuous_drawing (w);
                  use (mode == kind ? tool::pan : kind);
                }));
          gtk_box_append (bar, w);
          _pressed (w, kind == mode);
        };
      make (tool::path, _ ("add path"), "mask-path");
      make (tool::brush, _ ("add brush"), "mask-brush");
      make (tool::circle, _ ("add circle"), "mask-circle");
      make (tool::ellipse, _ ("add ellipse"), "mask-ellipse");
      make (tool::gradient, _ ("add gradient"), "mask-gradient");
      if (!_sensor (*item (), *editor.current ()))
        object_button (bar);
    }
  if (_sensor (*item (), *editor.current ()))
    return;
  auto *channels = _box (box);
  _space (channels);
  const auto lab = operation (item ()->params.name).model == color_model::lab;
  for (auto c :
       { mask_channel::gray, mask_channel::red, mask_channel::green,
         mask_channel::blue, mask_channel::jz, mask_channel::cz,
         mask_channel::hz, mask_channel::lab_l, mask_channel::lab_a,
         mask_channel::lab_b, mask_channel::chroma, mask_channel::lab_hue })
    if ((c >= mask_channel::lab_l) == lab)
      {
        auto *w = gtk_button_new_with_label (_channel (c));
        gtk_widget_set_name (
            w, std::format ("mask-channel-{}", _channel (c)).c_str ());
        gtk_widget_add_css_class (w, "flat");
        gtk_widget_add_css_class (w, "image-button");

        auto *slot = _box (channels);
        gtk_box_append (slot, w);
        bind_input (
            GTK_WIDGET (slot),
            { .capture = true,
              .press
              = [this, life = std::weak_ptr (binding), c] (pointer_sample p)
                {
                  if (life.expired () || !p.modifiers)
                    return false;
                  if (p.modifiers == GDK_SHIFT_MASK)
                    {
                      const channel_view next{ *target, guide::input, c };
                      if (channel != next && !enable_mask (true))
                        return true;
                      channel = channel == next ? std::nullopt
                                                : std::optional (next);
                      take_canvas ();
                      update ();
                    }
                  return true;
                } });
        _pressed (w, channel && channel->component == c);
        controls.push_back (gtk::connect (w, "clicked",
                                          [this, c]
                                            {
                                              parametric p;
                                              p.component = c;
                                              add (mask{ *target, p });
                                              use (tool::pan);
                                            }));
      }
}

void
mask_editor::cancel ()
{
  reset_opacity ();
  resizing.cancel ();
  end (true);
  clear_object ();
  _cancel_job (picked);
  _cancel_job (imported);
  armed.reset ();
  mode = tool::pan;
  channel.reset ();
  start.reset ();
  cursor.reset ();
  path = {};
  sharp.clear ();
  overlay = false;
  suppress = false;
  empty_hint.reset ();
  hide_hint = {};
  brush_panel.feedback = {};
  claim.reset ();
}

void
mask_editor::use (tool next)
{
  reset_opacity ();
  resizing.cancel ();
  end (true);
  clear_object ();
  _cancel_job (picked);
  _cancel_job (imported);
  if (next != tool::pick)
    {
      channel.reset ();
      armed.reset ();
    }
  path = {};
  sharp.clear ();
  start.reset ();
  mode = next;
  if (claim)
    claim->hint ("");
  take_canvas ();
  update ();
}

void
mask_editor::hint (const canvas_frame &frame) const
{
  const auto *op = item ();
  if (!op || op->mask_locked || !binding || *binding != editor.current ())
    return claim->hint ("");
  switch (mode)
    {
    case tool::pan:
    case tool::pick:
      return claim->hint ("");
    case tool::path:
      return claim->hint (path.knots.size () < 3
                              ? _ ("<b>add node</b>: click, <b>add sharp "
                                   "node</b>: ctrl+click\n"
                                   "<b>cancel</b>: right-click")
                              : _ ("<b>add node</b>: click, <b>add sharp "
                                   "node</b>: ctrl+click\n"
                                   "<b>finish path</b>: right-click"));
    case tool::object:
      return claim->hint (
          _ ("<b>add</b>: click, <b>subtract</b>: shift+click, "
             "<b>clear</b>: ctrl+shift+click, <b>apply</b>: right-click"));
    case tool::brush:
    case tool::circle:
    case tool::ellipse:
    case tool::gradient:
      {
        g_autofree char *text = g_strdup_printf (
            mode == tool::brush
                ? _ ("<b>size</b>: scroll, <b>hardness</b>: shift+scroll\n"
                     "<b>opacity</b>: ctrl+scroll (%d%%), <b>rotate</b>: "
                     "ctrl+drag")
            : mode == tool::gradient ? _ ("<b>curvature</b>: scroll, "
                                          "<b>compression</b>: shift+scroll\n"
                                          "<b>rotation</b>: click+drag, "
                                          "<b>opacity</b>: ctrl+scroll (%d%%)")
            : mode == tool::ellipse ? _ ("<b>size</b>: scroll, <b>fade-out "
                                         "border</b>: shift+scroll\n"
                                         "<b>rotation</b>: ctrl+shift+scroll, "
                                         "<b>opacity</b>: ctrl+scroll (%d%%)")
                                    : _ ("<b>size</b>: scroll, <b>fade-out "
                                         "border</b>: shift+scroll\n"
                                         "<b>opacity</b>: ctrl+scroll (%d%%)"),
            int (std::lround (defaults.opacity * 100)));
        return claim->hint (text);
      }
    case tool::edit:
      break;
    }
  if (!focus)
    return claim->hint ("");
  const auto &doc = *editor.current ();
  const auto &part = doc.masks.at (focus->id);
  const auto shape = dt::drawing (part);
  const auto stage = frame.project (part.producer);
  if (!shape || !stage)
    return claim->hint ("");
  const auto hit = masks::locate (*shape, { *stage, frame.map }, *cursor);
  if (!hit)
    return claim->hint ("");
  using enum masks::grip;
  if (hit->part == node)
    return claim->hint (
        _ ("<b>move node</b>: drag, <b>remove node</b>: right-click\n"
           "<b>switch smooth/sharp mode</b>: ctrl+click"));
  if (hit->part == inward || hit->part == outward)
    return claim->hint (_ (
        "<b>node curvature</b>: drag, <b>move single handle</b>: shift+drag, "
        "<b>reset curvature</b>: right-click"));
  if (hit->part == segment)
    return claim->hint (_ ("<b>move</b>: drag, <b>add node</b>: shift+click"));
  if (hit->part == rotate)
    return claim->hint (_ ("<b>rotate</b>: drag"));
  const auto opacity
      = focus->parent
            ? std::get<mask_group> (doc.masks.at (*focus->parent).value)
                  .members[focus->index]
                  .opacity
            : part.opacity;
  const auto *s = std::get_if<stroke> (&*shape);
  g_autofree char *text = g_strdup_printf (
      s && s->closed ? _ ("<b>grow/shrink</b>: scroll, <b>resize</b>: "
                          "ctrl+shift+scroll\n"
                          "<b>fade-out border</b>: shift+scroll, "
                          "<b>opacity</b>: ctrl+scroll (%d%%), "
                          "<b>rotate</b>: ctrl+drag")
      : s ? _ ("<b>size</b>: scroll, <b>hardness</b>: shift+scroll\n"
               "<b>opacity</b>: ctrl+scroll (%d%%), <b>rotate</b>: "
               "ctrl+drag")
      : std::holds_alternative<gradient> (*shape)
          ? _ ("<b>compression</b>: shift+scroll, <b>rotate</b>: ctrl+drag, "
               "<b>opacity</b>: ctrl+scroll (%d%%)")
          : _ ("<b>size</b>: scroll, <b>fade-out border</b>: shift+scroll\n"
               "<b>opacity</b>: ctrl+scroll (%d%%)"),
      int (opacity * 100));
  claim->hint (text);
}

void
mask_editor::take_canvas ()
{
  if (claim && claim->active ())
    {
      claim->render ();
      claim->redraw ();
      return;
    }
  claim = claim_canvas (
      canvas,
      { .drag = [this] (drag_phase phase, pointer_sample p,
                        const canvas_frame &f) { return drag (phase, p, f); },
        .hover =
            [this] (std::optional<pointer_sample> p, const canvas_frame &frame)
          {
            cursor
                = p ? std::optional (pixel_point{ p->x, p->y }) : std::nullopt;
            if (cursor)
              hint (frame);
            gtk_widget_queue_draw (canvas);
          },
        .scroll
        = [this] (pointer_sample p, double, double dy,
                  const canvas_frame &frame) { return scroll (p, dy, frame); },
        .secondary = [this] (pointer_sample p, const canvas_frame &f)
          { secondary (p, f); },
        .overlay
        = [this] (GtkSnapshot *s, const canvas_frame &f) { draw (s, f); },
        .key =
            [this] (tool_key key)
          {
            if (key == tool_key::cancel && mode == tool::brush)
              {
                use (tool::edit);
                return true;
              }
            if (key == tool_key::accept && mode == tool::object)
              {
                apply_object ();
                return true;
              }
            if (key == tool_key::accept && mode == tool::path)
              {
                close_path ();
                return true;
              }
            return false;
          },
        .view =
            [this] (render_options &o)
          {
            if (const auto *op = item ())
              {
                if (suppress && op->enabled && mask_active (*op))
                  o.suppress_mask = op->id;
                if (overlay && op->coverage)
                  {
                    o.plane = op->coverage;
                    o.show_mask = true;
                  }
                if (channel && find_instance (*editor.current (), channel->id))
                  {
                    o.channel = channel;
                    o.false_color = false_color;
                  }
              }
          },
        .ended =
            [this]
          {
            cancel ();
            update ();
          },
        .extend =
            [this] (canvas_limits &limits, const canvas_frame &frame)
          {
            if (!item () || item ()->mask_locked || mode == tool::pan
                || mode == tool::object || mode == tool::pick)
              return;
            if (mode != tool::edit)
              limits = { .65, .65, .65, .65 };
            if (mode == tool::path)
              {
                if (!path.knots.empty ())
                  if (const auto stage
                      = project_control (frame, editor, *target))
                    masks::include_handles (limits, path, *stage,
                                            frame.map.bounds);
                return;
              }
            const auto doc = editor.current ();
            for (const auto &node : masks::rows (*doc, item ()->coverage))
              {
                if (solo && node.at != (active ? active->at : focus))
                  continue;
                const auto &part = doc->masks.at (node.at.id);
                if (const auto shape = dt::drawing (part))
                  if (const auto stage = frame.project (part.producer))
                    masks::include_handles (limits, *shape, *stage,
                                            frame.map.bounds);
              }
          },
        .finish_pen_stroke = [this] { return mode == tool::brush; } });
}

void
mask_editor::close_path ()
{
  if (path.knots.size () >= 3)
    {
      path.closed = true;
      for (std::size_t i = 0; i < path.knots.size (); ++i)
        if (!sharp.contains (i))
          masks::smooth (path, i);
      add (mask{ *target, path }, defaults.opacity);
      use (tool::edit);
    }
  else
    use (tool::pan);
}

std::optional<masks::coordinates>
mask_editor::drawing_view (const canvas_frame &frame,
                           instance_id producer) const
{
  auto stage = mode == tool::edit ? frame.project (producer)
                                  : project_control (frame, editor, producer);
  if (!stage || !same_control_input (frame, editor, producer))
    return {};
  return masks::coordinates{ std::move (*stage), frame.map };
}

bool
mask_editor::drag (drag_phase phase, pointer_sample p,
                   const canvas_frame &frame)
{
  const pixel_point pos{ p.x, p.y };
  if (phase == drag_phase::cancel)
    {
      if (mode == tool::path)
        use (tool::pan);
      else if (mode == tool::object)
        object.press.reset ();
      else if (mode == tool::brush && claim && claim->active ())
        use (tool::edit);
      else
        end (true);
      start.reset ();
      return true;
    }
  if (mode == tool::pan || !item () || item ()->mask_locked
      || (phase == drag_phase::begin
          && (!binding || *binding != editor.accepted ())))
    return false;
  if (mode == tool::object)
    {
      const auto view = drawing_view (frame, *target);
      if (!view)
        {
          object.press.reset ();
          return phase != drag_phase::begin;
        }
      if (phase == drag_phase::begin)
        object.press = view->normalize (pos);
      else if (phase == drag_phase::end)
        {
          if (const auto point = std::exchange (object.press, {}))
            object_point (*point, p.modifiers);
        }
      return true;
    }
  if (mode == tool::pick)
    {
      if (phase == drag_phase::begin)
        start = pos;
      cursor = pos;
      if (phase == drag_phase::end && start)
        {
          pick (pos, frame);
          start.reset ();
        }
      claim->redraw ();
      return true;
    }
  std::optional<masks::coordinates> view;
  if (phase == drag_phase::begin)
    {
      resizing.cancel ();
      if (mode == tool::path)
        {
          const auto space = drawing_view (frame, *target);
          if (!space)
            return false;
          const auto origin = space->normalize (pos);
          if (path.knots.size () >= 3)
            {
              const auto first = space->project (path.knots.front ().point);
              if (std::hypot (first.x - p.x, first.y - p.y) < 8)
                {
                  close_path ();
                  return true;
                }
            }
          if (p.modifiers & GDK_CONTROL_MASK)
            sharp.insert (path.knots.size ());
          path.knots.push_back ({ origin, .05f, 0 });
          claim->redraw ();
          return true;
        }
      const auto current = editor.accepted ();
      tree t (*current, *item (), last_id);
      if (mode == tool::edit)
        {
          if (!item ()->blend_enabled)
            return false;
          auto list = masks::rows (*current, item ()->coverage);
          if (focus)
            std::ranges::stable_partition (list, [this] (const auto &n)
                                             { return n.at == *focus; });
          for (const auto &node : list)
            {
              if (solo && focus && *focus != node.at)
                continue;
              const auto &part = t.read (node.at.id);
              auto shape = dt::drawing (part);
              if (!shape)
                continue;
              view = drawing_view (frame, part.producer);
              if (!view)
                continue;
              auto hit = masks::locate (*shape, *view, pos);
              if (!hit)
                continue;
              const auto point = view->normalize (pos);
              hit = masks::press (*shape, *hit, point, p.modifiers);
              t.write (node.at.id);
              active = drawing{ point,   std::move (*shape),   *hit,
                                node.at, std::move (t.change), p.modifiers };
              break;
            }
          if (!active)
            return false;
        }
      else
        {
          view = drawing_view (frame, *target);
          if (!view)
            return false;
          const auto origin = view->normalize (pos);
          const auto at = t.add (destination (t), mask{ *target, 1.f });
          t.edge (at).opacity = defaults.opacity;
          active
              = drawing{ origin, initial_shape (origin), { masks::grip::body },
                         at,     std::move (t.change),   p.modifiers };
        }
      if (!begin ())
        {
          active.reset ();
          return false;
        }
    }
  if (!active)
    return false;
  auto &d = *active;
  auto &part = d.changes.changes.at (d.at.id);
  if (phase != drag_phase::begin)
    view = drawing_view (frame, part.producer);
  if (!view)
    {
      end (true);
      return true;
    }
  const auto point
      = phase == drag_phase::begin ? d.origin : view->normalize (pos);
  const auto bounds = view->stage.bounds;
  const float side = std::min (bounds.width, bounds.height);
  const float x = (point.x - d.origin.x) * bounds.width / side,
              y = (point.y - d.origin.y) * bounds.height / side;
  if (mode == tool::brush)
    {
      auto &line = std::get<stroke> (d.shape);
      if (phase == drag_phase::end)
        line = defaults.tip.finish (line);
      else
        {
          d.pressure = p.pressure;
          line.knots.push_back (defaults.tip.sample (point, d.pressure));
        }
    }
  auto shape = d.shape;
  if (mode == tool::edit)
    masks::drag (shape, d.grip, bounds, d.origin, point, d.mods);
  else if (mode == tool::gradient && (x || y))
    std::get<gradient> (shape).angle = std::atan2 (x, -y);
  else if (auto *e = std::get_if<ellipse> (&shape); e && (x || y))
    {
      if (mode == tool::circle)
        e->rx = e->ry = std::hypot (x, y);
      else
        {
          const auto c = std::cos (e->angle), s = std::sin (e->angle);
          e->rx = std::max (.001f, std::abs (c * x + s * y));
          e->ry = std::max (.001f, std::abs (c * y - s * x));
        }
    }
  _assign (part, shape);
  d.changes.drag = token;
  const bool ok = send (d.changes);
  if (phase == drag_phase::end || !ok)
    {
      if (ok)
        focus_one (d.at);
      const bool repeat = mode == tool::brush ? brush_panel.repeat
                                              : d.mods & GDK_CONTROL_MASK;
      end (!ok);
      if (ok && mode != tool::edit)
        reset_opacity ();
      if (!repeat)
        mode = tool::edit;
    }
  return true;
}

void
mask_editor::secondary (pointer_sample p, const canvas_frame &frame)
{
  if (!item () || item ()->mask_locked)
    return;
  if (mode == tool::object)
    {
      apply_object ();
      return;
    }
  if (mode == tool::path)
    {
      close_path ();
      return;
    }
  if (mode != tool::edit || !focus || !binding
      || *binding != editor.accepted ())
    {
      use (tool::pan);
      return;
    }
  const auto &part = editor.current ()->masks.at (focus->id);
  auto shape = dt::drawing (part);
  const auto where = drawing_view (frame, part.producer);
  if (!where || !shape)
    return;
  const auto hit = masks::locate (*shape, *where, { p.x, p.y });
  if (hit)
    {
      if (auto *s = std::get_if<stroke> (&*shape);
          s && masks::erase (*s, *hit))
        change ([&] (tree &t) { _assign (t.write (focus->id), *shape); });
      else if (hit->part == masks::grip::body)
        remove ();
    }
}

void
mask_editor::resize (const stroke &shape, pixel_rect bounds, int value,
                     bool relative)
{
  if (!binding || *binding != editor.accepted () || editor.dragging ()
      || item ()->mask_locked)
    return;
  const auto at = *focus;
  resizing.request (
      workers, at.id.value, shape, bounds, resize_options, value, relative,
      [this, at, id = target,
       doc = editor.accepted ()] (const std::optional<stroke> &next)
        {
          if (focus != at || target != id || editor.current () != doc
              || !binding || *binding != doc || token || item ()->mask_locked)
            return false;
          if (!next)
            {
              gtk_label_set_text (
                  error,
                  _ ("shrink amount too large: the path would disappear"));
              gtk_widget_set_visible (GTK_WIDGET (error), true);
              update ();
              return false;
            }
          update ();
          return change ([&] (tree &t) { t.write (at.id).value = *next; });
        });
}

void
mask_editor::brush_controls (GtkBox *box)
{
  auto *controls = _controls_box (box);
  const auto life = std::weak_ptr (binding);
  const auto percent = [&] (const char *label, double &value, double min,
                            double max, const char *tooltip)
    {
      const auto shown = 100 * std::max (min, value);
      auto *w = bauhaus::slider (
          label,
          { 100 * min, 100 * max, 0, shown, 0, 100 * min, 100 * max, "%" },
          shown,
          [this, life, &value] (drag_phase phase, double v)
            {
              if (life.expired () || phase == drag_phase::begin)
                return;
              value = v / 100;
              if (phase == drag_phase::end)
                shape_settings (true);
              gtk_widget_queue_draw (canvas);
            });
      gtk_widget_set_tooltip_text (w, tooltip);
      gtk_box_append (controls, w);
      return w;
    };
  brush_panel.opacity
      = percent (_ ("opacity"), defaults.opacity, 0, 1,
                 _ ("opacity of the next shape, before it is placed"));
  brush_panel.size = percent (
      _ ("size"), defaults.tip.radius, .0001, 1,
      _ ("width of the next brush stroke -- same as scrolling on canvas"));
  brush_panel.hardness = percent (
      _ ("hardness"), defaults.tip.hardness, .0001, 1,
      _ ("hardness of the next brush stroke -- same as shift+scrolling "
         "on canvas"));
  const auto choice =
      [&]<typename T> (const setting<int> &key, T &value, const char *tooltip)
    {
      std::vector<bauhaus::option> items;
      for (const auto &item : key.choices)
        items.push_back ({ item.value, _ (item.label) });
      auto *w = bauhaus::chooser (
          _ (key.label), items, int (value),
          [this, life, &key, &value] (int n)
            {
              if (life.expired ())
                return;
              value = T (n);
              if (preferences)
                preferences->set (key, n);
            },
          key.initial);
      gtk_widget_set_name (w, key.key);
      gtk_widget_set_tooltip_text (w, tooltip);
      gtk_box_append (controls, w);
    };
  if (have_pen_pressure (canvas))
    choice (masks::pressure_sensitivity, defaults.tip.pressure,
            _ ("off ignores pen pressure\nrelative pressure multiplies the "
               "current setting"
               "\nabsolute pressure replaces it"));
  choice (masks::smoothing, defaults.tip.smoothing,
          _ ("stronger smoothing leads to fewer nodes and easier editing but "
             "with lower accuracy"));
  auto *panel = GTK_WIDGET (controls);
  gtk::each_frame (
      panel,
      [panel]
        {
          if (!gtk_widget_get_height (panel))
            return true;
          if (auto *viewport
              = gtk_widget_get_ancestor (panel, GTK_TYPE_VIEWPORT))
            gtk_viewport_scroll_to (GTK_VIEWPORT (viewport), panel, nullptr);
          return false;
        });
}

void
mask_editor::shape_settings (bool save)
{
  const auto sync = [&] (double &value, const setting<double> &key)
    {
      if (!save)
        value = preferences ? preferences->get (key) : key.initial;
      else if (preferences)
        preferences->set (key, value);
    };
  const auto circle = "plugins/darkroom/masks/circle";
  const auto oval = "plugins/darkroom/masks/ellipse";
  const auto brush = "plugins/darkroom/masks/brush";
  const auto grad = "plugins/darkroom/masks/gradient";
  auto &d = defaults;
  sync (d.opacity, { "plugins/darkroom/masks", "opacity", "", 1, 0, 1 });
  sync (d.radius, { circle, "size", "", .05, .0005, 1 });
  sync (d.border, { circle, "border", "", .05, .0005, 1 });
  sync (d.major, { oval, "radius_a", "", .05, .001, 1 });
  sync (d.minor, { oval, "radius_b", "", .03535, .00001, 1 });
  sync (d.fade, { oval, "border", "", .05, .001, 1 });
  sync (d.angle, { oval, "rotation", "", 90, 0, 360 });
  sync (d.tip.radius, { brush, "border", "", .05, .00005, 1 });
  sync (d.tip.hardness, { brush, "hardness", "", .66, .0001, 1 });
  if (preferences && !save)
    masks::read_brush_settings (d.tip, *preferences);
  sync (d.compression, { grad, "compression", "", .5, .0008, 1 });
  sync (d.curvature, { grad, "curvature", "", 0, -2, 2 });
}

void
mask_editor::reset_opacity ()
{
  if (!defaults.sticky && defaults.opacity != 1)
    {
      defaults.opacity = 1;
      shape_settings (true);
    }
}

drawn_shape
mask_editor::initial_shape (mask_point origin) const
{
  const auto &d = defaults;
  if (mode == tool::circle)
    return ellipse{ origin, float (d.radius), float (d.radius), 0,
                    float (d.border) };
  if (mode == tool::ellipse)
    return ellipse{ origin, float (d.major), float (d.minor),
                    float (d.angle * std::numbers::pi / 180), float (d.fade) };
  if (mode == tool::gradient)
    return gradient{ origin, 0, float (d.compression), float (d.curvature) };
  return stroke{ .knots = {}, .linear_falloff = true };
}

bool
mask_editor::adjust_shape (GdkModifierType modifiers, bool up)
{
  if (mode == tool::pan || mode == tool::pick)
    return false;
  auto &d = defaults;
  const auto scale = [up] (double &v, double lower, double upper)
    { v = std::clamp (up ? v / .97 : v * .97, lower, upper); };
  if (modifiers == GDK_CONTROL_MASK)
    {
      d.opacity = std::clamp (d.opacity + (up ? .05 : -.05), .05, 1.);
      if (active)
        std::get<mask_group> (
            active->changes.changes.at (*active->at.parent).value)
            .members.at (active->at.index)
            .opacity = d.opacity;
    }
  else if (mode == tool::brush && (!modifiers || modifiers == GDK_SHIFT_MASK))
    {
      const bool hardness = modifiers == GDK_SHIFT_MASK;
      d.tip.adjust (hardness, up);
      g_autofree char *text
          = hardness
                ? g_strdup_printf (_ ("hardness: %3.2f%%"),
                                   d.tip.hardness * 100)
                : g_strdup_printf (_ ("size: %3.2f%%"), d.tip.radius * 200);
      brush_panel.text = text;
      brush_panel.feedback
          = gtk::after (1500, [this] { gtk_widget_queue_draw (canvas); });
      if (active)
        {
          auto &last = std::get<stroke> (active->shape).knots.back ();
          last = d.tip.sample (last.point, active->pressure);
        }
    }
  else if (mode == tool::path)
    return false;
  else if (modifiers == (GDK_SHIFT_MASK | GDK_CONTROL_MASK)
           && mode == tool::ellipse)
    d.angle = std::fmod (d.angle + (up ? 9 : -9) + 360, 360.);
  else if (modifiers == GDK_SHIFT_MASK)
    {
      if (mode == tool::circle)
        scale (d.border, .0005, 1);
      if (mode == tool::ellipse)
        scale (d.fade, .001, 1);
      if (mode == tool::gradient)
        d.compression
            = std::min (1., std::max (.001, d.compression) * (up ? 1.25 : .8));
    }
  else if (!modifiers)
    {
      if (mode == tool::circle)
        scale (d.radius, .0005, 1);
      if (mode == tool::ellipse)
        {
          const auto old = d.major;
          scale (d.major, .001, 1);
          d.minor = std::clamp (d.minor * (d.major / old), .00001, 1.);
        }
      if (mode == tool::gradient)
        d.curvature = std::clamp (d.curvature + (up ? .01 : -.01), -2., 2.);
    }
  shape_settings (true);
  if (mode == tool::brush)
    {
      // a live gesture holds the editor binding until release
      if (brush_panel.opacity)
        bauhaus::set_value (brush_panel.opacity.get (), 100 * d.opacity);
      if (brush_panel.size)
        bauhaus::set_value (brush_panel.size.get (),
                            100 * std::max (.0001, d.tip.radius));
      if (brush_panel.hardness)
        bauhaus::set_value (brush_panel.hardness.get (), 100 * d.tip.hardness);
    }
  return true;
}

bool
mask_editor::scroll (pointer_sample p, double dy, const canvas_frame &frame)
{
  if (!dy || !item () || item ()->mask_locked)
    return false;
  if (mode == tool::object)
    return object_scroll (p, dy);
  if (preferences && preferences->get (masks::scroll_down))
    dy = -dy;
  if (mode != tool::edit)
    {
      if (!adjust_shape (p.modifiers, dy < 0))
        return false;
      cursor = { p.x, p.y };
      hint (frame);
      claim->redraw ();
      return true;
    }
  if (!focus || token || !binding || *binding != editor.accepted ())
    return false;
  const auto &part = editor.current ()->masks.at (focus->id);
  auto shape = dt::drawing (part);
  const auto view = drawing_view (frame, part.producer);
  if (!view || !shape || !masks::locate (*shape, *view, { p.x, p.y }))
    return false;
  const auto *s = std::get_if<stroke> (&*shape);
  if (s && s->closed && !(p.modifiers & (GDK_CONTROL_MASK | GDK_SHIFT_MASK)))
    {
      resize (*s, view->stage.bounds,
              dy < 0 ? resize_options.step : -resize_options.step, true);
      return true;
    }
  resizing.cancel ();
  const auto factor = std::pow (.97, dy);
  change (
      [&] (tree &t)
        {
          if (p.modifiers == GDK_CONTROL_MASK)
            _properties (t, *focus,
                         [&] (auto &member)
                           {
                             member.opacity = std::clamp (
                                 float (member.opacity - .05 * dy), 0.f, 1.f);
                           });
          else
            {
              if (p.modifiers == GDK_SHIFT_MASK)
                masks::softness (*shape, factor);
              else if (s && s->closed)
                masks::scale_path (std::get<stroke> (*shape), factor);
              else
                scale_shape (*shape, view->stage.bounds, factor);
              _assign (t.write (focus->id), *shape);
            }
        });
  return true;
}

void
mask_editor::empty_notice (GtkSnapshot *snapshot, const canvas_frame &frame)
{
  if (!overlay || !primary->current (frame.image->id)
      || frame.image->request->closure.root != editor.current ())
    return;
  if (frame.image->frame->mask_displayed || frame.image->frame->channel)
    {
      empty_hint.reset ();
      return;
    }
  const auto *op = item ();
  const auto current
      = std::pair{ unsigned (op->mode & DEVELOP_BLEND_MODE_MASK),
                   op->opacity };
  if (current != empty_hint)
    {
      empty_hint = current;
      hide_hint
          = gtk::after (1500, [this] { gtk_widget_queue_draw (canvas); });
    }
  if (!hide_hint)
    return;
  const auto &choice = *std::ranges::find_if (
      _modes,
      [&] (const auto &v) { return unsigned (v.first) == current.first; });
  g_autofree char *text = g_strdup_printf (
      _ ("the mask is empty - blend mode %s - blend opacity %.0f%%"),
      _ (choice.second), current.second * 100);
  notice (snapshot, text);
}

void
mask_editor::notice (GtkSnapshot *snapshot, const char *text)
{
  g_autoptr (PangoLayout) layout
      = gtk_widget_create_pango_layout (canvas, text);
  g_autoptr (PangoAttrList) style = pango_attr_list_new ();
  pango_attr_list_insert (style, pango_attr_weight_new (PANGO_WEIGHT_BOLD));
  pango_layout_set_attributes (layout, style);
  const auto width = std::max (1, gtk_widget_get_width (canvas) - 36);
  int natural;
  pango_layout_get_pixel_size (layout, &natural, nullptr);
  if (natural > width)
    pango_layout_set_width (layout, width * PANGO_SCALE);
  pango_layout_set_alignment (layout, PANGO_ALIGN_CENTER);
  int w, h;
  pango_layout_get_pixel_size (layout, &w, &h);
  const float x = .5f * (gtk_widget_get_width (canvas) - w), y = 8;
  const auto area
      = GRAPHENE_RECT_INIT (x - 8, y - 4, float (w + 16), float (h + 8));
  auto *cr = gtk_snapshot_append_cairo (snapshot, &area);
  cairo_set_source_rgba (cr, 0, 0, 0, .4);
  cairo_paint (cr);
  cairo_set_source_rgb (cr, 1, 1, 1);
  cairo_move_to (cr, x, y);
  pango_cairo_show_layout (cr, layout);
  cairo_destroy (cr);
}

void
mask_editor::draw (GtkSnapshot *snapshot, const canvas_frame &frame)
{
  if (!item ())
    return;
  if (brush_panel.feedback)
    notice (snapshot, brush_panel.text.c_str ());
  else
    empty_notice (snapshot, frame);
  if (item ()->mask_locked || mode == tool::pan)
    return;
  const auto rect
      = GRAPHENE_RECT_INIT (0, 0, float (gtk_widget_get_width (canvas)),
                            float (gtk_widget_get_height (canvas)));
  auto *cr = gtk_snapshot_append_cairo (snapshot, &rect);
  const auto doc = editor.current ();
  if (mode == tool::pick)
    {
      if (start && cursor)
        {
          cairo_rectangle (cr, start->x, start->y, cursor->x - start->x,
                           cursor->y - start->y);
          paint_trace (cr);
        }
    }
  else if (mode == tool::object)
    draw_object (cr, frame);
  else if (mode == tool::path)
    {
      const auto where = project_control (frame, editor, *target);
      if (where && !path.knots.empty ())
        {
          for (const auto &k : path.knots)
            {
              auto pt = frame.map.forward (where->forward (k.point));
              cairo_line_to (cr, pt.x, pt.y);
            }
          if (cursor)
            cairo_line_to (cr, cursor->x, cursor->y);
          paint_trace (cr);
          masks::paint_handles (cr, path, { *where, frame.map }, cursor);
        }
    }
  else if (mode == tool::brush)
    {
      if (const auto view = drawing_view (frame, *target))
        {
          if (active)
            masks::paint_brush (cr, std::get<stroke> (active->shape), *view);
          else if (cursor)
            {
              const mask_knot tip{ view->normalize (*cursor),
                                   defaults.tip.effective_radius (),
                                   float (defaults.tip.hardness),
                                   float (defaults.opacity) };
              masks::paint_brush (cr, stroke{ { tip } }, *view);
            }
        }
    }
  else
    for (const auto &node : masks::rows (*doc, item ()->coverage))
      {
        const auto &part = doc->masks.at (node.at.id);
        const bool selected
            = active ? node.at == active->at : focus == node.at;
        if (!selected && solo)
          continue;
        const auto where = frame.project (part.producer);
        const auto shape = dt::drawing (part);
        if (where && shape)
          {
            trace_shape (cr, *shape, *where, frame.map);
            paint_trace (cr, selected ? 1 : .5);
            if (selected)
              masks::paint_handles (cr, *shape, { *where, frame.map }, cursor);
          }
      }
  if (cursor && !active
      && (mode == tool::circle || mode == tool::ellipse
          || mode == tool::gradient))
    if (const auto where = project_control (frame, editor, *target))
      {
        const auto origin
            = masks::coordinates{ *where, frame.map }.normalize (*cursor);
        auto shape = initial_shape (origin);
        trace_shape (cr, shape, *where, frame.map);
        if (auto *e = std::get_if<ellipse> (&shape))
          {
            e->rx += e->border;
            e->ry += e->border;
            trace_shape (cr, shape, *where, frame.map);
          }
        paint_trace (cr);
      }
  cairo_destroy (cr);
}

void
mask_editor::settings (GtkBox *box, row at, const mask &part)
{
  const auto *edge
      = at.parent
                && (part.producer != target
                    || !std::holds_alternative<mask_group> (part.value))
            ? &std::get<mask_group> (
                   editor.current ()->masks.at (*at.parent).value)
                   .members[at.index]
            : nullptr;
  slider (box, _ ("opacity"), { 0, 100, .01, 100, 2, 0, 100, "%" },
          100 * (edge ? edge->opacity : part.opacity),
          [this, at] (double v)
            {
              change (
                  [=] (tree &t)
                    {
                      _properties (t, at,
                                   [=] (auto &m) { m.opacity = v / 100; });
                    });
            });
  if (const auto *g = std::get_if<mask_group> (&part.value))
    preset_notes (box, *g);
  if (const auto *p = std::get_if<parametric> (&part.value))
    parametric_panel (box, at, *p);
  if (const auto shape = dt::drawing (part))
    shape_controls (box, *shape);
  const auto &r = edge ? edge->refine : part.refine;
  const auto modify = [this, at] (auto fn)
    {
      change ([&] (tree &t)
                { _properties (t, at, [&] (auto &m) { fn (m.refine); }); });
    };
  auto *expander = gtk_expander_new (_ ("refinements"));
  auto *controls_box = GTK_BOX (gtk_box_new (GTK_ORIENTATION_VERTICAL, 1));
  gtk_expander_set_child (GTK_EXPANDER (expander), GTK_WIDGET (controls_box));
  gtk_expander_set_expanded (GTK_EXPANDER (expander), true);
  gtk_box_append (box, expander);
  const auto control = [&] (const char *label, float refinement::*field,
                            bauhaus::limits limits, double factor = 1.)
    {
      slider (
          controls_box, label, limits, factor * (r.*field),
          [modify, field, factor] (double v)
            { modify ([&] (auto &r) { r.*field = float (v / factor); }); });
    };
  const bauhaus::limits percent{ -100, 100, 1, 0, 0, -100, 100, "%" };
  if (_sensor (*item (), *editor.current ()))
    {
      control (_ ("blurring radius"), &refinement::blur,
               { 0, 1000, .1, 0, 1, 0, 100, " px" });
      return;
    }
  if (original->facts.mosaic () || r.details)
    control (_ ("details threshold"), &refinement::details, percent, 100);
  auto *guide = bauhaus::chooser (
      _ ("feathering guide"), { { 0, _ ("input") }, { 1, _ ("output") } },
      int (r.from),
      [life = std::weak_ptr (binding), modify] (int index)
        {
          if (!life.expired ())
            modify ([index] (auto &r) { r.from = dt::guide (index); });
        },
      0);
  gtk_box_append (controls_box, guide);
  control (_ ("feathering radius"), &refinement::feather,
           { 0, 1000, .1, 0, 1, 0, 250, " px" });
  control (_ ("blurring radius"), &refinement::blur,
           { 0, 1000, .1, 0, 1, 0, 100, " px" });
  auto *order = bauhaus::chooser (
      _ ("order"), { { 0, _ ("blur first") }, { 1, _ ("feather first") } },
      r.feather_first,
      [life = std::weak_ptr (binding), modify] (int index)
        {
          if (!life.expired ())
            modify ([index] (auto &r) { r.feather_first = index; });
        },
      1);
  gtk_box_append (controls_box, order);
  control (_ ("mask brightness"), &refinement::brightness, percent, 100);
  control (_ ("mask contrast"), &refinement::contrast, percent, 100);
}

void
mask_editor::shape_controls (GtkBox *box, const drawn_shape &shape)
{
  const auto id = focus->id;
  const auto &part = editor.current ()->masks.at (id);
  const auto bounds = edit_projection (*editor.current (), part.producer,
                                       photo_frame (*original))
                          .bounds;
  const auto alter = [this, id, shape] (auto apply)
    {
      change (
          [&] (tree &t)
            {
              auto next = shape;
              apply (next);
              _assign (t.write (id), next);
            });
    };
  auto *controls_box = _controls_box (box);
  const auto percent = [&] (const char *label, float value, auto apply)
    {
      slider (controls_box, label,
              { 0, std::max (200., 100. * value), .01, 5, 2, 0, 100, "%" },
              100. * value,
              [alter, apply] (double v)
                {
                  alter ([&] (drawn_shape &next)
                           { apply (next, float (v / 100)); });
                });
    };
  double angle = 0;
  if (const auto *e = std::get_if<ellipse> (&shape))
    {
      angle = e->angle;
      percent (_ ("size"), e->rx,
               [bounds] (auto &next, float radius)
                 {
                   scale_shape (next, bounds,
                                radius / std::get<ellipse> (next).rx);
                 });
      percent (_ ("fade-out border"), std::max (.00001f, e->border),
               [] (auto &next, float v)
                 { std::get<ellipse> (next).border = v; });
      auto *toggle
          = gtk_check_button_new_with_label (_ ("proportional border"));
      gtk_check_button_set_active (GTK_CHECK_BUTTON (toggle), e->proportional);
      controls.push_back (gtk::connect (
          toggle, "toggled",
          [alter]
            {
              alter ([] (auto &next)
                       { masks::toggle_border (std::get<ellipse> (next)); });
            }));
      gtk_box_append (controls_box, toggle);
    }
  else if (const auto *g = std::get_if<gradient> (&shape))
    {
      angle = g->angle;
      percent (_ ("compression"), g->width, [] (auto &next, float v)
                 { std::get<gradient> (next).width = v; });
      slider (controls_box, _ ("curvature"), { -2, 2, .01, 0, 2 },
              g->curvature,
              [alter] (double v)
                {
                  alter ([&] (auto &next)
                           { std::get<gradient> (next).curvature = v; });
                });
      gtk_box_append (
          controls_box,
          bauhaus::chooser (
              _ ("transition"), { { 0, _ ("linear") }, { 1, _ ("sigmoid") } },
              g->sigmoid,
              [life = std::weak_ptr (binding), alter] (int index)
                {
                  if (!life.expired ())
                    alter ([index] (auto &next)
                             { std::get<gradient> (next).sigmoid = index; });
                }));
    }
  else
    {
      const auto &s = std::get<stroke> (shape);
      const auto size = s.closed ? masks::path_size (s) : 1.;
      if (size > 0)
        percent (_ ("size"), size,
                 [bounds, size] (auto &next, float v)
                   {
                     scale_shape (next, bounds, std::max (.00001f, v) / size);
                     auto &stroke = std::get<dt::stroke> (next);
                     if (stroke.closed)
                       for (auto &k : stroke.knots)
                         k.radius *= size / std::max (.00001f, v);
                   });
      if (s.closed)
        {
          if (preferences)
            resize_options = masks::resize_options::read (preferences);
          const auto value
              = resizing.amount (id.value, s, bounds, resize_options.percent);
          const auto life = std::weak_ptr (binding);
          masks::resize_controls (
              controls_box, resize_options, value,
              [this, life, id, bounds, s] (int amount)
                {
                  if (!life.expired () && focus && focus->id == id)
                    resize (s, bounds, amount, false);
                },
              [this, life] (masks::resize_options next)
                {
                  if (life.expired ())
                    return;
                  const bool redraw = next.percent != resize_options.percent;
                  resize_options = next;
                  if (preferences)
                    masks::save_resize_options (*preferences, next);
                  if (redraw)
                    update ();
                });
        }
      percent (s.closed ? _ ("fade-out border") : _ ("radius"),
               std::max (.00001f, s.knots.front ().radius),
               [] (auto &next, float v)
                 {
                   for (auto &k : std::get<stroke> (next).knots)
                     k.radius = v;
                 });
      if (!s.closed)
        {
          percent (_ ("hardness"), s.knots.front ().hardness,
                   [] (auto &next, float v)
                     {
                       for (auto &k : std::get<stroke> (next).knots)
                         k.hardness = std::min (v, 1.f);
                     });
          percent (_ ("density"), s.knots.front ().density,
                   [] (auto &next, float v)
                     {
                       for (auto &k : std::get<stroke> (next).knots)
                         k.density = std::min (v, 1.f);
                     });
        }
    }
  const double degrees = std::remainder (angle * 180 / std::numbers::pi, 360.);
  slider (controls_box, _ ("rotation"), { -180, 180, .1, 0, 2 }, degrees,
          [alter, bounds, degrees] (double v)
            {
              alter (
                  [&] (auto &next)
                    {
                      masks::turn (next, bounds,
                                   (v - degrees) * std::numbers::pi / 180);
                    });
            });
}

void
mask_editor::sources (GtkWidget *receiver)
{
  std::vector<menu_action> choices;
  const auto proposed = editor.with_instance (*target);
  if (!proposed)
    return;
  const auto &doc = *proposed;
  // a vectorized path belongs to its producer even before it is used
  std::map<instance_id, std::set<mask_id>> shapes;
  for (const auto &[id, part] : doc->masks)
    if (_drawn (part))
      shapes[part.producer].insert (id);
  for (const auto &op : doc->stack)
    {
      const auto caption
          = std::string (_ (operation (op.params.name).label)) + " "
            + (op.name.empty () ? std::to_string (op.id.value) : op.name);
      if (op.id != target && operation (op.params.name).writes_raster)
        choices.push_back (
            { std::string (_ ("add raster mask")) + " - " + caption,
              bound_action ([this, id = op.id]
                              { add (mask{ id, operation_raster{} }); }) });
      if (op.coverage && op.id != target)
        {
          choices.push_back (
              { std::string (_ ("add blend mask")) + " - " + caption,
                [this, id = *op.coverage]
                  {
                    change (
                        [this, id] (tree &t)
                          {
                            focus_one (t.add (
                                destination (t),
                                mask_member{ id, DT_MASKS_COMBINE_MAXIMUM }));
                          });
                  } });
        }
      auto rows = masks::rows (*doc, op.coverage);
      auto &other = shapes[op.id];
      for (const auto &node : rows)
        other.erase (node.at.id);
      for (auto id : other)
        rows.push_back ({ { id }, 0 });
      for (const auto &node : rows)
        {
          const auto at = node.at;
          const auto &part = doc->masks.at (at.id);
          const bool shape = _drawn (part);
          if (!shape && !std::holds_alternative<parametric> (part.value))
            continue;
          if (shape && item ()->params.name == "retouch")
            continue;
          const auto name = _name (at.id, part) + " (" + caption + ")";
          for (bool copy : { false, true })
            {
              if (!copy && !shape)
                continue;
              choices.push_back (
                  { (copy ? _ ("copy ") : _ ("link ")) + name, [this, at, copy]
                      {
                        change (
                            [&] (tree &t)
                              {
                                const auto parent = destination (t);
                                auto member
                                    = at.parent
                                          ? std::get<mask_group> (
                                                t.read (*at.parent).value)
                                                .members.at (at.index)
                                          : mask_member{
                                              at.id, DT_MASKS_COMBINE_MAXIMUM
                                            };
                                if (copy)
                                  member.child = t.create (t.read (at.id));
                                focus_one (t.add (parent, member));
                              });
                        select (focus);
                      } });
            }
        }
      if (op.id == target)
        break;
    }
  if (!_sensor (*item (), *doc))
    choices.push_back ({ _ ("import working gray mask"),
                         [this, receiver] { external (receiver); } });
  choices.push_back ({ _ ("clean up unused shapes"), [this]
                         {
                           change (
                               [this] (tree &t)
                                 {
                                   t.change.remove
                                       = masks::unused (*editor.current ());
                                   t.change.blend_enabled
                                       = item ()->blend_enabled;
                                 });
                         } });
  popup_menu (receiver, std::move (choices));
}

void
mask_editor::external (GtkWidget *receiver)
{
  choose_files (
      receiver, file_choice::open, _ ("external raster mask"),
      [this, life = std::weak_ptr (binding)] (file_reply reply)
        {
          if (life.expired () || reply.paths.empty ())
            return;
          const auto proposed = editor.with_instance (*target);
          if (!proposed)
            return;
          const auto bounds
              = edit_projection (**proposed, *target, photo_frame (*original))
                    .bounds;
          _cancel_job (imported);
          imported = workers.submit (
              [bounds, file = reply.paths.front (), root = editor.current (),
               id = *target, at = focus] (std::stop_token)
                {
                  auto data = pinned_source::read (file);
                  if (!data)
                    throw std::runtime_error (_ ("cannot read raster mask"));
                  auto decoded = decode_source (*data);
                  const auto *rgb
                      = std::get_if<image_buffer> (&decoded.pixels);
                  if (!rgb || rgb->bounds () != pixel_rect (bounds)
                      || rgb->format ().model != color_model::rgb)
                    throw std::invalid_argument (_ (
                        "raster mask dimensions must match the module input"));
                  auto asset = encode_raster (on_host (
                      [&] (device_chain &chain)
                        {
                          return channel_values (chain, *rgb,
                                                 mask_channel::gray,
                                                 decoded.facts.working);
                        }));
                  return raster_result{ root, id, at, std::move (asset) };
                },
              done.remote ());
        });
}

void
mask_editor::finish ()
{
  try
    {
      object_ready ();
      if (auto work = take_finished (imported))
        {
          auto result = work->get ();
          if (editor.current () == result.root && target == result.target
              && focus == result.at && !item ()->mask_locked)
            add (mask{ result.target,
                       image->document.own (std::move (result.asset)) });
        }
      if (auto work = take_finished (picked))
        {
          const auto result = work->get ();
          if (primary->current (result.request) && armed == result.target
              && target == result.target.source.id && focus == result.target.at
              && primary->accepted ()->request->closure.root
                     == editor.current ())
            range (result.target.at, result.target.source.from, result.band);
        }
      if (auto work = take_finished (layouts))
        {
          writing_layout = false;
          auto loaded = work->get ();
          const bool changed = loaded.notes != library.notes;
          library = std::move (loaded);
          if (!listing.expired () && menu && item ()
              && gtk_widget_get_mapped (menu))
            show_presets ();
          else if (changed && !token)
            update ();
        }
    }
  catch (const std::exception &e)
    {
      gtk_label_set_text (error, e.what ());
      gtk_widget_set_visible (GTK_WIDGET (error), true);
    }
}
}
