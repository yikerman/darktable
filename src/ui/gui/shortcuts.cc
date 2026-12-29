/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ui/gui/shortcuts.hpp"
#include "ui/gui/presets.hpp"
#include "ui/gui/view_router.hpp"
#include "ui/views/darkroom.hpp"

#include <algorithm>
#include <cmath>
#include <format>
#include <glib/gi18n.h>
#include <ranges>
#include <utility>
#include <variant>

namespace dt::shortcuts
{
namespace
{
const setting<bool> focused{ "accel", "prefer_focused",
                             N_ ("prefer focused instance"), true };
const setting<bool> expanded{ "accel", "prefer_expanded",
                              N_ ("prefer expanded instances") };
const setting<bool> enabled{ "accel", "prefer_enabled",
                             N_ ("prefer enabled instances") };
const setting<bool> unmasked{ "accel", "prefer_unmasked",
                              N_ ("prefer unmasked instances") };
const setting<int> order{ "accel",
                          "select_order",
                          N_ ("selection order"),
                          0,
                          0,
                          1,
                          { { 0, N_ ("last instance") },
                            { 1, N_ ("first instance") } } };
const setting<bool> relative{
  "accel", "assign_instance",
  N_ ("allow visual assignment to specific instances")
};
const setting<bool> load_defaults{ "accel", "load_defaults",
                                   N_ ("load default shortcuts at startup"),
                                   true };
const setting<bool> fallbacks{ "accel", "enable_fallbacks",
                               N_ ("enable fallbacks"), false };
const setting<int> midi_port{
  "plugins/midi", "card", N_ ("MIDI card (-1 to disable)"), -1, -1, 255
};
const setting<int> midi_in{
  "plugins/midi", "input", N_ ("MIDI input"), 0, 0, 255
};
const setting<int> midi_mode{ "plugins/midi",
                              "encoding",
                              N_ ("MIDI knob encoding"),
                              0,
                              0,
                              6,
                              { { 0, N_ ("automatic") },
                                { 1, N_ ("absolute") },
                                { 2, N_ ("two's complement") },
                                { 3, N_ ("offset") },
                                { 4, N_ ("sign") },
                                { 5, N_ ("offset 5 bit") },
                                { 6, N_ ("sign 6 bit") } } };
const setting<int> game_port{
  "plugins/gamepad", "index", N_ ("gamepad (-1 to disable)"), -1, -1, 255
};

control
_identity (control key)
{
  key.modifiers = 0;
  return key;
}

std::optional<exposure_field>
_exposure (const shortcut_target &target)
{
  if (target.operation != exposure_settings::name)
    return {};
  return exposure_key (target.name);
}

std::string
_title (const instance &item, const char *field)
{
  const std::string_view op = _ (operation (item.params.name).label);
  if (!item.name.empty ())
    return std::format (
        "{} \u2022 {} / {}", op,
        item.name_edited ? item.name.c_str () : _ (item.name.c_str ()), field);
  if (op.contains (field))
    return field;
  return std::format ("{} / {}", op, field);
}

double
_number (const field_value &value)
{
  if (const auto f = std::get_if<float> (&value))
    return *f;
  if (const auto b = std::get_if<bool> (&value))
    return *b;
  return std::get<std::int32_t> (value);
}
}

std::optional<instance_id>
resolve (desk &d, const shortcut_target &target)
{
  auto *room = d.editor ();
  auto image = room ? room->current () : nullptr;
  if (!image)
    return {};
  auto *panels = room->panels ();
  const auto focus = panels ? panels->focused () : std::nullopt;
  if (target.operation.empty ())
    return focus;
  const auto root = image->document.editor.current ();
  auto &preferences = d.settings ();
  const bool want_focus = preferences.get (focused);
  const bool want_open = preferences.get (expanded);
  const bool want_on = preferences.get (enabled);
  const bool want_clear = preferences.get (unmasked);
  const bool first = preferences.get (order);
  std::vector<instance_id> instances;
  int best = -1;
  std::optional<instance_id> selected;
  for (const auto &item : root->stack)
    if (item.params.name == target.operation)
      {
        if (target.instance)
          {
            instances.push_back (item.id);
            continue;
          }
        // priority and tie breaking from develop/imageop.c:4388-4461
        if (want_focus && focus == item.id)
          return item.id;
        const int score
            = (want_open && panels && panels->expanded (item.id) ? 8 : 0)
              + (want_on && item.enabled ? 4 : 0)
              + (want_clear && (!item.blend_enabled || !item.coverage) ? 2
                                                                       : 0);
        if (score > best || (score == best && !first))
          {
            best = score;
            selected = item.id;
          }
      }
  if (!target.instance)
    return selected;
  const auto n = target.instance > 0
                     ? target.instance - 1
                     : int (instances.size ()) + target.instance;
  if (n < 0 || n >= int (instances.size ()))
    return {};
  return instances[n];
}

std::optional<shortcut_target>
pointed (desk &d, GtkWidget *w)
{
  GtkWidget *child = nullptr;
  for (; w; child = w, w = gtk_widget_get_parent (w))
    {
      if (auto *action = gtk::attached<shortcut_target> (w))
        return *action;
      const auto *address = gtk::attached<field_address> (w);
      if (!address || !d.editor ())
        continue;
      if (child && bauhaus::is_slider (w)
          && child != gtk_widget_get_first_child (w))
        return {};
      auto image = d.editor ()->current ();
      if (!image || gtk_widget_get_root (w) != GTK_ROOT (d.window ()))
        return {};
      const auto root = image->document.editor.current ();
      const auto *item = image->document.editor.control (address->id);
      if (!item)
        return {};
      shortcut_target result{ address->key, item->params.name };
      if (const auto *graph = gtk::attached<graph_control> (w))
        {
          const auto &element = graph->pointed ();
          result.name = element.key;
          result.effect = element.effects.front ();
        }
      else if (address->key.empty ())
        result.effect = GTK_IS_CHECK_BUTTON (w) ? shortcut_effect::toggle
                                                : shortcut_effect::focus;
      else if (parameter (result) || panel_element::find (result))
        {
          if (!d.editor ()->panels ()->field (item->id, address->key,
                                              field_lookup::active))
            return {};
          result.effect = effects_for (result).front ();
        }
      else
        return {};
      if (d.settings ().get (relative) && resolve (d, result) != item->id)
        {
          int total = 0, index = 0;
          for (const auto &other : root->stack)
            if (item->params.name == other.params.name)
              {
                ++total;
                if (item->id == other.id)
                  index = total;
              }
          result.instance
              = total + 1 - index < index ? index - total - 1 : index;
        }
      return result;
    }
  return {};
}

void
load (desk &d)
{
  d.actions ().replace (
      read_shortcuts (d.settings ().text ("accel", "bindings", "[]")),
      d.settings ().get (load_defaults));
}

void
store (desk &d, shortcut_set changes)
{
  const auto text = write_shortcuts (changes);
  const auto before = write_shortcuts (d.actions ().changes ());
  d.actions ().replace (read_shortcuts (text),
                        d.settings ().get (load_defaults));
  d.settings ().set_text ("accel", "previous", before);
  d.settings ().set_text ("accel", "bindings", text);
}

struct controller::edit
{
  struct scalar
  {
    const field_spec *spec;
    const char *label;
    bauhaus::limits limits;
  };
  using graph = gtk::weak<GtkWidget>;
  using control = std::variant<graph, scalar>;

