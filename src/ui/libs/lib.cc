/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ops/demosaic/panel.hpp"
#include "ui/gui/desktop/curve.h"
#include "ui/gui/desktop/dialogs.h"
#include "ui/gui/desktop/theme.h"
#include "ui/libs/modulegroups.hpp"
#include "ui/panels/operation_gui.hpp"

#include <algorithm>
#include <glib/gi18n.h>
#include <utility>

namespace dt
{
namespace
{
using action = std::function<void ()>;

void
_connect (GtkWidget *widget, const char *signal, action run)
{
  g_signal_connect_data (
      widget, signal,
      G_CALLBACK (+[] (GtkWidget *, action *run)
                    {
                      // an action can replace its own panel
                      auto callback = *run;
                      callback ();
                    }),
      new action (std::move (run)), [] (gpointer data, GClosure *)
        { delete static_cast<action *> (data); }, G_CONNECT_DEFAULT);
}

GtkWidget *
_button (const std::string &text, action run)
{
  auto *button = gtk_button_new_with_label (text.c_str ());
  gtk_label_set_ellipsize (
      GTK_LABEL (gtk_button_get_child (GTK_BUTTON (button))),
      PANGO_ELLIPSIZE_END);
  gtk_widget_set_tooltip_text (button, text.c_str ());
  _connect (button, "clicked", std::move (run));
  return button;
}

void
_clear (GtkBox *box)
{
  while (auto *widget = gtk_widget_get_first_child (GTK_WIDGET (box)))
    gtk_box_remove (box, widget);
}

settings
_exposure_defaults (const panel_context &c, instance_id id)
{
  const auto image = c.editor.current ();
  const auto first = std::ranges::find_if (
      image->stack, [] (const instance &i)
        { return std::holds_alternative<exposure> (i.params); });
  return default_exposure (first != image->stack.end () && first->id == id,
                           image->input != input_kind::rgb,
                           image->input == input_kind::monochrome, c.baseline);
}

panel_content
_quick_exposure (const panel_context &c, instance_id id)
{
  const auto defaults = std::get<exposure> (_exposure_defaults (c, id));
  auto *ev = exposure_control ({ id, exposure_field::ev }, c.editor, c.actions,
                               c.events, defaults);
  return { ev, [ev] { unbind_exposure (ev); }, {}, ev };
}

panel_content
_exposure (const panel_context &c, instance_id id)
{
  auto *body = gtk_box_new (GTK_ORIENTATION_VERTICAL, 0);
  const auto defaults = std::get<exposure> (_exposure_defaults (c, id));
  auto *ev = exposure_control ({ id, exposure_field::ev }, c.editor, c.actions,
                               c.events, defaults);
  auto *black = exposure_control ({ id, exposure_field::black }, c.editor,
                                  c.actions, c.events, defaults);
  gtk_box_append (GTK_BOX (body), ev);
  gtk_box_append (GTK_BOX (body), black);
  return { body,
           [ev, black]
             {
               unbind_exposure (ev);
               unbind_exposure (black);
             },
           {},
           ev };
}

// show a signed a* interval of -12.8 to 12.8 around the offset, with
// the output axis spanning -64 to 64. a slope of five spans both corners.
curve_points
_response (const color_contrast &p)
{
  return { { 0, .5 - .1 * p.a_scale }, { 1, .5 + .1 * p.a_scale } };
}

panel_content
_contrast (const panel_context &context, instance_id id)
{
  auto *curve = curve_editor (
      _ ("green-magenta contrast"),
      _response (present (context.find<color_contrast> (id))),
      [context, id, token = std::optional<gesture>{}] (
          drag_phase phase, std::size_t selected,
          const curve_points &points) mutable
        {
          const auto session = context.editor.id ();
          if (phase == drag_phase::begin)
            token = context.actions.begin (session, id);
          else if (token && phase == drag_phase::update)
            {
              const auto *now = context.find<color_contrast> (id);
              if (!now)
                return;
              auto params = *now;
              params.a_scale = std::clamp (
                  (points[selected].y - .5) * (selected ? 10 : -10), 0., 5.);
              context.actions.send (session,
                                    replace_settings{ id, params, token });
            }
          else if (token)
            {
              const auto end = std::exchange (token, {});
              context.actions.send (
                  session, end_drag{ *end, phase == drag_phase::cancel });
            }
        });
  return { curve, [curve] { unbind_curve (curve); },
           [curve] (const instance &item)
             {
               set_curve (curve,
                          _response (std::get<color_contrast> (item.params)));
             },
           curve };
}

struct row
{
  instance_id id;
  const panel_definition *definition;
  GtkWidget *heading, *enabled, *menu;
  panel_content content, quick;
};
}

std::span<const panel_definition>
editor_panels ()
{
  static const auto definitions = []
    {
      std::vector<panel_definition> list{
        { "exposure", N_ ("exposure"), std::holds_alternative<exposure>,
          _exposure, _exposure_defaults, _quick_exposure },
        { "colorcontrast", N_ ("color contrast"),
          std::holds_alternative<color_contrast>, _contrast,
          [] (const panel_context &, instance_id) -> settings
            { return color_contrast{}; } },
        { "rawprepare", N_ ("raw black/white point"),
          std::holds_alternative<raw_prepare>, nullptr },
        { "temperature", N_ ("white balance"),
          std::holds_alternative<white_balance>, nullptr },
        demosaic_panel (),
        { "channelmixerrgb", N_ ("color calibration"),
          std::holds_alternative<calibration>, nullptr },
        { "overlay", N_ ("overlay"), std::holds_alternative<overlay>,
          nullptr },
        { "blurs", N_ ("blurs"), std::holds_alternative<blur>, nullptr },
        { "grain", N_ ("grain"), std::holds_alternative<seeded_noise>,
          nullptr },
        { "retouch", N_ ("retouch"), std::holds_alternative<clone_patch>,
          nullptr },
        { "sigmoid", N_ ("sigmoid"), std::holds_alternative<sigmoid_settings>,
          nullptr }
      };
      append_operation_panels (list);
      return list;
    }();
  return definitions;
}

struct panel_stack::state : std::enable_shared_from_this<state>
{
  catalog_store &store;
  std::shared_ptr<bound_image> image;
  panel_context context;
  std::vector<panel_definition> definitions;
  std::function<void (edit_session::snapshot)> compare;
  GtkWidget *root = gtk_box_new (GTK_ORIENTATION_VERTICAL, 6);
  GtkStack *tabs = GTK_STACK (gtk_stack_new ());
  GtkBox *modules, *quick, *history, *masks, *forms;
  std::function<void (panel_page)>
      reveal; // set while the pages are placed elsewhere
  module_hooks hooks;
  std::vector<row> rows;
  std::vector<edit_session::snapshot> snapshots;
  edit_events::subscription subscription;
  std::weak_ptr<canvas_claim> tool; // of the panel that asked last
  bool attached = true;
  std::uint64_t generation = 0;

