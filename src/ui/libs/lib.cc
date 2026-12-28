/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "runtime/analysis.h"
#include "ui/gtk_ffi.hpp"
#include "ui/gui/desktop/curve.h"
#include "ui/gui/desktop/dialogs.h"
#include "ui/gui/desktop/theme.h"
#include "ui/gui/import_metadata.hpp"
#include "ui/gui/presets.hpp"
#include "ui/gui/settings.hpp"
#include "ui/libs/history.hpp"
#include "ui/libs/modulegroups.hpp"
#include "ui/panels/color_boundary.hpp"
#include "ui/panels/operation_gui.hpp"

#include <algorithm>
#include <cmath>
#include <format>
#include <glib/gi18n.h>
#include <set>
#include <utility>

namespace dt
{
namespace
{
using action = std::function<void ()>;

void
_clear (GtkBox *box)
{
  while (auto *widget = gtk_widget_get_first_child (GTK_WIDGET (box)))
    gtk_box_remove (box, widget);
}

struct row
{
  instance_id id;
  const panel_definition *definition;
  GtkWidget *heading, *enabled, *menu;
  panel_content content, quick;
  bool blend;
  bool overlay = false;
  GtkWidget *
  module () const
  {
    return gtk_widget_get_parent (gtk_widget_get_parent (heading));
  }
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

graph_sizing
panel_context::graph (const setting<int> &height) const
{
  return { preferences ? preferences->get (height) : height.initial,
           height.minimum, height.maximum,
           [store = preferences, height] (int value)
             {
               if (store)
                 store->set (height, value);
             } };
}

graph_sizing
panel_context::graph (instance_id id) const
{
  const auto group
      = std::format ("plugins/darkroom/{}", present (find (id)).params.name);
  const auto key = std::format ("graphheight_{}", id.value);
  const setting<int> height{
    group.c_str (), key.c_str (), N_ ("graph height"), 0, 100, 600
  };
  return { preferences ? preferences->get (height) : 0, 100, 600,
           [store = preferences, group, key] (int value)
             {
               if (store)
                 store->set_text (group, key, std::to_string (value));
             } };
}

bool
panel_context::linear_histogram () const
{
  return preferences
         && preferences->text ("plugins/darkroom/histogram", "histogram")
                == "linear";
}

void
draw_input_histogram (const paint_context &ctx, const scope_counts &counts,
                      bool linear, std::optional<int> channel, bool lab,
                      double base)
{
  const auto first = channel.value_or (0);
  const int end = channel ? first + 1 : 3;
  std::uint32_t largest = 0;
  for (int c = first; c < end; ++c)
    for (int i = 0; i < scope_counts::bins; ++i)
      largest = std::max (largest, counts.at (c, i));
  if (!largest)
    return;
  const auto scale
      = [linear] (double n) { return linear ? n : std::log1p (n); };
  const auto max = scale (largest);
  constexpr std::array<GdkRGBA, 3> colors{
    { { 1, .25f, .25f, 1 }, { .25f, 1, .25f, 1 }, { .25f, .5f, 1, 1 } }
  };
  auto *cr = ctx.cr;
  cairo_push_group (cr);
  cairo_set_operator (cr, CAIRO_OPERATOR_ADD);
  for (int c = first; c < end; ++c)
    {
      cairo_move_to (cr, 0, ctx.height);
      for (int i = 0; i < scope_counts::bins; ++i)
        {
          const double t = double (i) / (scope_counts::bins - 1);
          const double x
              = base ? std::log1p (base * t) / std::log1p (base) : t;
          const auto y = scale (counts.at (c, i)) / max;
          cairo_line_to (cr, ctx.width * x, ctx.height - (ctx.height - 5) * y);
        }
      cairo_line_to (cr, ctx.width, ctx.height);
      cairo_close_path (cr);
      if (lab)
        cairo_set_source_rgb (cr, .95, .95, .95);
      else
        gdk_cairo_set_source_rgba (cr, &colors[c]);
      cairo_fill (cr);
    }
  cairo_pop_group_to_source (cr);
  cairo_paint_with_alpha (cr, .2);
}

namespace ops
{
settings exposure_defaults (const panel_context &, instance_id);
}

std::span<const panel_definition>
editor_panels ()
{
  static const auto definitions = []
    {
      std::vector<panel_definition> list;
      append_operation_panels (list);
      std::ranges::find (list, std::string_view (exposure_settings::name),
                         &panel_definition::name)
          ->defaults = ops::exposure_defaults;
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
  std::optional<history_panel> timeline;
  std::vector<row> rows;
  slider_profile sliders;
  recipe_name last_preset;
  std::optional<color_document> document;
  std::vector<color_row> colors;
  std::set<const color_panel *> opened; // kept when the rows are made again
  edit_events::subscription subscription;
  gtk::connections links;
  std::weak_ptr<canvas_claim> tool;
  std::optional<instance_id> owner, selected;
  struct application
  {
    apply_revision change;
    revision_resources resources;
    std::function<void (edit_session::snapshot)> preview;
  };
  std::optional<job<application>> loading;
  gtk::wakeup loaded{ [this]
                        {
                          if (auto done = take_finished (loading))
                            shared_from_this ()->install (done->get ());
                        } };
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
    context.actions.history_changed = [weak = weak_from_this ()]
      {
        if (auto s = weak.lock (); s && s->timeline)
          s->timeline->refresh ();
      };
    subscription = context.events.subscribe (
        [weak = weak_from_this ()] (const edit_event &event)
          {
            auto s = weak.lock ();
            auto *change = std::get_if<live_edit> (&event);
            if (s && change && change->session == s->context.editor.id ())
              {
                s->cancel_recipe ();
                s->refresh ();
              }
          });
    refresh ();
  }

  void
  publish (const operation_readings &readings)
  {
    for (auto &r : rows)
      {
        const auto it = readings.find (r.id);
        const auto *value = it == readings.end () ? nullptr : &it->second;
        if (r.content.input_histogram)
          r.content.input_histogram (value ? &value->as<scope_counts> ()
                                           : nullptr);
        if (r.content.reading)
          r.content.reading (value);
      }
  }

  void
  select (std::optional<instance_id> id)
  {
    const auto previous = std::exchange (selected, id);
    if (previous && previous != id)
      if (auto *r = find (*previous))
        {
          gtk_widget_remove_css_class (r->module (), "focused");
          if (std::exchange (r->overlay, false))
            r->content.focus (false);
        }
    if (id)
      if (auto *r = find (*id))
        {
          gtk_widget_add_css_class (r->module (), "focused");
          const auto *item = context.find (*id);
          const bool on = item && item->enabled && r->content.focus
                          && gtk_toggle_button_get_active (
                              GTK_TOGGLE_BUTTON (r->heading));
          if (std::exchange (r->overlay, on) != on)
            r->content.focus (on);
        }
  }

  void
  release (row &r)
  {
    if (selected == r.id)
      selected.reset ();
    if (owner == r.id)
      if (const auto claim = tool.lock ())
        claim->end ();
    cancel_dialog (r.menu);
    if (r.content.unbind)
      r.content.unbind ();
    if (r.quick.unbind)
      r.quick.unbind ();
    gtk_box_remove (modules, r.module ());
    if (r.quick.widget)
      gtk_box_remove (quick, r.quick.widget);
  }

  void
  unbind ()
  {
    ++generation;
    publish ({});
    for (auto &r : rows)
      release (r);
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
    cancel_recipe ();
    subscription.reset ();
    context.actions.history_changed = {};
    timeline.reset ();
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
    select (id);
    return gtk_widget_grab_focus (r->heading);
  }

  bool
  reset (instance_id id)
  {
    const auto *r = find (id);
    if (!r || !r->definition || !r->definition->defaults || !context.find (id))
      return false;
    const auto result = context.actions.send (
        context.editor.id (),
        replace_settings{ .target = id,
                          .params = r->definition->defaults (context, id),
                          .enable = activation::always });
    if (result == action_result::changed || result == action_result::unchanged)
      if (const auto *current = find (id); current && current->content.reset)
        current->content.reset ();
    return result == action_result::changed;
  }

  void
  cancel_recipe ()
  {
    if (loading)
      loading->cancel ();
    loading.reset ();
  }

  bool
  install (application item)
  {
    if (context.editor.current () != item.change.before)
      return false;
    auto &owned = image->document.resources;
    owned.assets.merge (item.resources.assets);
    owned.revisions.merge (item.resources.revisions);
    for (auto &[id, original] : item.resources.originals)
      owned.originals.insert_or_assign (id, std::move (original));
    if (item.preview)
      {
        item.preview (item.change.after);
        return true;
      }
    return send (std::move (item.change));
  }

  bool
  apply_recipe (valid_edit next, revision_resources resources,
                std::function<void (edit_session::snapshot)> preview = {})
  {
    cancel_recipe ();
    const auto &known = image->document.resources.originals;
    std::erase_if (resources.originals,
                   [&] (const auto &entry)
                     {
                       auto it = known.find (entry.first);
                       return it != known.end () && it->second;
                     });
    application item{ { context.editor.current (), std::move (next) },
                      std::move (resources),
                      std::move (preview) };
    if (std::ranges::all_of (item.resources.originals, [] (const auto &entry)
                               { return entry.second.has_value (); }))
      return install (std::move (item));

    // a catalog style owns its layers but only names their originals. pin
    // the missing inputs before publishing anything to the live editor
    if (!context.workers)
      throw unavailable_original ();
    loading = context.workers->submit (
        [path = store.file (),
         item = std::move (item)] (std::stop_token stop) mutable
          {
            auto reader = catalog_store::read_only (path);
            for (auto &[id, original] : item.resources.originals)
              if (!original)
                {
                  check_canceled (stop);
                  auto found = resolve_source (reader, id);
                  if (auto *file = std::get_if<resolved_source> (&found))
                    original = std::move (file->source);
                  else
                    throw unavailable_original ();
                }
            return std::move (item);
          },
        loaded.remote ());
    if (!loading)
      throw std::runtime_error (_ ("image queue closed"));
    return true;
  }

  bool
  preset (instance_id id, const partial_settings &choice,
          revision_resources resources = {}, bool preview = false)
  {
    const auto next
        = checked (apply_preset (*context.editor.current (), id, choice));
    return apply_recipe (next, std::move (resources),
                         preview ? compare : nullptr);
  }

  bool
  preset (instance_id id, const std::string &name, bool preview = false)
  {
    const auto *item = context.find (id);
    if (!item)
      return false;
    revision_resources resources;
    const auto choice
        = load_preset (store, item->params.name, name, &resources);
    const auto operation = item->params.name;
    const bool applied = preset (id, choice, std::move (resources), preview);
    if (applied && !preview)
      last_preset = { operation, name };
    return applied;
  }

  bool
  automatic (instance_id id, const std::string &key)
  {
    const auto *item = context.find (id);
    if (!item)
      return false;
    const auto &spec = operation (item->params.name);
    auto settings = item->params;
    if (auto selected = automatic_preset (
            store, spec.name,
            read_metadata (store, context.editor.current ()->source)))
      {
        const auto &choice = selected->settings;
        if (!std::ranges::contains (choice.keys, key))
          return false;
        settings.patch ({ { key, choice.values.fields.at (key) } });
      }
    else
      {
        const auto *r = find (id);
        const auto chosen = workflow (store);
        if (!r || !r->definition || !r->definition->defaults
            || context.editor.current ()->input.kind == input_kind::rgb
            || !(spec.workflow == chosen
                 || (spec.scene_default && chosen < pixel_workflow::display)))
          return false;
        settings.patch (
            { { key,
                r->definition->defaults (context, id).fields.at (key) } });
      }
    return context.actions.send (context.editor.id (),
                                 replace_settings{ id, std::move (settings) })
           != action_result::rejected;
  }

  void
  bind_presets (GtkWidget *widget)
  {
    if (!widget)
      return;
    if (const auto *field = gtk::attached<field_address> (widget);
        field && !field->key.empty ())
      bauhaus::set_preset (
          widget,
          [weak = weak_from_this (), epoch = generation, address = *field]
            {
              auto s = weak.lock ();
              return s && s->attached && s->generation == epoch
                     && s->automatic (address.id, address.key);
            });
    for (auto *child = gtk_widget_get_first_child (widget); child;
         child = gtk_widget_get_next_sibling (child))
      bind_presets (child);
  }

  bool
  preference (const setting<bool> &option) const
  {
    return context.preferences ? context.preferences->get (option)
                               : option.initial;
  }

  void
  edit_personal (instance_id id, const std::string &name = {})
  {
    edit_preset (find (id)->menu, store, context.editor.current (), id,
                 image->document.resources, name,
                 preference (ask_delete_preset));
  }

  void
  update_personal (instance_id id, const std::string &name)
  {
    const auto operation = context.find (id)->params.name;
    const auto previous = load_preset (store, operation, name);
    const auto next
        = capture_preset (context.editor.current (), id, previous.keys,
                          previous.blend.has_value ());
    auto save = run (
        [operation, name, next] (state &s)
          {
            save_preset (s.store, name, next, s.image->document.resources,
                         recipe_settings (s.store, operation, name), name);
          });
    if (preference (ask_delete_preset))
      confirm (find (id)->menu, _ ("update preset?"), name.c_str (), save);
    else
      save ();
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
    const auto facts = read_metadata (store, root->source);
    const auto names = matching_presets (store, item->params.name, facts);
    const auto &spec = operation (item->params.name);
    const auto chosen = workflow (store);
    const auto builtin = choices.size ();
    const auto caption = [&] (std::string label)
      {
        if (std::ranges::contains (names, label))
          label += _ (" (built-in)");
        return label;
      };
    if (!preference (hide_builtins))
      {
        if (spec.scene_default && context.facts.sensor
            && chosen < pixel_workflow::display)
          choices.push_back (
              { caption (_ ("scene-referred default")),
                run (
                    [id] (state &s)
                      {
                        const auto *r = s.find (id);
                        auto values = r->definition->defaults (s.context, id);
                        std::vector<std::string> keys;
                        for (const auto &[key, value] : values.fields)
                          keys.push_back (key);
                        s.preset (id, { std::move (values), std::move (keys),
                                        true, preset_blend{} });
                      }) });
        for (const auto &choice : spec.presets)
          {
            if ((spec.scene_default
                 && !(context.original && context.original->integer_mosaic ()))
                || !eligible (choice, facts, item->params,
                              image->document.resources))
              continue;
            choices.push_back (
                { caption (_ (choice.label)),
                  run ([id, &spec, &choice] (state &s)
                         { s.preset (id, builtin_preset (spec, choice)); }) });
          }
      }
    sort_presets (std::span (choices).subspan (builtin));
    const auto personal = choices.size ();
    std::string active;
    for (const auto &name : names)
      {
        choices.push_back (
            { name, run ([id, name] (state &s) { s.preset (id, name); }) });
        const auto current = load_preset (store, spec.name, name);
        if (const auto after = apply_preset (*root, id, current);
            after && **after == *root)
          active = name;
      }
    sort_presets (std::span (choices).subspan (personal));
    if (!preference (builtins_first))
      std::rotate (choices.begin () + builtin, choices.begin () + personal,
                   choices.end ());
    if (!active.empty ())
      {
        choices.push_back ({ _ ("edit this preset..."),
                             run ([id, active] (state &s)
                                    { s.edit_personal (id, active); }) });
        choices.push_back (
            { _ ("delete this preset"),
              run (
                  [id, active] (state &s)
                    {
                      delete_preset (
                          s.find (id)->menu, s.store,
                          { s.context.find (id)->params.name, active },
                          s.preference (ask_delete_preset));
                    }) });
      }
    else
      {
        choices.push_back (
            { _ ("store new preset..."),
              run ([id] (state &s) { s.edit_personal (id); }) });
        if (last_preset.operation == spec.name
            && std::ranges::contains (names, last_preset.name))
          choices.push_back (
              { std::string (_ ("update preset")) + " " + last_preset.name,
                run ([id, name = last_preset.name] (state &s)
                       { s.update_personal (id, name); }) });
      }
    choices.push_back (
        { _ ("manage presets..."),
          run (
              [id] (state &s)
                {
                  auto weak = s.weak_from_this ();
                  std::function<void (const std::string &)> preview;
                  if (s.compare)
                    preview = [weak, id] (const auto &name)
                      {
                        if (auto p = weak.lock (); p && p->attached)
                          p->preset (id, name, true);
                      };
                  manage_presets (
                      s.find (id)->menu, s.store,
                      s.context.find (id)->params.name,
                      [weak, id] (const auto &name)
                        {
                          if (auto p = weak.lock ();
                              p && p->attached && p->find (id))
                            p->edit_personal (id, name);
                        },
                      std::move (preview), s.preference (ask_delete_preset));
                }) });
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
    sort_presets (std::span (choices).subspan (1));
    choices.push_back (
        { _ ("store new preset..."),
          run (
              [&panel] (state &s)
                {
                  auto *box
                      = GTK_BOX (gtk_box_new (GTK_ORIENTATION_VERTICAL, 6));
                  auto *entry = recipe_entry (box, _ ("preset name"));
                  const auto &root = *s.context.editor.current ();
                  color_change change;
                  if (&panel == &input_colors)
                    {
                      change.input = root.color;
                      change.working = root.working;
                    }
                  else
                    change.output
                        = output_color{ root.output, root.output_profile };
                  recipe_dialog (
                      s.find (panel)->menu, _ ("store new preset"), box,
                      _ ("save"),
                      [entry, change, &panel, weak = s.weak_from_this ()]
                        {
                          if (auto current = weak.lock ();
                              current && current->attached)
                            save_color_preset (
                                current->store, panel.name,
                                gtk_editable_get_text (entry),
                                { change,
                                  current->image->document.resources.assets });
                        });
                }) });
    choices.push_back ({ _ ("manage presets..."),
                         run (
                             [&panel] (state &s)
                               {
                                 manage_presets (
                                     s.find (panel)->menu, s.store, panel.name,
                                     {}, {}, s.preference (ask_delete_preset));
                               }) });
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

  static bool
  blending (const instance &item, input_kind kind)
  {
    const auto &spec = operation (item.params.name);
    // earlier edits could blend a sensor operation on an RGB original
    return !spec.geometry
           && (spec.reads == picture::rgb || item.has_blend ()
               || (spec.sensor_blend
                   && spec.formats (kind).reads == picture::mosaic));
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
    auto binding = context;
    if (binding.take_canvas)
      binding.take_canvas = [take = binding.take_canvas,
                             weak = weak_from_this (), id] (canvas_tool tool)
        {
          auto claim = take (std::move (tool));
          if (auto s = weak.lock ())
            {
              s->tool = claim;
              s->owner = id;
            }
          return claim;
        };
    auto content
        = def && def->build ? def->build (binding, id) : panel_content{};
    const bool blend = blending (item, context.editor.current ()->input.kind);
    if (content.widget && hooks.blend && blend)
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
    if (hooks.request_readings
        && (spec.reading == reading_domain::complete_input
            || spec.reading == reading_domain::focused_input))
      {
        auto request = run ([] (state &s) { s.hooks.request_readings (); });
        gtk::on (f.heading, "toggled", request);
        if (spec.reading == reading_domain::focused_input)
          {
            auto *focus = gtk_event_controller_focus_new ();
            gtk::on (focus, "enter", request);
            gtk::on (focus, "leave", request);
            gtk_widget_add_controller (f.module, focus);
          }
      }
    auto *focus = gtk_event_controller_focus_new ();
    gtk::on (focus, "enter",
             run (
                 [id] (state &s)
                   {
                     if (s.find (id))
                       s.select (id);
                   }));
    gtk_widget_add_controller (f.module, focus);
    gtk::on (f.heading, "toggled",
             run (
                 [id] (state &s)
                   {
                     const auto *r = s.find (id);
                     if (r
                         && gtk_toggle_button_get_active (
                             GTK_TOGGLE_BUTTON (r->heading)))
                       s.select (id);
                     else if (s.selected == id)
                       s.select ({});
                   }));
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
        = def && def->quick ? def->quick (binding, id) : panel_content{};
    for (const auto *panel : { &content, &projection })
      if (panel->display)
        panel->display (sliders);
    bind_presets (content.widget);
    bind_presets (projection.widget);
    if (projection.widget)
      gtk_box_append (quick, projection.widget);
    rows.push_back ({ id, def, f.heading, enabled, f.menu, std::move (content),
                      std::move (projection), blend });
  }

  void
  refresh ()
  {
    const auto root = context.editor.current ();
    if (document && colors.empty ())
      {
        add (input_colors);
        add (output_colors);
      }
    // the widget owns the gesture. keep it during reordering and when
    // another instance appears or disappears
    std::erase_if (rows,
                   [&] (row &r)
                     {
                       const auto *item = find_instance (*root, r.id);
                       if (item && r.definition == definition (item->params)
                           && r.blend == blending (*item, root->input.kind))
                         return false;
                       release (r);
                       return true;
                     });
    GtkWidget *previous = nullptr;
    const auto place = [&] (GtkWidget *module)
      {
        if (gtk_widget_get_prev_sibling (module) != previous)
          gtk_box_reorder_child_after (modules, module, previous);
        previous = module;
      };
    const auto first = root.working_start ();
    std::size_t index = 0;
    for (const auto &item : root->stack)
      {
        if (!find (item.id))
          add (item);
        if (document && index++ == first)
          place (gtk_widget_get_parent (
              gtk_widget_get_parent (colors.front ().heading)));
        place (find (item.id)->module ());
      }
    if (document && first == root->stack.size ())
      place (gtk_widget_get_parent (
          gtk_widget_get_parent (colors.front ().heading)));
    for (auto &r : colors)
      r.content.refresh (false);
    for (auto &r : rows)
      {
        const auto &item = present (context.find (r.id));
        gtk_check_button_set_active (GTK_CHECK_BUTTON (r.enabled),
                                     item.enabled);
        if (r.content.refresh)
          r.content.refresh (item);
        if (r.quick.refresh)
          r.quick.refresh (item);
      }
    select (selected);
    refresh_page ();
  }

  void
  refresh_page ()
  {
    if (timeline || !visible (history))
      return;
    const auto reveal = [weak = weak_from_this ()] (const auto &target)
      {
        if (auto s = weak.lock (); s && s->attached)
          s->focus (target);
      };
    timeline.emplace (history, image, hooks, reveal, reveal);
    timeline->refresh ();
  }
};

void
panel_context::arm (picker_control control,
                    std::shared_ptr<const valid_edit> &pending,
                    sample_receiver receive) const
{
  pick_area (control,
             [&editor = editor, &pending, receive = std::move (receive)]
               {
                 pending
                     = std::make_shared<const valid_edit> (editor.current ());
                 return [&editor, &pending, weak = std::weak_ptr (pending),
                         receive] (const picked_colors &sample)
                   {
                     const auto root = weak.lock ();
                     if (root && *root == editor.current ())
                       {
                         pending.reset ();
                         receive (sample);
                       }
                   };
               });
}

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
  // rebinding an open photograph must also work while the catalog is locked
  if (hooks.preferences)
    binding->context.workflow
        = pixel_workflow (hooks.preferences->get (workflow_choice));
  binding->context.preferred
      = [&store, &editor = binding->context.editor] (instance_id target)
    {
      const auto root = editor.current ();
      const auto &name = present (find_instance (*root, target)).params.name;
      const auto first
          = std::ranges::find_if (root->stack, [&] (const auto &item)
                                    { return item.params.name == name; });
      return preferred_settings (store, operation (name),
                                 read_metadata (store, root->source),
                                 first->id != target);
    };
  binding->context.automatic =
      [weak = std::weak_ptr (binding)] (instance_id id, const std::string &key)
    {
      auto panel = weak.lock ();
      return panel && panel->attached && panel->automatic (id, key);
    };
  binding->context.preferences = hooks.preferences;
  binding->context.harmony = hooks.harmony;
  binding->context.may_display_mask = std::move (hooks.may_display_mask);
  binding->context.redraw_canvas = std::move (hooks.redraw_canvas);
  binding->context.pick = std::move (pick);
  binding->context.pick_area = std::move (pick_area);
  binding->context.sample = std::move (hooks.sample);
  if (workers)
    binding->document.emplace (
        binding->image, original, *workers,
        hooks.preferences && hooks.preferences->get (files::allow_lab_output));
  binding->context.original = std::move (original);
  binding->context.take_canvas = std::move (take_canvas);
  binding->context.own_asset
      = [&document = binding->image->document] (pinned_asset asset)
    { return document.own (std::move (asset)); };
  binding->context.asset = [&document = binding->image->document] (asset_id id)
    { return document.resources.assets.at (id); };
  if (hooks.monitor)
    binding->sliders = slider_profile (hooks.monitor ());
  binding->context.layers
      = { &binding->image->document, std::move (hooks.current_photo),
          std::move (hooks.monitor),
          [path = store.file ()] (version_id id)
            {
              auto reader = catalog_store::read_only (path);
              return read_document (reader, id);
            },
          [weak = std::weak_ptr (binding)] (valid_edit next,
                                            revision_resources resources)
            {
              const auto panel = weak.lock ();
              return panel && panel->attached
                     && panel->apply_recipe (std::move (next),
                                             std::move (resources));
            } };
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
  return binding->selected;
}

void
panel_stack::publish (const operation_readings &readings)
{
  binding->publish (readings);
}

void
panel_stack::samples (std::span<const picker_values> working,
                      std::span<const picker_values> lab)
{
  for (const auto &r : binding->rows)
    if (r.content.samples)
      r.content.samples (working, lab);
}

void
panel_stack::display (const bound_target &device)
{
  binding->sliders = slider_profile (device);
  for (const auto &r : binding->rows)
    for (const auto *panel : { &r.content, &r.quick })
      if (panel->display)
        panel->display (binding->sliders);
}

void
panel_stack::zoom (double scale)
{
  for (const auto &r : binding->rows)
    if (r.content.zoom)
      r.content.zoom (scale);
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
panel_stack::apply_recipe (
    valid_edit next, revision_resources resources,
    std::function<void (edit_session::snapshot)> preview)
{
  return binding->apply_recipe (std::move (next), std::move (resources),
                                std::move (preview));
}
bool
panel_stack::loading_recipe () const
{
  return binding->loading.has_value ();
}
void
panel_stack::cancel_recipe ()
{
  binding->cancel_recipe ();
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