  shortcut binding;
  control target;
  std::shared_ptr<bound_image> image;
  edit_session::snapshot base;
  instance_id id;
  settings params;
  std::optional<gesture> token{};
  bool moved = false;

  bool
  current (desk &d) const
  {
    if (const auto *area = std::get_if<graph> (&target);
        area && (!*area || !gtk::attached<graph_control> (area->get ())))
      return false;
    return d.editor () && d.editor ()->current () == image
           && image->document.editor.accepted () == base
           && image->document.editor.dragging () == token
           && image->document.editor.control (id);
  }

  GtkWidget *
  field (desk &d) const
  {
    return d.editor ()->panels ()->field (id, binding.target.name,
                                          field_lookup::active);
  }

  double
  value (GtkWidget *widget) const
  {
    if (bauhaus::is_slider (widget))
      return bauhaus::value (widget);
    return _number (params.fields.at (binding.target.name));
  }

  bool
  set (GtkWidget *widget, double displayed)
  {
    if (const auto *change = gtk::attached<control_change> (widget))
      {
        auto next = (*change) (params, displayed);
        if (next == params)
          return true;
        params = std::move (next);
        return apply ();
      }
    const auto &spec = present (std::get<scalar> (target).spec);
    const auto authored = displayed / spec.display_scale;
    auto v = params.fields.at (spec.key);
    if (std::holds_alternative<float> (v))
      v = float (authored);
    else if (std::holds_alternative<bool> (v))
      v = bool (authored);
    else
      v = std::int32_t (std::lround (authored));
    params.patch ({ { spec.key, v } });
    return apply (authored);
  }