  state (catalog_store &store, std::shared_ptr<bound_image> image,
         edit_events &events, exposure_facts facts, float baseline,
         std::span<const panel_definition> definitions,
         std::function<void (edit_session::snapshot)> compare)
      : store (store), image (std::move (image)),
        context{ this->image->document.editor, this->image->actions, events,
                 facts, baseline },
        definitions (definitions.begin (), definitions.end ()),
        compare (std::move (compare))
  {
    auto *switcher = gtk_stack_switcher_new ();
    gtk_stack_switcher_set_stack (GTK_STACK_SWITCHER (switcher), tabs);
    gtk_stack_set_vhomogeneous (tabs, false);
    gtk_box_append (GTK_BOX (root), switcher);
    gtk_box_append (GTK_BOX (root), GTK_WIDGET (tabs));
    auto page = [&] (const char *name, const char *label, const char *icon)
      {
        auto *box = gtk_box_new (GTK_ORIENTATION_VERTICAL, 4);
        auto *tab = gtk_stack_add_titled (tabs, box, name, label);
        gtk_stack_page_set_icon_name (tab, icon);
        return GTK_BOX (box);
      };
    modules = page ("modules", _ ("modules"), "view-list-symbolic");
    quick = page ("quick", _ ("quick access"), "starred-symbolic");
    history = page ("history", _ ("history"), "document-open-recent-symbolic");
    masks = page ("masks", _ ("masks"), "edit-select-all-symbolic");
    forms = GTK_BOX (gtk_box_new (GTK_ORIENTATION_VERTICAL, 4));
    gtk_box_append (masks, GTK_WIDGET (forms));
    gtk_widget_add_css_class (GTK_WIDGET (quick), "quick-access");
  }

