/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ui/gtk_ffi.hpp"
#include "ui/gui/desktop/curve.h"
#include "ui/gui/desktop/dialogs.h"
#include "ui/gui/desktop/theme.h"
#include "ui/libs/modulegroups.hpp"
#include "ui/panels/color_boundary.hpp"
#include "ui/panels/operation_gui.hpp"

#include <algorithm>
#include <glib/gi18n.h>
#include <set>
#include <utility>

namespace dt
{
namespace
{
using action = std::function<void ()>;

GtkWidget *
_button (const std::string &text, action run)
{
  auto *button = gtk_button_new_with_label (text.c_str ());
  gtk_label_set_ellipsize (
      GTK_LABEL (gtk_button_get_child (GTK_BUTTON (button))),
      PANGO_ELLIPSIZE_END);
  gtk_widget_set_tooltip_text (button, text.c_str ());
  gtk::on (button, "clicked", std::move (run));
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
  const auto first
      = std::ranges::find_if (image->stack, [] (const instance &i)
                                { return i.params.is<exposure_settings> (); });
  return default_exposure (first != image->stack.end () && first->id == id,
                           image->input.kind != input_kind::rgb,
                           image->input.kind == input_kind::monochrome,
                           c.baseline);
}

panel_content
_quick_exposure (const panel_context &c, instance_id id)
{
  const auto defaults = _exposure_defaults (c, id).as<exposure_settings> ();
  auto *ev = exposure_control ({ id, exposure_field::ev }, c.editor, c.actions,
                               c.events, defaults);
  return { ev, [ev] { unbind_exposure (ev); }, {}, ev };
}

panel_content
_exposure (const panel_context &c, instance_id id)
{
  auto *body = gtk_box_new (GTK_ORIENTATION_VERTICAL, 0);
  const auto defaults = _exposure_defaults (c, id).as<exposure_settings> ();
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

struct row
{
  instance_id id;
  const panel_definition *definition;
  GtkWidget *heading, *enabled, *menu;
  panel_content content, quick;
};

struct color_row
{
  const color_panel *definition;
  GtkWidget *heading, *menu;
  color_controls content;
};

// the header of a module, and what it opens
struct frame
{
  GtkWidget *module = gtk_box_new (GTK_ORIENTATION_VERTICAL, 0);
  GtkWidget *header = gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 3);
  GtkWidget *heading = gtk_toggle_button_new ();
  GtkWidget *menu = gtk_button_new_from_icon_name ("view-more-symbolic");

  // the switch and the icon can be null
  frame (const char *title, GtkWidget *enabled, const char *icon,
         action open_menu)
  {
    gtk_widget_add_css_class (module, "module");
    gtk_widget_add_css_class (header, "module-header");
    if (enabled)
      gtk_box_append (GTK_BOX (header), enabled);
    if (icon)
      gtk_box_append (GTK_BOX (header), module_icon (icon));
    auto *name = gtk_label_new (title);
    gtk_widget_set_tooltip_text (heading, title);
    gtk_label_set_ellipsize (GTK_LABEL (name), PANGO_ELLIPSIZE_END);
    gtk_label_set_xalign (GTK_LABEL (name), 0);
    gtk_button_set_child (GTK_BUTTON (heading), name);
    gtk_widget_add_css_class (heading, "flat");
    gtk_widget_set_hexpand (heading, true);
    gtk_box_append (GTK_BOX (header), heading);
    gtk_widget_set_tooltip_text (menu, _ ("module actions"));
    gtk::on (menu, "clicked", std::move (open_menu));
    gtk_box_append (GTK_BOX (header), menu);
    gtk_box_append (GTK_BOX (module), header);
  }

  void
  fill (GtkWidget *content, bool open) const
  {
    gtk_box_append (GTK_BOX (module), content);
    gtk::on (heading, "toggled",
             [weak = gtk::weak (content)] (GtkToggleButton *button)
               {
                 auto *body = weak.get ();
                 if (!body)
                   return;
                 const bool visible = gtk_toggle_button_get_active (button);
                 gtk_widget_set_visible (body, visible);
                 auto *parent = gtk_widget_get_parent (body);
                 if (visible)
                   gtk_widget_add_css_class (parent, "expanded");
                 else
                   gtk_widget_remove_css_class (parent, "expanded");
               });
    gtk_widget_set_visible (content, open);
    gtk_toggle_button_set_active (GTK_TOGGLE_BUTTON (heading), open);
  }
};
}

std::span<const panel_definition>
editor_panels ()
{
  static const auto definitions = []
    {
      std::vector<panel_definition> list{ { "exposure", N_ ("exposure"),
                                            _exposure, _exposure_defaults,
                                            _quick_exposure } };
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
  GtkBox *modules, *quick, *history, *masks;
  std::function<void (panel_page)>
      reveal; // set while the pages are placed elsewhere
  module_hooks hooks;
  std::vector<row> rows;
  std::optional<color_document> document;
  std::vector<color_row> colors;
  std::set<const color_panel *> opened; // kept when the rows are made again
  std::vector<edit_session::snapshot> snapshots;
  edit_events::subscription subscription;
  gtk::connections links;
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
    gtk_widget_add_css_class (GTK_WIDGET (quick), "quick-access");
  }

  void
  attach (GtkBox *parent)
  {
    g_object_ref_sink (root);
    gtk_box_append (parent, root);
    links.push_back (gtk::connect (tabs, "notify::visible-child",
                                   [this] { refresh_page (); }));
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
    opened.clear ();
    for (auto &r : colors)
      {
        if (gtk_toggle_button_get_active (GTK_TOGGLE_BUTTON (r.heading)))
          opened.insert (r.definition);
        cancel_dialog (r.menu);
        r.content.unbind ();
      }
    rows.clear ();
    colors.clear ();
    _clear (modules);
    _clear (quick);
  }

  void
  detach ()
  {
    attached = false;
    subscription.reset ();
    links.clear ();
    unbind ();
    if (reveal)
      for (auto *page : pages ())
        gtk_box_remove (GTK_BOX (gtk_widget_get_parent (GTK_WIDGET (page))),
                        GTK_WIDGET (page));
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
        links.push_back (
            gtk::connect (page, "map", [this] { refresh_page (); }));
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
  preset (instance_id id, const partial_settings &choice)
  {
    const auto next = apply_preset (*context.editor.current (), id, choice);
    return next
           && send (replace_settings{
               id, present (find_instance (**next, id)).params });
  }

  bool
  preset (instance_id id, const std::string &name)
  {
    const auto *item = context.find (id);
    return item && preset (id, load_preset (store, item->params.name, name));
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
    const auto names = preset_names (store, item->params.name);
    const auto &spec = operation (item->params.name);
    for (const auto &choice : spec.presets)
      {
        std::string label = _ (choice.label);
        if (std::ranges::contains (names, label))
          label += _ (" (built-in)");
        choices.push_back (
            { std::move (label),
              run (
                  [id, &spec, &choice] (state &s)
                    {
                      s.preset (
                          id, { dt::preset (spec.name, choice), choice.keys });
                    }) });
      }
    for (const auto &name : names)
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
    return open_menu (r->menu, std::move (choices),
                      [id] (state &s) { return s.reset (id); });
  }

  GtkPopover *
  open_menu (GtkWidget *button, std::vector<menu_action> choices,
             std::function<bool (state &)> reset)
  {
    auto *popover = popup_menu (button, std::move (choices));
    bind_input (GTK_WIDGET (popover),
                { .key = [weak = weak_from_this (), reset = std::move (reset),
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
                        return reset (*s);
                      return false;
                    } });
    return popover;
  }

  color_row *
  find (const color_panel &panel)
  {
    const auto it = std::ranges::find (colors, &panel, &color_row::definition);
    return it == colors.end () ? nullptr : &*it;
  }

  bool
  focus (const color_panel &panel)
  {
    const auto *r = find (panel);
    if (!r)
      return false;
    show (panel_page::modules);
    gtk_toggle_button_set_active (GTK_TOGGLE_BUTTON (r->heading), true);
    return gtk_widget_grab_focus (r->heading);
  }

  bool
  reset (const color_panel &panel)
  {
    const auto changed = send (
        set_colors{ panel.defaults (context.editor.current ()->input) });
    // also discard an unfinished file choice if the defaults already apply
    if (auto *r = find (panel))
      r->content.refresh (true);
    return changed;
  }

  void
  preset (const color_panel &panel, const std::string &name)
  {
    const auto [colors, profiles]
        = load_color_preset (store, panel.name, name);
    present (document).change (colors, profiles);
  }

  GtkPopover *
  menu (const color_panel &panel)
  {
    const auto *r = find (panel);
    if (!r || !gtk_widget_get_mapped (r->menu))
      return nullptr;
    std::vector<menu_action> choices{
      { _ ("reset"), run ([&panel] (state &s) { s.reset (panel); }) }
    };
    for (const auto &name : preset_names (store, panel.name))
      choices.push_back ({ name, run ([&panel, name] (state &s)
                                        { s.preset (panel, name); }) });
    return open_menu (r->menu, std::move (choices),
                      [&panel] (state &s) { return s.reset (panel); });
  }

  void
  add (const color_panel &panel)
  {
    const frame f (_ (panel.label), nullptr, panel.name,
                   run ([&panel] (state &s) { s.menu (panel); }));
    auto content = panel.build (*document);
    // most photographs need no other colors, so it is the user who opens it
    f.fill (content.widget, opened.contains (&panel));
    gtk_box_append (modules, f.module);
    colors.push_back ({ &panel, f.heading, f.menu, std::move (content) });
  }

  const panel_definition *
  definition (const settings &params) const
  {
    auto it = std::ranges::find_if (definitions, [&] (const auto &def)
                                      { return params.name == def.name; });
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
    auto *enabled = gtk_check_button_new ();
    const auto &spec = operation (item.params.name);
    gtk_widget_set_sensitive (enabled, spec.reads == spec.gives);
    const auto title = label (item);
    gtk::attach<field_address> (enabled, id, "");
    const auto description = title + " - " + _ ("enabled");
    gtk_accessible_update_property (GTK_ACCESSIBLE (enabled),
                                    GTK_ACCESSIBLE_PROPERTY_LABEL,
                                    description.c_str (), -1);
    const frame f (title.c_str (), enabled, def ? def->name : nullptr,
                   run ([id] (state &s) { s.menu (id); }));
    gtk::attach<field_address> (f.heading, id, "");
    if (hooks.header)
      hooks.header (GTK_BOX (f.header), id);
    auto content
        = def && def->build ? def->build (context, id) : panel_content{};
    if (content.widget && hooks.blend && spec.reads == picture::rgb
        && !spec.geometry)
      {
        auto *body = GTK_BOX (gtk_box_new (GTK_ORIENTATION_VERTICAL, 0));
        gtk_box_append (body, content.widget);
        hooks.blend (GTK_BOX (f.header), body, id);
        f.fill (GTK_WIDGET (body), true);
      }
    else if (content.widget)
      f.fill (content.widget, true);
    else
      {
        gtk_widget_set_can_target (f.heading, false);
        gtk_widget_set_focusable (f.heading, false);
      }
    gtk_box_append (modules, f.module);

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
    gtk::on (enabled, "toggled", std::move (toggle));
    auto projection
        = def && def->quick ? def->quick (context, id) : panel_content{};
    if (projection.widget)
      gtk_box_append (quick, projection.widget);
    rows.push_back ({ id, def, f.heading, enabled, f.menu, std::move (content),
                      std::move (projection) });
  }

  void
  refresh ()
  {
    const auto root = context.editor.current ();
    if ((document && colors.empty ())
        || !std::ranges::equal (rows, root->stack, {}, &row::id,
                                &instance::id))
      {
        unbind ();
        // the input is read once there is rgb
        const auto rgb = std::ranges::find_if (
            root->stack, [] (const instance &item)
              { return operation (item.params.name).reads == picture::rgb; });
        for (auto it = root->stack.begin ();; ++it)
          {
            if (it == rgb && document)
              add (input_colors);
            if (it == root->stack.end ())
              break;
            add (*it);
          }
        if (document)
          add (output_colors);
      }
    for (auto &r : colors)
      r.content.refresh (false);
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
            if (const auto *panel = changed_colors (*revisions[i - 1], *root))
              title = _ (panel->label);
            else if (root->stack.size () < previous.size ())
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

};

panel_stack::panel_stack (GtkBox *parent, catalog_store &store,
                          std::shared_ptr<bound_image> image,
                          edit_events &events, exposure_facts facts,
                          float baseline,
                          std::span<const panel_definition> definitions,
                          std::function<void (edit_session::snapshot)> compare,
                          decltype (panel_context::pick) pick,
                          decltype (panel_context::pick_area) pick_area,
                          std::shared_ptr<const decoded_image> original,
                          decltype (panel_context::take_canvas) take_canvas,
                          module_hooks hooks, work_queue *workers)
    : binding (std::make_shared<state> (store, std::move (image), events,
                                        facts, baseline, definitions,
                                        std::move (compare)))
{
  binding->context.workers = workers;
  binding->context.preferences = hooks.preferences;
  binding->context.pick = std::move (pick);
  binding->context.pick_area = std::move (pick_area);
  if (workers)
    binding->document.emplace (binding->image, original, *workers);
  binding->context.original = std::move (original);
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
panel_stack::field (instance_id id, std::string_view key) const
{
  const auto *r = binding->find (id);
  if (!r)
    return nullptr;
  const auto find = [&] (this const auto &self, GtkWidget *w) -> GtkWidget *
    {
      if (!w)
        return nullptr;
      if (const auto *field = gtk::attached<field_address> (w))
        return field->key == key ? w : nullptr;
      for (auto *child = gtk_widget_get_first_child (w); child;
           child = gtk_widget_get_next_sibling (child))
        if (auto *field = self (child))
          return field;
      return nullptr;
    };
  return find (r->content.widget);
}

std::optional<instance_id>
panel_stack::focused () const
{
  auto *root = gtk_widget_get_root (GTK_WIDGET (binding->modules));
  auto *focus = root ? gtk_root_get_focus (root) : nullptr;
  if (focus)
    for (const auto &r : binding->rows)
      if (gtk_widget_is_ancestor (focus, gtk_widget_get_parent (r.heading))
          || (r.content.widget
              && (focus == r.content.widget
                  || gtk_widget_is_ancestor (focus, r.content.widget)))
          || (r.quick.widget
              && (focus == r.quick.widget
                  || gtk_widget_is_ancestor (focus, r.quick.widget))))
        return r.id;
  return {};
}

bool
panel_stack::expanded (instance_id id) const
{
  const auto *r = binding->find (id);
  return r && gtk_toggle_button_get_active (GTK_TOGGLE_BUTTON (r->heading));
}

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
bool
panel_stack::focus (const color_panel &panel)
{
  return binding->focus (panel);
}
bool
panel_stack::reset (const color_panel &panel)
{
  return binding->reset (panel);
}
void
panel_stack::preset (const color_panel &panel, const std::string &name)
{
  binding->preset (panel, name);
}
GtkPopover *
panel_stack::menu (const color_panel &panel)
{
  return binding->menu (panel);
}
}