  bool
  apply (std::optional<float> authored = {})
  {
    auto &editor = image->document.editor;
    auto &actions = image->actions;
    const auto exposure = _exposure (binding.target);
    if (!token)
      token = actions.begin (editor.id (), id, exposure);
    if (!token)
      return false;
    const auto result
        = exposure ? actions.send (editor.id (),
                                   set_exposure{ id, *exposure,
                                                 present (authored), token })
                   : actions.send (editor.id (),
                                   replace_settings{ id, params, token });
    params = present (editor.control (id)).params;
    return result != action_result::rejected;
  }

  void
  adjust (desk &d, double amount, unsigned mods)
  {
    moved = true;
    if (const auto *area = std::get_if<graph> (&target))
      {
        auto &control = *gtk::attached<graph_control> (area->get ());
        auto action = binding.target;
        if (mods && !panel_element::find (action)->fallback (action, mods))
          return;
        const auto message
            = control.adjust (params, action, amount * action.speed);
        const auto &item = present (image->document.editor.control (id));
        const auto title = _title (item, _ ("graph"));
        if (item.params != params && !apply ())
          return;
        d.toast (std::format ("{} : {}", title, message));
        return;
      }
    const auto &limits = std::get<scalar> (target).limits;
    auto *widget = field (d);
    if (!widget)
      return;
    const auto menu = bauhaus::offered (widget);
    using enum shortcut_effect;
    const double previous = menu ? menu->ids[menu->selected] : value (widget);
    double x = previous;
    const double speed = binding.target.speed;
    const auto lo = std::min (limits.soft_min, x),
               hi = std::max (limits.soft_max, x);
    switch (binding.target.effect)
      {
      case down:
        amount = -amount;
        [[fallthrough]];
      case up:
      case edit:
      case activate:
        if (menu)
          x = menu->stepped (speed * amount);
        else
          x = limits.stepped (x, speed * amount, lo, hi,
                              GdkModifierType (mods));
        break;
      case reset:
        x = menu ? menu->ids[menu->reset] : limits.reset;
        break;
      case top:
        x = menu ? menu->ids.back () : hi;
        break;
      case bottom:
        x = menu ? menu->ids.front () : lo;
        break;
      case set:
        if (!limits.accepts (speed))
          return;
        x = menu ? speed : std::clamp (speed, limits.min, limits.max);
        break;
      case toggle:
        x = !x;
        break;
      case on:
        x = 1;
        break;
      case off:
        x = 0;
        break;
      case focus:
      case boost:
      case reduce:
      case raise:
      case lower:
      case right:
      case left:
        broken_contract ("not a field shortcut");
      }
    if (menu && !std::ranges::contains (menu->ids, x))
      return;
    // keep the reason for a rejected adjustment visible
    if (x != previous && !this->set (widget, x))
      return;
    if (!current (d) || !(widget = field (d)))
      return;
    std::string feedback;
    if (bauhaus::is_slider (widget))
      feedback = bauhaus::value_text (widget);
    else if (GTK_IS_DROP_DOWN (widget))
      feedback
          = std::string ("\n")
            + gtk_string_object_get_string (GTK_STRING_OBJECT (
                gtk_drop_down_get_selected_item (GTK_DROP_DOWN (widget))));
    else if (x != previous && !gtk_widget_is_visible (widget))
      feedback = value (widget) ? _ ("on") : _ ("off");
    if (!feedback.empty ())
      {
        const auto &item = present (image->document.editor.control (id));
        const auto &field = std::get<scalar> (target);
        d.toast (
            std::format ("{} : {}", _title (item, _ (field.label)), feedback));
      }
  }