  void
  attach (GtkBox *parent)
  {
    g_object_ref_sink (root);
    gtk_box_append (parent, root);
    g_signal_connect (tabs, "notify::visible-child",
                      G_CALLBACK (+[] (GtkStack *, GParamSpec *, state *s)
                                    { s->refresh_page (); }),
                      this);
    subscription = context.events.subscribe (
        [weak = weak_from_this ()] (const edit_event &event)
          {
            auto s = weak.lock ();
            auto *change = std::get_if<live_edit> (&event);
            if (s && change && change->session == s->context.editor.id ())
              s->refresh ();
          });
    refresh ();
  }

  void
  unbind ()
  {
    ++generation;
    if (const auto claim = tool.lock ())
      claim->end ();
    for (auto &r : rows)
      {
        cancel_dialog (r.menu);
        if (r.content.unbind)
          r.content.unbind ();
        if (r.quick.unbind)
          r.quick.unbind ();
      }
    rows.clear ();
    _clear (modules);
    _clear (quick);
  }

  void
  detach ()
  {
    attached = false;
    subscription.reset ();
    g_signal_handlers_disconnect_by_data (tabs, this);
    unbind ();
    if (reveal)
      for (auto *page : pages ())
        {
          g_signal_handlers_disconnect_by_data (page, this);
          gtk_box_remove (GTK_BOX (gtk_widget_get_parent (GTK_WIDGET (page))),
                          GTK_WIDGET (page));
        }
    if (auto *parent = gtk_widget_get_parent (root))
      gtk_box_remove (GTK_BOX (parent), root);
    g_object_unref (root);
  }

  std::array<GtkBox *, 4>
  pages () const
  {
    return { modules, quick, history, masks };
  }

  void
  place (const std::array<GtkBox *, 4> &boxes,
         std::function<void (panel_page)> show)
  {
    reveal = std::move (show);
    for (std::size_t i = 0; i < boxes.size (); ++i)
      {
        auto *page = GTK_WIDGET (pages ()[i]);
        g_object_ref (page);
        gtk_stack_remove (tabs, page);
        g_signal_connect (
            page, "map",
            G_CALLBACK (+[] (GtkWidget *, state *s) { s->refresh_page (); }),
            this);
        gtk_box_append (boxes[i], page);
        g_object_unref (page);
      }
    gtk_widget_set_visible (root, false);
  }

  void
  show (panel_page page)
  {
    if (reveal)
      reveal (page);
    else
      gtk_stack_set_visible_child (tabs,
                                   GTK_WIDGET (pages ()[unsigned (page)]));
  }

  bool
  visible (GtkBox *page) const
  {
    return reveal ? gtk_widget_get_mapped (GTK_WIDGET (page))
                  : gtk_stack_get_visible_child (tabs) == GTK_WIDGET (page);
  }

  action
  run (auto fn)
  {
    return [weak = weak_from_this (), epoch = generation, fn = std::move (fn)]
      {
        auto s = weak.lock ();
        if (!s || !s->attached || s->generation != epoch)
          return;
        try
          {
            fn (*s);
          }
        catch (const std::exception &e)
          {
            if (s->attached)
              ask (GTK_WIDGET (s->tabs), e.what (), {});
          }
      };
  }

  bool
  send (edit_command command)
  {
    return context.actions.send (context.editor.id (), std::move (command))
           == action_result::changed;
  }

  row *
  find (instance_id id)
  {
    auto it = std::ranges::find (rows, id, &row::id);
    return it == rows.end () ? nullptr : &*it;
  }

  bool
  focus (instance_id id)
  {
    auto *r = find (id);
    if (!r)
      return false;
    show (panel_page::modules);
    if (!r->content.widget)
      return gtk_widget_grab_focus (r->menu);
    gtk_toggle_button_set_active (GTK_TOGGLE_BUTTON (r->heading), true);
    return gtk_widget_grab_focus (r->heading);
  }

  bool
  reset (instance_id id)
  {
    const auto *r = find (id);
    if (!r || !r->definition || !r->definition->defaults || !context.find (id))
      return false;
    return send (
        replace_settings{ id, r->definition->defaults (context, id) });
  }

  bool
  preset (instance_id id, const std::string &name)
  {
    auto next = *context.editor.current ();
    if (!apply_preset (next, id, load_preset (store, name), context.facts))
      return false;
    return send (
        replace_settings{ id, present (find_instance (next, id)).params });
  }

  GtkPopover *
  menu (instance_id id)
  {
    const auto *r = find (id);
    if (!r || !gtk_widget_get_mapped (r->menu))
      return nullptr;
    const auto root = context.editor.current ();
    const auto *item = find_instance (*root, id);
    if (!item)
      return nullptr;
    std::vector<menu_action> choices;
    if (r->definition && r->definition->defaults)
      choices.push_back (
          { _ ("reset"), run ([id] (state &s) { s.reset (id); }) });
    if (std::holds_alternative<exposure> (item->params))
      for (const auto &name : style_names (store, true))
        choices.push_back (
            { name, run ([id, name] (state &s) { s.preset (id, name); }) });
    if (item != &root->stack.front ())
      choices.push_back (
          { _ ("move up"), run ([id, before = (item - 1)->id] (state &s)
                                  { s.send (reorder{ id, before }); }) });
    if (item != &root->stack.back ())
      {
        std::optional<instance_id> before;
        if (item + 1 != &root->stack.back ())
          before = (item + 2)->id;
        choices.push_back (
            { _ ("move down"), run ([id, before] (state &s)
                                      { s.send (reorder{ id, before }); }) });
      }
    if (hooks.menu)
      for (auto &entry : hooks.menu (id))
        choices.push_back (std::move (entry));
    choices.push_back (
        { _ ("remove"),
          run ([id] (state &s) { s.send (delete_instance{ id }); }) });
    auto *popover = popup_menu (r->menu, std::move (choices));
    bind_input (GTK_WIDGET (popover),
                { .key = [weak = weak_from_this (), id,
                          popover] (guint key, GdkModifierType mods)
                    {
                      auto s = weak.lock ();
                      if (!s || !s->attached
                          || !gtk_widget_get_mapped (GTK_WIDGET (popover))
                          || mods != GDK_CONTROL_MASK)
                        return false;
                      if (key == GDK_KEY_z)
                        return s->send (undo{});
                      if (key == GDK_KEY_r)
                        return s->reset (id);
                      return false;
                    } });
    return popover;
  }

  const panel_definition *
  definition (const settings &params) const
  {
    const auto *local = std::get_if<operation_values> (&params);
    auto it = std::ranges::find_if (
        definitions,
        [&] (const auto &def)
          {
            return def.matches ? def.matches (params)
                               : local && local->name == def.name;
          });
    return it == definitions.end () ? nullptr : &*it;
  }

  std::string
  label (const instance &item) const
  {
    const auto *def = definition (item.params);
    std::string title = def ? _ (def->label) : _ ("operation");
    return title + " "
           + (item.name.empty () ? std::to_string (item.id.value) : item.name);
  }