  void
  finish (desk &d, bool cancel)
  {
    cancel |= !current (d);
    if (token)
      image->actions.send (image->document.editor.id (),
                           end_drag{ *token, cancel });
  }
};

void
controller::finish (bool cancel)
{
  settle = {};
  if (auto current = std::exchange (editing, {}))
    current->finish (d, cancel);
}

void
controller::release_all ()
{
  physical.clear ();
  finish (true);
  for (auto &[key, release] : std::exchange (held, {}))
    release (d);
}

void
controller::interrupt ()
{
  release_all ();
  mapped = {};
  if (auto *widget = popup.get ())
    {
      popup = {};
      const auto prior = *gtk::attached<gtk::weak<GtkWidget>> (widget);
      gtk_overlay_remove_overlay (GTK_OVERLAY (gtk_widget_get_parent (widget)),
                                  widget);
      if (auto *focus = prior.get (); focus && gtk_widget_get_mapped (focus))
        gtk_widget_grab_focus (focus);
    }
}

void
controller::open (std::shared_ptr<edit> request)
{
  if (!request->current (d))
    return;
  auto *room = d.editor ();
  const auto &scalar = std::get<edit::scalar> (request->target);
  auto *control = request->field (d);
  if (!control)
    return;
  if (bauhaus::offered (control))
    {
      if (!gtk_widget_get_mapped (control))
        {
          room->panels ()->focus (request->id);
          control = room->panels ()->field (
              request->id, request->binding.target.name, field_lookup::reveal);
        }
      if (control)
        bauhaus::open_chooser (control);
      return;
    }
  interrupt ();
  auto *widget = bauhaus::slider (
      _ (scalar.label), scalar.limits, request->value (control),
      [weak = weak_from_this (), request] (drag_phase phase, double value)
        {
          const auto self = weak.lock ();
          if (!self)
            return;
          if (phase == drag_phase::update && request->current (self->d))
            {
              if (auto *source = request->field (self->d))
                request->set (source, value);
            }
          else if (phase == drag_phase::end || phase == drag_phase::cancel)
            {
              request->finish (self->d, phase == drag_phase::cancel);
              self->mapped = gtk::idle (
                  [weak]
                    {
                      if (auto self = weak.lock ())
                        self->interrupt ();
                    });
            }
        });
  popup = widget;
  gtk::attach<gtk::weak<GtkWidget>> (widget,
                                     gtk_window_get_focus (d.window ()));
  gtk_widget_set_size_request (widget, 222, -1);
  gtk_widget_set_halign (widget, GTK_ALIGN_CENTER);
  gtk_widget_set_valign (widget, GTK_ALIGN_CENTER);
  gtk_overlay_add_overlay (room->canvas_overlay (), widget);
  gtk::each_frame (widget,
                   [weak = weak_from_this (), widget]
                     {
                       if (const auto self = weak.lock ();
                           self && self->popup.get () == widget)
                         {
                           if (gtk_widget_get_width (bauhaus::track (widget))
                               == 0)
                             return true;
                           bauhaus::open_editor (widget);
                         }
                       return false;
                     });
}

std::optional<event>
desktop_event (GdkEvent *input)
{
  auto mods = unsigned (gdk_event_get_modifier_state (input))
              & unsigned (gtk_accelerator_get_default_mod_mask ());
  const auto type = gdk_event_get_event_type (input);
  switch (type)
    {
    case GDK_KEY_PRESS:
    case GDK_KEY_RELEASE:
      {
        if (gdk_key_event_is_modifier (input))
          return {};
        const auto key = gdk_key_event_get_keyval (input);
        if (gdk_keyval_to_lower (key) == gdk_keyval_to_upper (key))
          mods &= ~unsigned (gdk_key_event_get_consumed_modifiers (input));
        return event{ { kind::key, gdk_keyval_to_lower (key), 0, mods },
                      type == GDK_KEY_PRESS ? phase::press : phase::release };
      }
    case GDK_BUTTON_PRESS:
    case GDK_BUTTON_RELEASE:
      return event{ { kind::button, gdk_button_event_get_button (input), 0,
                      mods },
                    type == GDK_BUTTON_PRESS ? phase::press : phase::release };
    case GDK_SCROLL:
      {
        double dx = 0, dy = 0;
        switch (gdk_scroll_event_get_direction (input))
          {
          case GDK_SCROLL_UP:
            dy = -1;
            break;
          case GDK_SCROLL_DOWN:
            dy = 1;
            break;
          case GDK_SCROLL_LEFT:
            dx = -1;
            break;
          case GDK_SCROLL_RIGHT:
            dx = 1;
            break;
          case GDK_SCROLL_SMOOTH:
            gdk_scroll_event_get_deltas (input, &dx, &dy);
            break;
          }
        const bool horizontal = std::abs (dx) > std::abs (dy);
        return event{ { kind::scroll, unsigned (horizontal), 0, mods },
                      dx || dy ? phase::move : phase::release,
                      horizontal ? dx : -dy };
      }
    default:
      return {};
    }
}

static bool
_typing (desk &d)
{
  auto *window = d.window ();
  if (auto *other = d.editor () ? d.editor ()->window (true) : nullptr;
      other && gtk_window_is_active (other))
    window = other;
  auto *w = gtk_window_get_focus (window);
  return GTK_IS_EDITABLE (w) || GTK_IS_TEXT_VIEW (w);
}

bool
controller::capture (GdkEvent *input)
{
  double x, y;
  if (gdk_event_get_position (input, &x, &y))
    {
      auto *native
          = gtk_native_get_for_surface (gdk_event_get_surface (input));
      pointer = native ? gtk_widget_pick (GTK_WIDGET (native), x, y,
                                          GTK_PICK_DEFAULT)
                       : nullptr;
    }
  auto next = desktop_event (input);
  if (!next)
    return false;
  if (next->input.type == kind::key)
    {
      // releasing shift first can turn a plus back into an equals sign
      const auto code = gdk_key_event_get_keycode (input);
      if (next->action == phase::press)
        physical.emplace (code, next->input);
      else if (const auto key = physical.extract (code))
        next->input = key.mapped ();
    }
  if (next->action == phase::release)
    return dispatch (*next);
  if (_typing (d))
    return false;
  if (visual)
    {
      if (next->input.type == kind::key && next->input.code == GDK_KEY_Escape)
        {
          map (false);
          return true;
        }
      return assign_at_pointer (next->input);
    }
  if (next->input.type == kind::key)
    {
      if (editing && next->input.code == GDK_KEY_Escape)
        {
          interrupt ();
          return true;
        }
      return false; // a focused control gets first refusal
    }
  return dispatch (*next);
}

bool
controller::assign_at_pointer (control input)
{
  auto *widget = pointer.get ();
  if (!widget)
    return false;
  auto target = pointed (d, widget);
  if (!target || target->name == "shortcut/mapping")
    return false;
  if (input.type == kind::button && input.code == GDK_BUTTON_PRIMARY
      && !input.modifiers)
    {
      map (false);
      show_editor (d, *target);
    }
  else
    {
      if (input.type == kind::scroll || input.type == kind::knob
          || input.type == kind::axis)
        if (const auto *element = panel_element::find (*target);
            element
            && (element->type == panel_element::kind::graph
                || element->type == panel_element::kind::tab))
          target->effect = element->movement;
      propose (d, GTK_WIDGET (d.window ()), { input, *target });
    }
  return true;
}

static void
_activate (desk &d, GtkWidget *widget, const shortcut_target &target,
           double amount)
{
  using enum shortcut_effect;
  auto title = name (target);
  auto *parent = gtk_widget_get_parent (widget);
  if (bauhaus::is_slider (parent))
    title = name ({ present (gtk::attached<field_address> (parent)).key,
                    target.operation });
  std::string feedback;
  if (GTK_IS_TOGGLE_BUTTON (widget))
    {
      auto *button = GTK_TOGGLE_BUTTON (widget);
      const bool desired = target.effect == toggle
                               ? !gtk_toggle_button_get_active (button)
                               : target.effect == on;
      gtk_toggle_button_set_active (button, desired);
      feedback = gtk_toggle_button_get_active (button) ? _ ("button on")
                                                       : _ ("button off");
    }
  else if (GTK_IS_BUTTON (widget))
    {
      g_signal_emit_by_name (widget, "clicked");
      feedback = _ ("button pressed");
    }
  else if (const auto *tab = gtk::attached<tab_address> (widget))
    {
      title = std::format ("{} / {}", _ (operation (target.operation).label),
                           _ ("channel"));
      auto *book
          = GTK_NOTEBOOK (gtk_widget_get_ancestor (widget, GTK_TYPE_NOTEBOOK));
      if (target.effect == activate)
        gtk_notebook_set_current_page (book, tab->page);
      else if (target.effect != reset)
        {
          if ((target.effect == up) == (amount > 0))
            gtk_notebook_next_page (book);
          else
            gtk_notebook_prev_page (book);
        }
      // the graph is outside the pages. a tab reset has no fields to reset
      const auto index = target.effect == reset
                             ? tab->page
                             : gtk_notebook_get_current_page (book);
      auto *page = gtk_notebook_get_nth_page (book, index);
      feedback = gtk_notebook_get_tab_label_text (book, page);
      if (target.effect == reset)
        feedback += std::string (" ") + _ ("reset");
    }
  else
    feedback = _ ("not active");
  d.toast (std::format ("{} : {}", title, feedback));
}

bool
controller::dispatch (event next)
{
  auto &actions = d.actions ();
  const auto input = next.input;
  if (next.action == phase::release)
    {
      if (const auto action = held.extract (_identity (input)))
        {
          action.mapped () (d);
          return true;
        }
      if (!editing || _identity (editing->binding.input) != _identity (input))
        return false;
      if (_typing (d))
        finish (true);
      else if (!editing->moved
               && editing->binding.target.effect == shortcut_effect::edit)
        open (std::exchange (editing, {}));
      else
        finish (false);
      return true;
    }
  if (const auto listen = learn)
    {
      listen (input);
      return true;
    }
  if (_typing (d))
    return false;
  if (visual)
    return assign_at_pointer (input);
  if (held.contains (_identity (input)))
    return true;
  auto hit = actions.lookup (input, d.view ());
  if (!hit && editing && editing->binding.input.type == kind::key
      && input.type == kind::scroll && d.settings ().get (fallbacks))
    {
      if (editing->current (d))
        editing->adjust (d, next.amount, input.modifiers);
      else
        interrupt ();
      return true;
    }
  unsigned mods = 0;
  if (!hit && d.settings ().get (fallbacks))
    {
      auto simple = input;
      constexpr auto optional = unsigned (GDK_SHIFT_MASK | GDK_CONTROL_MASK);
      simple.modifiers &= ~optional;
      if (simple != input)
        if (auto base = actions.lookup (simple, d.view ()))
          {
            const auto extra = input.modifiers & optional;
            const auto *element = panel_element::find (base->target);
            if (parameter (base->target)
                || (element && element->type == panel_element::kind::slider))
              mods = extra;
            else if (!element || !element->fallback
                     || !element->fallback (base->target, extra))
              return false;
            hit = *base;
          }
    }
  if (!hit)
    return false;
  // releases follow the physical key. adjacent movements share history
  // only while they resolve to the same binding
  if (editing && editing->binding != *hit)
    finish (false);
  const auto &target = hit->target;
  if (target.operation.empty ())
    {
      auto action = actions.find (target.name);
      const auto id = action->place == action_place::module
                          ? resolve (d, target)
                          : std::nullopt;
      if (action->release)
        held.emplace (_identity (input), action->release);
      if (d.run (*action, id))
        {
          if (action->release
              && (input.type == kind::scroll || input.type == kind::knob))
            dispatch ({ input, phase::release });
          return true;
        }
      held.erase (_identity (input));
      return false;
    }
  auto *room = d.editor ();
  const auto image = room ? room->current () : nullptr;
  if (!image || !find_operation (target.operation))
    return false;
  if (!editing)
    {
      auto id = resolve (d, target);
      if (!id && target.instance)
        return false;
      const auto base = image->document.editor.accepted ();
      if (image->document.editor.dragging ())
        return false;
      if (auto *panels = room->panels ();
          panels
          && (!panels->available (target.operation)
              || target.effect == shortcut_effect::focus))
        {
          if (!panels->toggle (target.operation, id))
            return false;
          // consume repeats and the matching release without opening a field
          // editor
          if (next.action == phase::press)
            held.emplace (_identity (input), [] (desk &) {});
          return true;
        }
      if (target.name.empty ())
        {
          if (!id)
            return room->add_operation (target.operation);
          if (target.effect == shortcut_effect::toggle)
            return image->actions.send (
                       image->document.editor.id (),
                       set_enabled{
                           *id,
                           !present (find_instance (*base, *id)).enabled })
                   != action_result::rejected;
          auto *panels = room->panels ();
          return panels
                 && (target.effect == shortcut_effect::reset
                         ? panels->reset (*id)
                         : panels->focus (*id));
        }
      auto *panels = room->panels ();
      if (!panels)
        return false;
      edit::control control;
      const auto *element = panel_element::find (target);
      if (!element || element->type != panel_element::kind::graph)
        {
          const auto *spec = parameter (target);
          if (!id)
            id = panels->prepare (target.operation);
          if (!id)
            return false;
          auto *widget
              = panels->field (*id, target.name, field_lookup::active);
          if (!widget)
            {
              d.toast (
                  std::format ("{} : {}", name (target), _ ("not active")));
              return false;
            }
          if (!spec && element->type != panel_element::kind::slider)
            {
              if (next.action == phase::press)
                held.emplace (_identity (input), [] (desk &) {});
              _activate (d, widget, target, next.amount);
              return true;
            }
          bauhaus::limits limits;
          if (bauhaus::is_slider (widget))
            {
              limits = bauhaus::visible_limits (widget);
              if (spec && !d.settings ().get (zoom_step))
                {
                  const auto original = field_limits (*spec);
                  if (original.reciprocal_step)
                    limits.reciprocal_step = original.reciprocal_step;
                  else
                    limits.step = original.increment (original.soft_min,
                                                      original.soft_max);
                }
            }
          else if (bauhaus::offered (widget)
                   || std::holds_alternative<bool> (spec->initial))
            limits = field_limits (*spec);
          else
            return false;
          control.emplace<edit::scalar> (
              spec, spec ? spec->label : element->label, std::move (limits));
        }
      else
        {
          if (!id)
            return false;
          auto *graph = panels->field (*id, "graph");
          if (!graph || !gtk::attached<graph_control> (graph))
            return false;
          control.emplace<edit::graph> (graph);
        }
      auto params = present (image->document.editor.control (*id)).params;
      editing = std::make_shared<edit> (*hit, std::move (control), image, base,
                                        *id, std::move (params));
    }
  const auto current = editing;
  if (!current->current (d))
    {
      interrupt ();
      return false;
    }
  if (next.action == phase::move || target.effect != shortcut_effect::edit)
    current->adjust (d, next.amount, mods);
  if (input.type == kind::scroll || input.type == kind::knob)
    settle = gtk::after (180,
                         [weak = weak_from_this ()]
                           {
                             if (auto self = weak.lock ())
                               self->finish (false);
                           });
  return true;
}

void
controller::map (bool active)
{
  interrupt ();
  visual = active;
  gtk_widget_set_cursor_from_name (GTK_WIDGET (d.window ()),
                                   active ? "crosshair" : nullptr);
  d.changed ();
}

struct controller::device
{
  kind type;
  unsigned index;
  inputs::port port;
  std::variant<inputs::midi, inputs::gamepad> decoder;
  std::chrono::steady_clock::time_point last
      = std::chrono::steady_clock::now ();
  device (kind type, unsigned index, unsigned subdevice,
          std::variant<inputs::midi, inputs::gamepad> decoder)
      : type (type), index (index), port (type, index, subdevice),
        decoder (std::move (decoder))
  {
  }
  inputs::events
  next ()
  {
    const auto now = std::chrono::steady_clock::now ();
    const auto elapsed = std::chrono::duration_cast<inputs::elapsed> (
        now - std::exchange (last, now));
    const auto bytes = port.receive ();
    return std::visit (
        [&] (auto &device)
          {
            auto events = device.read (bytes);
            if constexpr (requires { device.advance (elapsed); })
              events.append_range (device.advance (elapsed));
            return events;
          },
        decoder);
  }
};

void
controller::restart (bool announce)
{
  interrupt ();
  polling = {};
  ports.clear ();
  auto &settings = d.settings ();
  const auto enable
      = [&] (kind type, int index, unsigned subdevice, auto decoder)
    {
      if (index < 0)
        return;
      try
        {
          ports.emplace_back (std::make_unique<device> (
              type, unsigned (index), subdevice, std::move (decoder)));
        }
      catch (const std::system_error &e)
        {
          d.report (_ ("input device unavailable") + std::string (" - ")
                        + e.what (),
                    severity::warning);
        }
    };
  const auto card = settings.get (midi_port);
  const auto pad = settings.get (game_port);
  enable (kind::note, card, settings.get (midi_in),
          inputs::midi (unsigned (card),
                        inputs::encoding (settings.get (midi_mode))));
  enable (kind::pad, pad, 0, inputs::gamepad (unsigned (pad)));
  if (!ports.empty ())
    polling = gtk::every (10,
                          [weak = weak_from_this ()]
                            {
                              const auto self = weak.lock ();
                              if (!self)
                                return false;
                              self->poll ();
                              return !self->ports.empty ();
                            });
  if (announce)
    d.report (ports.empty () ? _ ("no input devices connected")
                             : _ ("input devices reinitialized"));
}

void
controller::unplug (kind device, unsigned index)
{
  const auto belongs = [=] (control input)
    {
      return input.device == index
             && ((device == kind::note
                  && (input.type == kind::knob || input.type == kind::note))
                 || (device == kind::pad
                     && (input.type == kind::pad
                         || input.type == kind::axis)));
    };
  if (editing && belongs (editing->binding.input))
    finish (true);
  std::vector<control> releases;
  for (const auto &[key, release] : held)
    if (belongs (key))
      releases.push_back (key);
  for (const auto &key : releases)
    dispatch ({ key, phase::release });
}

void
controller::poll ()
{
  inputs::events batch;
  std::erase_if (ports,
                 [&] (const auto &port)
                   {
                     try
                       {
                         batch.append_range (port->next ());
                         return false;
                       }
                     catch (const std::system_error &)
                       {
                         unplug (port->type, port->index);
                         d.report (_ ("input device disconnected"),
                                   severity::warning);
                         return true;
                       }
                   });
  for (const auto &e : batch)
    if (d.window () && (learn || gtk_window_is_active (d.window ())))
      dispatch (e);
}

controller::controller (desk &d) : d (d) {}
controller::~controller ()
{
  d.actions ().dispatch = {};
  d.actions ().capture = {};
  d.actions ().cancel = {};
  gtk::guard ("cancel shortcuts", [&] { interrupt (); });
}

using weak_controller = std::weak_ptr<controller>;

std::shared_ptr<controller>
service (desk &d)
{
  auto *state = gtk::attached<weak_controller> (d.window ());
  return state ? state->lock () : nullptr;
}

void
controller::connect ()
{
  auto weak = weak_from_this ();
  gtk::attach<weak_controller> (d.window (), weak);
  d.actions ().dispatch = [weak] (event e)
    {
      auto self = weak.lock ();
      return self && self->dispatch (e);
    };
  d.actions ().capture = [weak] (GdkEvent *input)
    {
      auto self = weak.lock ();
      return self && self->capture (input);
    };
  d.actions ().cancel = [weak]
    {
      if (auto self = weak.lock ())
        self->interrupt ();
    };
  links.push_back (gtk::connect (
      d.window (), "notify::is-active",
      [weak] (GtkWindow *window)
        {
          // a popover can take focus on X11. its own unmap
          // cancels its edit
          if (auto self = weak.lock (); self && !gtk_window_is_active (window))
            self->release_all ();
        }));
  restart (false);
}
}