  void
  add (const instance &item)
  {
    const auto id = item.id;
    const auto *def = definition (item.params);
    auto *module = gtk_box_new (GTK_ORIENTATION_VERTICAL, 0);
    gtk_widget_add_css_class (module, "module");
    auto *header = gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 3);
    gtk_widget_add_css_class (header, "module-header");
    auto *enabled = gtk_check_button_new ();
    gtk_widget_set_sensitive (enabled,
                              !std::holds_alternative<demosaic> (item.params));
    const auto title = label (item);
    const auto description = title + " - " + _ ("enabled");
    gtk_accessible_update_property (GTK_ACCESSIBLE (enabled),
                                    GTK_ACCESSIBLE_PROPERTY_LABEL,
                                    description.c_str (), -1);
    gtk_box_append (GTK_BOX (header), enabled);
    if (def)
      gtk_box_append (GTK_BOX (header), module_icon (def->name));
    auto *heading = gtk_toggle_button_new ();
    auto *name = gtk_label_new (title.c_str ());
    gtk_widget_set_tooltip_text (heading, title.c_str ());
    gtk_label_set_ellipsize (GTK_LABEL (name), PANGO_ELLIPSIZE_END);
    gtk_label_set_xalign (GTK_LABEL (name), 0);
    gtk_button_set_child (GTK_BUTTON (heading), name);
    gtk_widget_add_css_class (heading, "flat");
    gtk_widget_set_hexpand (heading, true);
    gtk_box_append (GTK_BOX (header), heading);
    auto *menu = gtk_button_new_from_icon_name ("view-more-symbolic");
    gtk_widget_set_tooltip_text (menu, _ ("module actions"));
    _connect (menu, "clicked", run ([id] (state &s) { s.menu (id); }));
    gtk_box_append (GTK_BOX (header), menu);
    if (hooks.header)
      hooks.header (GTK_BOX (header), id);
    gtk_box_append (GTK_BOX (module), header);
    auto content
        = def && def->build ? def->build (context, id) : panel_content{};
    if (content.widget)
      {
        gtk_box_append (GTK_BOX (module), content.widget);
        g_signal_connect_object (
            heading, "toggled",
            G_CALLBACK (+[] (GtkToggleButton *button, GtkWidget *body)
                          {
                            const bool visible
                                = gtk_toggle_button_get_active (button);
                            gtk_widget_set_visible (body, visible);
                            auto *parent = gtk_widget_get_parent (body);
                            if (visible)
                              gtk_widget_add_css_class (parent, "expanded");
                            else
                              gtk_widget_remove_css_class (parent, "expanded");
                          }),
            content.widget, G_CONNECT_DEFAULT);
        gtk_toggle_button_set_active (GTK_TOGGLE_BUTTON (heading), true);
      }
    else
      {
        gtk_widget_set_can_target (heading, false);
        gtk_widget_set_focusable (heading, false);
      }
    gtk_box_append (modules, module);

    gtk_check_button_set_active (GTK_CHECK_BUTTON (enabled), item.enabled);
    auto toggle = run (
        [id] (state &s)
          {
            const auto root = s.context.editor.current ();
            const auto *it = find_instance (*root, id);
            const auto *r = s.find (id);
            if (!it || !r)
              return;
            auto *button = GTK_CHECK_BUTTON (r->enabled);
            if (gtk_check_button_get_active (button) == it->enabled)
              return;
            if (!s.send (set_enabled{ id, !it->enabled }))
              gtk_check_button_set_active (button, it->enabled);
          });
    _connect (enabled, "toggled", std::move (toggle));
    auto projection
        = def && def->quick ? def->quick (context, id) : panel_content{};
    if (projection.widget)
      gtk_box_append (quick, projection.widget);
    rows.push_back ({ id, def, heading, enabled, menu, std::move (content),
                      std::move (projection) });
  }

  void
  refresh ()
  {
    const auto root = context.editor.current ();
    if (!std::ranges::equal (rows, root->stack, {}, &row::id, &instance::id))
      {
        unbind ();
        for (const auto &item : root->stack)
          add (item);
      }
    for (std::size_t i = 0; i < rows.size (); ++i)
      {
        const auto &item = root->stack[i];
        auto &r = rows[i];
        gtk_check_button_set_active (GTK_CHECK_BUTTON (r.enabled),
                                     item.enabled);
        if (r.content.refresh)
          r.content.refresh (item);
        if (r.quick.refresh)
          r.quick.refresh (item);
      }
    refresh_page ();
  }

  void
  refresh_page ()
  {
    if (visible (history))
      show_history ();
    if (visible (masks))
      show_masks ();
  }

  void
  show_history ()
  {
    _clear (history);
    const auto accepted = context.editor.accepted ();
    const auto revisions = context.editor.revisions ();
    for (std::size_t i = 0; i < revisions.size (); ++i)
      {
        const auto &root = revisions[i];
        std::string title = _ ("original");
        if (i)
          {
            const auto &previous = revisions[i - 1]->stack;
            const auto change = std::ranges::mismatch (previous, root->stack);
            if (root->stack.size () < previous.size ())
              title = _ ("remove operation");
            else if (change.in2 == root->stack.end ())
              title = _ ("edit settings");
            else
              title = label (*change.in2);
          }
        title = std::to_string (i) + "   " + title;
        auto *entry
            = _button (title, run ([root] (state &s)
                                     { s.send (select_revision{ root }); }));
        if (root == accepted)
          gtk_widget_add_css_class (entry, "suggested-action");
        gtk_box_append (history, entry);
      }
    auto *save = _button (_ ("take snapshot"),
                          run (
                              [] (state &s)
                                {
                                  s.snapshots.push_back (
                                      s.context.editor.accepted ());
                                  s.show_history ();
                                }));
    gtk_box_append (history, save);
    for (std::size_t i = 0; i < snapshots.size (); ++i)
      {
        const auto name = std::string (_ ("compare snapshot")) + " "
                          + std::to_string (i + 1);
        gtk_box_append (history,
                        _button (name, run ([saved = snapshots[i]] (state &s)
                                              { s.compare (saved); })));
      }
  }

  void
  show_masks ()
  {
    _clear (forms);
    const auto image = context.editor.current ();
    for (const auto &[id, part] : image->masks)
      {
        // a valid mask has a producer
        const auto &producer = present (find_instance (*image, part.producer));
        const auto title
            = (part.name.empty ()
                   ? std::string (_ ("mask")) + " " + std::to_string (id.value)
                   : part.name)
              + "   " + label (producer);
        gtk_box_append (
            forms, _button (title, run ([producer = part.producer] (state &s)
                                          { s.focus (producer); })));
      }
  }
};

panel_stack::panel_stack (GtkBox *parent, catalog_store &store,
                          std::shared_ptr<bound_image> image,
                          edit_events &events, exposure_facts facts,
                          float baseline,
                          std::span<const panel_definition> definitions,
                          std::function<void (edit_session::snapshot)> compare,
                          decltype (panel_context::pick) pick,
                          decltype (panel_context::pick_area) pick_area,
                          std::shared_ptr<const input_facts> source,
                          decltype (panel_context::take_canvas) take_canvas,
                          module_hooks hooks)
    : binding (std::make_shared<state> (store, std::move (image), events,
                                        facts, baseline, definitions,
                                        std::move (compare)))
{
  binding->context.pick = std::move (pick);
  binding->context.pick_area = std::move (pick_area);
  binding->context.source = std::move (source);
  if (take_canvas)
    binding->context.take_canvas
        = [weak = std::weak_ptr (binding),
           take = std::move (take_canvas)] (canvas_tool tool)
      {
        auto claim = take (std::move (tool));
        if (const auto s = weak.lock ())
          s->tool = claim;
        return claim;
      };
  binding->hooks = std::move (hooks);
  binding->attach (parent);
}

panel_stack::~panel_stack () { binding->detach (); }

GtkWidget *
panel_stack::control (instance_id id) const
{
  const auto *r = binding->find (id);
  return r ? r->content.primary : nullptr;
}

GtkBox *
panel_stack::mask_tools () const
{
  return binding->masks;
}

void
panel_stack::show (panel_page page)
{
  binding->show (page);
}
void
panel_stack::place (const std::array<GtkBox *, 4> &boxes,
                    std::function<void (panel_page)> reveal)
{
  binding->place (boxes, std::move (reveal));
}

bool
panel_stack::focus (instance_id id)
{
  return binding->focus (id);
}
bool
panel_stack::reset (instance_id id)
{
  return binding->reset (id);
}
bool
panel_stack::preset (instance_id id, const std::string &name)
{
  return binding->preset (id, name);
}
GtkPopover *
panel_stack::menu (instance_id id)
{
  return binding->menu (id);
}
}