namespace dt::parts
{
using namespace dt::shortcuts;

extern const part shortcuts{
  .actions
  = { { "shortcut/help",
        N_ ("show shortcuts"),
        [] (const action_call &c) { show_help (c.host); },
        {},
        { { GDK_KEY_h } },
        {},
        0,
        {},
        {},
        {},
        {},
        [] (desk &d) { hide_help (d); } },
      { "shortcut/editor",
        N_ ("shortcuts"),
        [] (const action_call &c) { show_editor (c.host); },
        {},
        {},
        action_place::menu,
        79 },
      { "shortcut/mapping",
        N_ ("visual shortcut mapping"),
        [] (const action_call &c)
          {
            if (auto ctl = service (c.host))
              ctl->map (!ctl->mapping ());
          },
        {},
        {},
        action_place::toolbar_end,
        98,
        {},
        [] (desk &d)
          {
            auto ctl = service (d);
            return ctl && ctl->mapping ();
          },
        [] (const paint_context &ctx)
          {
            auto *cr = ctx.cr;
            cairo_rectangle (cr, .02, .2, .96, .58);
            cairo_set_line_width (cr, .07);
            cairo_stroke (cr);
            for (int i = 1; i <= 5; ++i)
              for (double y : { .33, .48 })
                cairo_rectangle (cr, i / 6. - .04, y, .08, .07);
            cairo_rectangle (cr, .28, .63, .44, .06);
            cairo_fill (cr);
          },
        [] (desk &d) -> GtkWidget *
          {
            show_editor (d);
            return nullptr;
          } },
      { "shortcut/devices",
        N_ ("reinitialize input devices"),
        [] (const action_call &c) { service (c.host)->restart (true); },
        {},
        { { GDK_KEY_i, GdkModifierType (GDK_SHIFT_MASK | GDK_CONTROL_MASK
                                        | GDK_ALT_MASK) } },
        action_place::menu,
        78 } },
  .settings = { { "shortcuts",
                  N_ ("shortcuts"),
                  { &focused, &expanded, &enabled, &unmasked, &order,
                    &relative, &load_defaults, &fallbacks, &zoom_step },
                  [] (desk &d) { load (d); } },
                { "input_devices",
                  N_ ("input devices"),
                  { &midi_port, &midi_in, &midi_mode, &game_port },
                  [] (desk &d)
                    {
                      if (auto ctl = service (d))
                        ctl->restart (false);
                    } } },
  .start =
      [] (desk &d)
    {
      auto ctl = std::make_shared<controller> (d);
      ctl->connect ();
      return ctl;
    }
};
}
