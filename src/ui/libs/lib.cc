/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ir/prepare.h"
#include "runtime/analysis.h"
#include "runtime/photo.h"
#include "ui/dtgtk/paint.hpp"
#include "ui/gtk_ffi.hpp"
#include "ui/gui/desktop/curve.h"
#include "ui/gui/desktop/dialogs.h"
#include "ui/gui/desktop/theme.h"
#include "ui/gui/guides.hpp"
#include "ui/gui/import_metadata.hpp"
#include "ui/gui/module_defaults.hpp"
#include "ui/gui/module_header.hpp"
#include "ui/gui/presets.hpp"
#include "ui/gui/settings.hpp"
#include "ui/libs/history.hpp"
#include "ui/libs/modulegroups.hpp"
#include "ui/libs/modulegroups_menu.hpp"
#include "ui/panels/color_boundary.hpp"
#include "ui/panels/operation_gui.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <deque>
#include <exception>
#include <format>
#include <glib/gi18n.h>
#include <ranges>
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
  GtkBox *body = nullptr;
  bool overlay = false, live = false;
  std::optional<module_header> header{};
  std::vector<std::string> controls{};
  std::optional<guide_controls> guides{};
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
  GtkWidget *menu = icon_button (_ ("module actions"), paint_presets);

  // the switch and the icon can be null
  frame (const char *title, GtkWidget *enabled, const char *icon,
         std::function<void (int)> presets)
  {
    gtk_widget_add_css_class (module, "module");
    gtk::attach<GtkWidget *> (module, heading);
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
    gtk_widget_add_css_class (heading, "operation-title");
    gtk_widget_set_hexpand (heading, true);
    gtk_box_append (GTK_BOX (header), heading);
    bind_preset_button (menu, std::move (presets));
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

std::span<const panel_definition>
editor_panels ()
{
  static const auto definitions = []
    {
      std::vector<panel_definition> list;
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
  std::optional<history_panel> timeline;
  std::vector<row> rows;
  struct module_position
  {
    double rank;
    GtkWidget *module;
    instance_id id{};
    std::string_view name{};
  };
  static constexpr std::array mosaic_order{ "highlights", "cacorrect",
                                            "hotpixels", "rawdenoise" };
  std::vector<module_position> order;
  slider_profile sliders;
  std::optional<color_document> document;
  std::vector<color_row> colors;
  GtkBox *page = nullptr;
  std::optional<module_groups> groups;
  std::map<std::string, GtkWidget *, std::less<>> notices;
  bool monochrome = false;
  edit_events::subscription subscription;
  gtk::connections links;
  std::weak_ptr<canvas_claim> tool;
  std::optional<instance_id> owner, selected;
  struct application
  {
    apply_revision change;
    revision_resources resources;
    std::function<void (edit_session::snapshot)> preview;
    std::optional<std::pair<instance_id, preset_entry>> selection{};
  };
  std::optional<job<application>> loading;
  gtk::wakeup loaded{ [this]
                        {
                          if (auto done = take_finished (loading))
                            {
                              const auto self = shared_from_this ();
                              install (done->get ());
                            }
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
    this->page = page ("modules", _ ("modules"), "view-list-symbolic");
    modules = GTK_BOX (gtk_box_new (GTK_ORIENTATION_VERTICAL, 0));
    gtk_widget_add_css_class (GTK_WIDGET (modules), "processing-modules");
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
    // the desktop shows quick controls in the module list. its other page
    // keeps the group tabs and search outside the scrolling stack
    if (hooks.layouts)
      groups.emplace (quick, *hooks.layouts, hooks.layout_menu,
                      run (
                          [] (state &s)
                            {
                              s.show (panel_page::modules);
                              s.refresh ();
                            }),
                      run ([] (state &s) { s.blur_hidden (); }),
                      run ([] (state &s) { s.first_match (); }),
                      [this] { return allow_quick (); });
    gtk_box_append (page, GTK_WIDGET (modules));
    context.editor.rejected_frame
        = [weak = weak_from_this ()] (const char *reason)
      {
        if (auto s = weak.lock (); s && s->hooks.report)
          s->hooks.report (_ (reason));
      };
    context.actions.history_changed = [weak = weak_from_this ()]
      {
        if (auto s = weak.lock ())
          {
            // finishing a gesture publishes history without a second live edit
            if (std::ranges::any_of (s->context.editor.accepted ()->stack,
                                     [&] (const instance &item)
                                       { return !s->find (item.id)->live; }))
              s->arrange ();
            if (s->timeline)
              s->timeline->refresh ();
          }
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
  publish (const operation_readings &readings,
           const view_frame *frame = nullptr)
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
        if (r.content.preview)
          r.content.preview (frame);
      }
  }

  void
  refresh_guides ()
  {
    for (const auto &r : rows)
      if (r.guides)
        r.guides->refresh (*context.preferences);
    if (context.redraw_canvas)
      context.redraw_canvas ();
  }

  void
  select (std::optional<instance_id> id)
  {
    const auto previous = std::exchange (selected, id);
    if (previous && previous != id)
      if (auto *r = find (*previous))
        {
          if (hooks.blur)
            hooks.blur (*previous);
          gtk_widget_remove_css_class (r->module (), "focused");
          if (std::exchange (r->overlay, false))
            r->content.focus (false);
        }
    if (id)
      if (auto *r = find (*id))
        {
          gtk_widget_add_css_class (r->module (), "focused");
          const bool on = r->content.focus
                          && gtk_toggle_button_get_active (
                              GTK_TOGGLE_BUTTON (r->heading));
          if (std::exchange (r->overlay, on) != on)
            r->content.focus (on);
        }
    if (previous != id && context.redraw_canvas)
      context.redraw_canvas ();
  }

  void
  blur_hidden ()
  {
    if (selected
        && !gtk_widget_is_visible (GTK_WIDGET (find (*selected)->body)))
      select ({});
  }

  void
  release (row &r)
  {
    if (selected == r.id)
      selected.reset ();
    if (owner == r.id)
      if (const auto claim = tool.lock ())
        claim->end ();
    context.editor.discard (r.id);
    cancel_dialog (r.menu);
    if (r.header)
      cancel_dialog (r.header->instances);
    if (r.quick.unbind)
      r.quick.unbind ();
    if (r.content.unbind)
      r.content.unbind ();
    if (r.quick.widget && !groups)
      gtk_box_remove (quick, r.quick.widget);
    gtk_box_remove (modules, r.module ());
  }

  void
  unbind ()
  {
    cancel_steps ();
    if (preset_window)
      clear_preset_focus (preset_window.get ());
    ++generation;
    publish ({});
    for (auto &r : rows)
      release (r);
    groups.reset ();
    for (auto &r : colors)
      {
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
    context.editor.rejected_frame = {};
    context.actions.history_changed = {};
    timeline.reset ();
    links.clear ();
    unbind ();
    if (reveal)
      for (auto *page : pages () | std::views::reverse)
        gtk_box_remove (GTK_BOX (gtk_widget_get_parent (GTK_WIDGET (page))),
                        GTK_WIDGET (page));
    if (auto *parent = gtk_widget_get_parent (root))
      gtk_box_remove (GTK_BOX (parent), root);
    g_object_unref (root);
  }

  std::array<GtkBox *, 4>
  pages () const
  {
    return { page, quick, history, masks };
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
    if (groups && page == panel_page::quick)
      {
        groups->show (module_view::quick);
        page = panel_page::modules;
      }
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

  template <typename... Args>
  std::function<void (Args...)>
  run (auto fn)
  {
    return [weak = weak_from_this (), epoch = generation,
            fn = std::move (fn)] (Args... args)
      {
        auto s = weak.lock ();
        if (!s || !s->attached || s->generation != epoch)
          return;
        try
          {
            fn (*s, args...);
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
  allow_quick () const
  {
    const auto *item = selected ? context.find (*selected) : nullptr;
    if (!item)
      return true;
    const auto &name = item->params.name;
    const auto *label = _ (operation (name).label);
    if (item->enabled
        && (name == "crop" || name == "ashift" || name == "enlargecanvas"))
      {
        g_autofree char *message = g_strdup_printf (
            _ ("close '%s' before switching to quick access panel"), label);
        hooks.report (message);
        return false;
      }
    if (hooks.editing_mask && hooks.editing_mask (item->id))
      {
        g_autofree char *message
            = g_strdup_printf (_ ("finish mask work in '%s' before switching "
                                  "to quick access panel"),
                               label);
        hooks.report (message);
        return false;
      }
    return true;
  }

  void
  first_match ()
  {
    for (auto *widget = gtk_widget_get_first_child (GTK_WIDGET (modules));
         widget; widget = gtk_widget_get_next_sibling (widget))
      if (gtk_widget_get_visible (widget))
        {
          auto *button = *gtk::attached<GtkWidget *> (widget);
          gtk_toggle_button_set_active (GTK_TOGGLE_BUTTON (button), true);
          gtk_widget_grab_focus (button);
          return;
        }
  }

  bool
  focus (instance_id id)
  {
    auto *r = find (id);
    if (!r)
      return false;
    show (panel_page::modules);
    if (groups && (groups->quick () || !gtk_widget_get_visible (r->module ())))
      {
        groups->reveal (r->definition->name);
        r = find (id);
      }
    if (!r->definition || !r->definition->build)
      return gtk_widget_grab_focus (r->menu);
    gtk_toggle_button_set_active (GTK_TOGGLE_BUTTON (r->heading), true);
    select (id);
    return gtk_widget_grab_focus (r->heading);
  }

  bool
  reset (instance_id id)
  {
    cancel_recipe ();
    const auto *r = find (id);
    if (!r || !r->definition || !r->definition->defaults || !context.find (id))
      return false;
    const auto root = context.editor.current ();
    const auto draft = checked (context.editor.with_instance (id));
    const auto next = checked (
        reset_instance (*draft, id, r->definition->defaults (context, id),
                        context.actions.automatic_names));
    const auto result = context.actions.send (context.editor.id (),
                                              apply_revision{ root, next });
    if (result == action_result::changed || result == action_result::unchanged)
      if (const auto *current = find (id); current && current->content.reset)
        current->content.reset ();
    return result == action_result::changed;
  }

  void
  cancel_recipe ()
  {
    cursor.reset ();
    if (navigating || parked || popup)
      cancel_steps ();
    if (loading)
      loading->cancel ();
    loading.reset ();
  }

  bool
  install (application item, bool accept_unchanged = false)
  {
    if (context.editor.current () != item.change.before)
      return false;
    if (const auto &source = context.editor.frame ())
      if (const auto next = check_frame (item.change.after, *source); !next)
        {
          if (hooks.report)
            hooks.report (_ (next.error ().reason));
          return false;
        }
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
    const auto result
        = context.actions.send (context.editor.id (), std::move (item.change));
    if (attached && result != action_result::rejected && item.selection)
      {
        auto &[id, entry] = *item.selection;
        if (!entry.builtin)
          remember_preset (
              root, { std::get<partial_settings> (entry.value).values.name,
                      entry.name });
        cursor.emplace (id, context.editor.current (), std::move (entry));
      }
    return result == action_result::changed
           || (accept_unchanged && result == action_result::unchanged);
  }

  static void
  omit_pinned (revision_resources &resources, const revision_resources &known)
  {
    std::erase_if (resources.originals,
                   [&] (const auto &entry)
                     {
                       auto it = known.originals.find (entry.first);
                       return it != known.originals.end () && it->second;
                     });
  }

  static void
  pin_originals (catalog_store &reader, revision_resources &resources,
                 std::optional<std::stop_token> worker)
  {
    for (auto &[id, original] : resources.originals)
      if (!original)
        {
          if (!worker)
            throw unavailable_original ();
          check_canceled (*worker);
          auto found = resolve_source (reader, id);
          if (auto *file = std::get_if<resolved_source> (&found))
            original = std::move (file->source);
          else
            throw unavailable_original ();
        }
  }

  bool
  apply_recipe (valid_edit next, revision_resources resources,
                std::function<void (edit_session::snapshot)> preview = {},
                std::optional<std::pair<instance_id, preset_entry>> selection
                = {})
  {
    cancel_recipe ();
    omit_pinned (resources, image->document.resources);
    application item{ { context.editor.current (), std::move (next) },
                      std::move (resources),
                      std::move (preview),
                      std::move (selection) };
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
            pin_originals (reader, item.resources, stop);
            return std::move (item);
          },
        loaded.remote ());
    if (!loading)
      throw std::runtime_error (_ ("image queue closed"));
    return true;
  }

  valid_edit
  configured (instance_id id, const partial_settings &choice, std::string name)
  {
    const auto draft = checked (context.editor.with_instance (id));
    const auto applied = checked (apply_preset (*draft, id, choice));
    if (!context.actions.automatic_names
        && choice.values.is<ops::flip_settings> ()
        && find_instance (*draft, id)->params
               != find_instance (*applied, id)->params)
      return checked (name_preset (applied, id, {}, true));
    return checked (name_preset (applied, id, std::move (name),
                                 context.actions.automatic_names,
                                 choice.edited_name));
  }

  bool
  preset (instance_id id, const partial_settings &choice, std::string name,
          revision_resources resources = {}, bool preview = false,
          bool builtin = false)
  {
    return apply_recipe (
        configured (id, choice, name), std::move (resources),
        preview ? compare : nullptr,
        std::pair{ id, preset_entry{ name, choice, builtin } });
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
    return preset (id, choice, name, std::move (resources), preview);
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
        auto &choice = selected->settings;
        if (!std::ranges::contains (choice.keys, key))
          return false;
        choice.keys = { key };
        choice.apply (settings, context.editor.current ()->input.kind);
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

  struct menu_query
  {
  };
  struct preset_request
  {
    preset_target target;
    std::variant<int, menu_query, preset_command> action;
    std::exception_ptr blocked{};
  };

  struct neighbor
  {
    std::string caption;
    const char *boundary;
    std::optional<preset_entry> choice{};
    revision_resources resources{};
  };

  // equal values and masks copied under fresh identities cannot identify a row
  struct position
  {
    preset_target target;
    valid_edit edit;
    preset_entry choice;
  };
  std::optional<position> cursor;

  const preset_entry *
  remembered (preset_target target) const
  {
    return cursor && cursor->target == target
                   && cursor->edit == context.editor.current ()
               ? &cursor->choice
               : nullptr;
  }

  using read_result = std::variant<std::monostate, neighbor, preset_rows,
                                   personal_preset, style_id>;
  struct navigation
  {
    preset_request step;
    valid_edit before;
    job<read_result> read;
  };
  std::optional<navigation> navigating;
  std::optional<valid_edit> parked;
  gtk::weak<GtkWidget> preset_window;
  gtk::weak<GtkPopover> popup;
  struct activation
  {
    preset_target target;
    gtk::connection hidden;
  };
  std::optional<activation> activating;
  std::deque<preset_request> pending;
  gtk::wakeup navigated{ [this] { shared_from_this ()->finish_step (); } };

  void
  cancel_steps ()
  {
    if (auto task = std::exchange (navigating, {}))
      task->read.cancel ();
    parked.reset ();
    pending.clear ();
    activating.reset ();
    if (auto menu = std::exchange (popup, {}))
      gtk_popover_popdown (menu.get ());
  }

  std::optional<module_presets>
  inputs (instance_id id)
  {
    const auto *r = find (id);
    if (!r || !gtk_widget_get_mapped (r->menu))
      return {};
    const auto draft = context.editor.with_instance (id);
    if (!draft)
      return {};
    settings initial;
    if (r->definition && r->definition->defaults)
      initial = r->definition->defaults (context, id);
    return module_presets{ *draft,
                           id,
                           std::move (initial),
                           context.original
                               && context.original->integer_mosaic (),
                           preference (hide_builtins),
                           preference (builtins_first) };
  }

  void
  remember_focus (preset_target target)
  {
    if ((activating && activating->target != target)
        || (popup
            && gtk_widget_get_parent (GTK_WIDGET (popup.get ()))
                   != button (target)))
      cancel_steps ();
    std::optional<module_presets> input;
    revision_resources resources;
    if (const auto *id = std::get_if<instance_id> (&target))
      {
        input = inputs (*id);
        if (!input || !find_instance (*input->root, *id)->enabled)
          return;
        resources = image->document.resources;
      }
    std::optional<preset_entry> prior;
    if (const auto *entry = remembered (target))
      prior = *entry;
    // the host can remove the page from its window before unbind
    preset_window = GTK_WIDGET (gtk_widget_get_root (root));
    focus_preset (
        preset_window.get (), store, context.workers,
        [target, before = context.editor.current (), input = std::move (input),
         resources = std::move (resources),
         prior = std::move (prior)] (catalog_store &reader)
          {
            auto rows = input
                            ? module_choices (reader, *input, resources, false)
                            : color_choices (
                                  reader,
                                  std::get<const color_panel *> (target)->name,
                                  *before);
            rows.select (prior ? &*prior : nullptr);
            const auto *row = rows.selected ();
            if (!row || row->entry.builtin)
              return recipe_name{};
            const auto name
                = input ? std::get<partial_settings> (row->entry.value)
                              .values.name
                        : std::get<const color_panel *> (target)->name;
            return recipe_name{ name, row->entry.name };
          },
        run (
            [] (state &s)
              {
                if (s.parked)
                  s.next_step ();
              }),
        [weak = weak_from_this (), head = image->document.version ().head]
          {
            auto s = weak.lock ();
            if (!s || !s->attached)
              return preset_save::idle;
            if (s->hooks.saving && s->hooks.saving ())
              return preset_save::active;
            // the save may have been acknowledged before the busy reader woke
            // GTK
            return head != s->image->document.version ().head
                       ? preset_save::committed
                       : preset_save::idle;
          });
  }

  static read_result
  read_step (catalog_store &reader, const preset_request &move,
             const valid_edit &before,
             const std::optional<module_presets> &input,
             const revision_resources &resources,
             const std::optional<preset_entry> &prior,
             std::optional<std::stop_token> worker)
  {
    if (const auto *command = std::get_if<preset_command> (&move.action))
      {
        const auto &recipe = command->recipe;
        const auto current = [&]
          {
            const auto id = preset_id (reader, recipe.operation, recipe.name);
            return id && id->value == command->id.value;
          };
        if (!current ())
          return {};
        if (command->action == preset_action::erase)
          return command->id;
        auto result = read_personal_preset (reader, recipe, command->id);
        if (command->action == preset_action::apply
            || command->action == preset_action::preview)
          {
            omit_pinned (result.resources, resources);
            pin_originals (reader, result.resources, worker);
          }
        if (!current ())
          return {};
        return result;
      }

    const auto *delta = std::get_if<int> (&move.action);
    auto rows
        = input
              ? module_choices (reader, *input, resources, delta != nullptr)
              : color_choices (
                    reader, std::get<const color_panel *> (move.target)->name,
                    *before);
    if (delta || !input || find_instance (*input->root, input->id)->enabled)
      rows.select (prior ? &*prior : nullptr);
    if (!delta)
      return rows;
    const auto count = std::ssize (rows.choices);
    neighbor result{ {}, *delta > 0 ? _ ("(last)") : _ ("(first)") };
    if (!count)
      return result;
    const auto *active = rows.selected ();
    const auto index
        = active ? active - rows.choices.data () : (*delta > 0 ? -1 : count);
    const auto next
        = std::clamp<std::ptrdiff_t> (index + *delta, 0, count - 1);
    auto &[menu, entry] = rows.choices[next];
    for (const auto &part : menu.path)
      result.caption += part + " | ";
    result.caption += menu.label;
    if (next == index)
      return result;

    if (!entry.builtin)
      {
        if (auto *choice = std::get_if<partial_settings> (&entry.value))
          {
            *choice = load_preset (reader, choice->values.name, entry.name,
                                   &result.resources);
            omit_pinned (result.resources, resources);
            pin_originals (reader, result.resources, worker);
          }
        else
          {
            auto selected = load_color_preset (
                reader, std::get<const color_panel *> (move.target)->name,
                entry.name);
            entry.value = std::move (selected.colors);
            result.resources.assets = std::move (selected.profiles);
          }
      }
    result.boundary = "";
    result.choice = std::move (entry);
    return result;
  }

  void
  next_step ()
  {
    if (!attached || navigating || pending.empty ())
      return;
    // a local commit can hold the catalog longer than the reader timeout
    const auto before = context.editor.current ();
    if (parked && *parked != before)
      return cancel_steps ();
    if ((hooks.saving && hooks.saving ())
        || writing_presets (root, run ([] (state &s) { s.next_step (); }))
        || (std::holds_alternative<menu_query> (pending.front ().action)
            && reading_presets (root)))
      {
        parked = before;
        return;
      }
    parked.reset ();
    auto move = std::move (pending.front ());
    pending.pop_front ();
    if (!button (move.target))
      return cancel_steps ();
    std::optional<module_presets> input;
    if (const auto *id = std::get_if<instance_id> (&move.target))
      {
        input = inputs (*id);
        if (!input)
          return cancel_steps ();
      }
    std::optional<preset_entry> prior;
    if (const auto *last = remembered (move.target))
      prior = *last;
    if (!context.workers || store.file ().empty ())
      return publish_step (move, before,
                           read_step (store, move, before, input,
                                      image->document.resources, prior, {}));
    auto task = context.workers->submit (
        [path = store.file (), move, before, input = std::move (input),
         prior = std::move (prior),
         resources = image->document.resources] (std::stop_token stop)
          {
            // use the save worker's bounded retry policy for overlapping
            // commits
            for (int attempt = 1;; ++attempt)
              {
                check_canceled (stop);
                try
                  {
                    auto reader = catalog_store::read_only (path);
                    return read_step (reader, move, before, input, resources,
                                      prior, stop);
                  }
                catch (const catalog_error &error)
                  {
                    if (!error.busy () || attempt == 3)
                      throw;
                  }
              }
          },
        navigated.remote ());
    if (!task)
      return cancel_steps ();
    navigating.emplace (std::move (move), before, std::move (*task));
  }

  void
  enqueue (preset_request move)
  {
    if (loading)
      cancel_recipe ();
    const bool command = std::holds_alternative<preset_command> (move.action);
    if (command || activating || popup)
      cancel_steps ();
    if (command)
      {
        auto *owner = button (move.target);
        if (!owner)
          return;
        // the popup has closed already. unmapping still revokes its command
        activating.emplace (
            move.target,
            gtk::connect (owner, "unmap",
                          run ([] (state &s) { s.cancel_steps (); })));
      }
    pending.push_back (std::move (move));
    next_step ();
  }

  void
  finish_step ()
  {
    auto task = take_finished (navigating, &navigation::read);
    if (!task)
      return;
    if (task->before != context.editor.current ()
        || !button (task->step.target))
      return cancel_steps ();
    try
      {
        read_result result;
        try
          {
            result = task->read.get ();
          }
        catch (const catalog_error &error)
          {
            if (!error.busy ())
              throw;
            // a local save can begin between submission and the first read
            if (task->step.blocked)
              std::rethrow_exception (task->step.blocked);
            if (!hooks.saving || !hooks.saving ())
              throw;
            task->step.blocked = std::current_exception ();
            pending.push_front (task->step);
            parked = task->before;
            return;
          }
        if (std::holds_alternative<preset_command> (task->step.action)
            && hooks.saving && hooks.saving ())
          {
            pending.push_front (std::move (task->step));
            parked = task->before;
            return;
          }
        publish_step (task->step, task->before, std::move (result));
      }
    catch (...)
      {
        cancel_steps ();
        throw;
      }
  }

  void
  publish_step (const preset_request &step, const valid_edit &before,
                read_result reply)
  {
    if (auto *rows = std::get_if<preset_rows> (&reply))
      {
        if (popup)
          set_menu_actions (popup.get (),
                            preset_menu (step.target, std::move (*rows)));
        return;
      }
    if (const auto *command = std::get_if<preset_command> (&step.action))
      {
        activating.reset ();
        if (!std::holds_alternative<std::monostate> (reply))
          execute (step.target, *command, std::move (reply));
        return;
      }
    auto &result = std::get<neighbor> (reply);
    std::string heading;
    if (auto *id = std::get_if<instance_id> (&step.target))
      {
        if (!context.find (*id))
          return cancel_steps ();
        if (auto &choice = result.choice)
          {
            const auto &settings = std::get<partial_settings> (choice->value);
            auto next = configured (*id, settings, choice->name);
            if (!install (
                    { { before, next }, std::move (result.resources), {} },
                    true))
              return cancel_steps ();
            if (!choice->builtin)
              remember_preset (root, { settings.values.name, choice->name });
          }
        const auto *item = context.find (*id);
        if (!attached || !item)
          return cancel_steps ();
        heading = label (*item, " \u2022 ");
      }
    else
      {
        const auto *panel = std::get<const color_panel *> (step.target);
        if (!find (*panel))
          return cancel_steps ();
        if (result.choice)
          apply_color (*panel, *result.choice, result.resources.assets);
        if (!attached)
          return cancel_steps ();
        heading = _ (panel->label);
        if (!result.caption.empty () && preference (automatic_name))
          heading += " \u2022 " + result.caption;
      }
    if (result.choice)
      cursor.emplace (step.target, context.editor.current (),
                      std::move (*result.choice));
    if (hooks.toast)
      {
        g_autofree char *text = g_strdup_printf (_ ("preset '%s' %s"),
                                                 result.caption.empty ()
                                                     ? _ ("no presets")
                                                     : result.caption.c_str (),
                                                 result.boundary);
        hooks.toast (std::format ("{} : {}", heading, text));
      }
    next_step ();
  }

  GtkWidget *
  button (preset_target target)
  {
    const auto *id = std::get_if<instance_id> (&target);
    GtkWidget *widget = nullptr;
    if (id)
      {
        if (auto *r = find (*id); r && context.find (*id))
          widget = r->menu;
      }
    else if (auto *r = find (*std::get<const color_panel *> (target)))
      widget = r->menu;
    return widget && gtk_widget_get_mapped (widget) ? widget : nullptr;
  }

  preset_writer
  writer ()
  {
    return { context.workers, hooks.saving, hooks.after_save,
             [image = image] { return image->document.version ().head; } };
  }

  void
  edit_personal (preset_target target,
                 std::optional<personal_preset> previous = {},
                 bool update = false)
  {
    const auto *id = std::get_if<instance_id> (&target);
    const auto current = id ? checked (context.editor.with_instance (*id))
                            : context.editor.current ();
    const auto ask = preference (ask_delete_preset);
    if (update)
      return update_preset (button (target), store, current, target,
                            image->document.resources, *previous, ask,
                            writer ());
    const auto name = previous ? previous->entry.name : std::string{};
    edit_preset (button (target), store, current, target,
                 image->document.resources, std::move (previous), ask,
                 run<const std::string &> (
                     [target, name] (state &s, const std::string &label)
                       {
                         if (const auto *prior = s.remembered (target);
                             prior && !prior->builtin && prior->name == name)
                           s.cursor->choice.name = label;
                       }),
                 writer ());
  }

  void
  execute (preset_target target, const preset_command &command,
           read_result reply)
  {
    switch (command.action)
      {
      case preset_action::erase:
        return delete_preset (button (target), store, command.recipe,
                              std::get<style_id> (reply),
                              preference (ask_delete_preset), {}, writer ());
      case preset_action::edit:
      case preset_action::update:
        return edit_personal (target,
                              std::get<personal_preset> (std::move (reply)),
                              command.action == preset_action::update);
      case preset_action::apply:
      case preset_action::preview:
        auto &choice = std::get<personal_preset> (reply);
        if (const auto *id = std::get_if<instance_id> (&target))
          preset (*id, std::get<partial_settings> (choice.entry.value),
                  choice.entry.name, std::move (choice.resources),
                  command.action == preset_action::preview);
        else
          preset (*std::get<const color_panel *> (target), choice.entry.name,
                  { std::get<color_change> (choice.entry.value),
                    std::move (choice.resources.assets) });
      }
  }

  std::vector<menu_action>
  preset_menu (preset_target target, preset_rows entries)
  {
    const auto *id = std::get_if<instance_id> (&target);
    const std::string operation
        = id ? context.find (*id)->params.name
             : std::get<const color_panel *> (target)->name;
    const auto *selected = entries.selected ();
    const auto active = selected && !selected->entry.builtin
                            ? selected->entry.name
                            : std::string{};
    const auto last = preset_to_update (root);
    const bool update
        = last.operation == operation
          && std::ranges::any_of (
              entries.choices, [&] (const preset_row &row)
                { return !row.entry.builtin && row.entry.name == last.name; });
    const auto choose = run<preset_command> (
        [target, before = context.editor.current ()] (state &s,
                                                      preset_command command)
          {
            if (s.context.editor.current () == before)
              s.enqueue ({ target, std::move (command) });
          });
    const auto on_row = [&] (const std::string &name, preset_action action)
      {
        preset_command command{ action,
                                { operation, name },
                                entries.personal.at (name) };
        return [choose, command] { choose (command); };
      };
    std::vector<menu_action> choices;
    for (auto &[menu, entry] : entries.choices)
      {
        if (entry.builtin)
          menu.activate = run (
              [id = std::get<instance_id> (target),
               choice = std::move (entry)] (state &s)
                {
                  s.preset (id, std::get<partial_settings> (choice.value),
                            choice.name, {}, false, true);
                });
        else
          menu.activate = on_row (entry.name, preset_action::apply);
        choices.push_back (std::move (menu));
      }
    const auto commands = choices.size ();
    if (!active.empty ())
      {
        choices.push_back ({ _ ("edit this preset..."),
                             on_row (active, preset_action::edit) });
        choices.push_back ({ _ ("delete this preset"),
                             on_row (active, preset_action::erase) });
      }
    else
      {
        choices.push_back (
            { _ ("store new preset..."),
              run ([target] (state &s) { s.edit_personal (target); }) });
        if (update)
          choices.push_back ({ update_preset_label (last.name),
                               on_row (last.name, preset_action::update) });
      }
    if (!entries.personal.empty ())
      choices.push_back (
          { _ ("manage presets..."),
            run (
                [target, operation, personal = std::move (entries.personal),
                 choose] (state &s)
                  {
                    manage_presets (
                        s.button (target), s.store, operation, personal,
                        choose,
                        std::holds_alternative<instance_id> (target)
                            && s.compare);
                  }) });
    if (commands)
      choices[commands].section = true;
    if (id)
      add_actions (choices, *id, operation);
    return choices;
  }

  void
  add_actions (std::vector<menu_action> &choices, instance_id id,
               const std::string &operation)
  {
    const auto *r = find (id);
    if (!r->header && r->definition && r->definition->defaults)
      choices.insert (
          choices.begin (),
          { _ ("reset"), run ([id] (state &s) { s.reset (id); }) });
    if (context.preferences)
      if (const auto *key = guide_autoshow (operation))
        choices.push_back ({ .label = _ (key->label),
                             .activate = run (
                                 [key] (state &s)
                                   {
                                     auto &store = *s.context.preferences;
                                     store.set (*key, !store.get (*key));
                                     s.refresh_guides ();
                                   }),
                             .section = true,
                             .checked = context.preferences->get (*key) });
    if (hooks.menu && r->live)
      for (auto &entry : hooks.menu (id))
        choices.push_back (std::move (entry));
  }

  GtkPopover *
  menu (instance_id id, int delta = 0)
  {
    return open_menu (id, delta);
  }

  bool
  commit (edit_change next)
  {
    if (!next)
      {
        hooks.report (explain (next.error ()));
        return false;
      }
    return send (apply_revision{ context.editor.current (), *next });
  }

  void
  rename (instance_id id)
  {
    if (auto *r = find (id); r && r->header)
      if (const auto *item = context.find (id))
        r->header->rename (item->name);
  }

  void
  copy (instance_id id, bool duplicate)
  {
    const auto *item = context.find (id);
    if (!item)
      return;
    auto &editor = context.editor;
    const auto result
        = duplicate
              ? duplicate_instance (editor, id)
              : new_instance (editor, id,
                              module_defaults (context, item->params.name));
    if (!result)
      return hooks.report (explain (result.error ()));
    if (send (result->change) && focus (result->id) && preference (rename_new))
      rename (result->id);
  }

  bool
  can_move (instance_id id, instance_id target, bool above) const
  {
    const auto from = std::ranges::find (order, id, &module_position::id);
    auto to = std::ranges::find (order, target, &module_position::id);
    if (from == order.end () || to == order.end ())
      return false;
    if (!above)
      ++to;
    const auto crossed = from < to ? std::ranges::subrange (from + 1, to)
                                   : std::ranges::subrange (to, from);
    // an unchanged visible slot must not create edits for dormant headers
    if (std::ranges::none_of (
            crossed, [] (const module_position &p)
              { return p.module && gtk_widget_get_visible (p.module); }))
      return false;
    const auto crosses = [&] (std::string_view name)
      {
        return std::ranges::contains (crossed, name, &module_position::name);
      };
    if (from->name == "demosaic" || crosses ("demosaic"))
      return false;
    // the panel reverses processing order. allow repairs of saved reversals
    const auto reverses
        = [&] (std::string_view earlier, std::string_view later)
      {
        if (from < to)
          std::swap (earlier, later);
        return from->name == earlier && crosses (later);
      };
    if (reverses ("flip", "crop"))
      return false;
    for (auto [earlier, later] : std::views::pairwise (mosaic_order))
      if (reverses (earlier, later))
        return false;
    return true;
  }

  bool
  move (instance_id id, instance_id target, bool above)
  {
    if (!can_move (id, target, above))
      return false;
    auto root = context.editor.with_instance (id);
    if (!root)
      return false;
    if (!find_instance (**root, target))
      {
        const auto *other = context.find (target);
        if (!other)
          return false;
        root = insert_default (**root, *other);
        if (!root)
          return commit (root);
      }
    const auto &stack = (*root)->stack;
    auto to = std::ranges::find (stack, target, &instance::id);
    if (above)
      ++to;
    const auto before
        = to == stack.end () ? std::nullopt : std::optional (to->id);
    return commit (move_instance (**root, id, before));
  }

  void
  instances (instance_id id)
  {
    const auto *r = find (id);
    const auto *item = context.find (id);
    if (!r || !item)
      return;
    std::vector<menu_action> choices;
    for (bool duplicate : { false, true })
      {
        action activate;
        if (operation (item->params.name).can_add_another ())
          activate
              = run ([id, duplicate] (state &s) { s.copy (id, duplicate); });
        choices.push_back (
            { duplicate ? _ ("duplicate instance") : _ ("new instance"),
              std::move (activate) });
      }
    for (bool above : { true, false })
      {
        auto sibling = above ? gtk_widget_get_prev_sibling
                             : gtk_widget_get_next_sibling;
        auto *other = sibling (r->module ());
        while (other && !gtk_widget_get_visible (other))
          other = sibling (other);
        action move_row;
        const auto to = std::ranges::find (rows, other, &row::module);
        if (to != rows.end () && can_move (id, to->id, above))
          move_row = run ([id, above, target = to->id] (state &s)
                            { s.move (id, target, above); });
        choices.push_back (
            { above ? _ ("move up") : _ ("move down"), std::move (move_row) });
      }
    action erase;
    const auto &stack = context.editor.current ()->stack;
    if (std::ranges::any_of (stack,
                             [&] (const instance &other)
                               {
                                 return other.id != id
                                        && other.params.name
                                               == item->params.name;
                               }))
      erase = run (
          [id] (state &s)
            {
              s.commit (remove_instance (*s.context.editor.current (), id));
            });
    choices.push_back ({ _ ("delete this instance"), std::move (erase) });
    choices.push_back (
        { _ ("rename"), run ([id] (state &s) { s.rename (id); }), {}, true });
    popup_menu (r->header->instances, std::move (choices));
  }

  void
  header (row &r)
  {
    const auto id = r.id;
    r.header = add_module_header (
        r.heading, r.menu, _ (r.definition->label),
        run (
            [id] (state &s)
              {
                if (auto *r = s.find (id))
                  {
                    if (s.groups->quick ())
                      module_group_menu (
                          r->heading, *s.hooks.layouts, module_view::quick,
                          s.run ([] (state &bound) { bound.refresh (); }),
                          r->definition->name);
                    else
                      s.menu (id);
                  }
              }),
        run ([id] (state &s) { s.instances (id); }),
        run ([id] (state &s) { s.reset (id); }),
        run (
            [id] (state &s)
              {
                if (const auto *item = s.context.find (id))
                  if (auto selected = automatic_preset (
                          s.store, item->params.name,
                          read_metadata (s.store,
                                         s.context.editor.current ()->source)))
                    {
                      s.preset (id, selected->settings, selected->name,
                                std::move (selected->resources));
                      return;
                    }
                s.reset (id);
              }),
        run ([id] (state &s) { s.rename (id); }),
        [weak = weak_from_this (), id] (std::string name)
          {
            if (auto s = weak.lock (); s && s->attached)
              if (const auto *item = s->context.find (id);
                  item && item->name != name)
                if (auto root = s->context.editor.with_instance (id))
                  s->commit (rename_instance (**root, id, std::move (name)));
          });
    if (operation (r.definition->name).can_add_another ())
      {
        gtk_widget_set_tooltip_text (
            r.header->instances,
            _ ("multiple instance actions\nright-click creates new instance"));
        bind_input (r.header->instances,
                    { .secondary
                      = [add = run ([id] (state &s) { s.copy (id, false); })] (
                            pointer_sample) { add (); } });
      }
    if (hooks.bind_move)
      hooks.bind_move (
          r.heading, GTK_WIDGET (modules),
          [weak = weak_from_this (), id] (GtkWidget *from, double y)
            {
              auto s = weak.lock ();
              const auto *address = gtk::attached<field_address> (from);
              if (!s || !s->attached || !address)
                return false;
              const auto *target = s->find (id);
              return target
                     && s->move (address->id, id,
                                 y < gtk_widget_get_height (target->heading)
                                         / 2.);
            });
  }

  GtkPopover *
  open_menu (preset_target target, int delta)
  {
    auto *owner = button (target);
    if (!owner)
      return nullptr;
    if (delta)
      {
        if (context.workers)
          enqueue ({ target, delta });
        return nullptr;
      }
    cancel_steps ();
    auto *popover = popup_menu (owner, {});
    popup = popover;
    gtk::on (popover, "closed",
             run (
                 [popover] (state &s)
                   {
                     if (s.popup.get () == popover)
                       {
                         s.popup = {};
                         s.cancel_steps ();
                       }
                   }));
    auto *menu = GTK_POPOVER_MENU (popover);
    g_autoptr (GMenuItem) item = g_menu_item_new (nullptr, nullptr);
    g_menu_item_set_attribute (item, "custom", "s", "pending");
    g_menu_append_item (G_MENU (gtk_popover_menu_get_menu_model (menu)), item);
    auto *spinner = gtk_spinner_new ();
    gtk_popover_menu_add_child (menu, spinner, "pending");
    // otherwise the menu's scroller keeps focus when the first row arrives
    gtk_widget_set_focusable (spinner, true);
    gtk_widget_grab_focus (spinner);
    gtk_accessible_update_property (GTK_ACCESSIBLE (spinner),
                                    GTK_ACCESSIBLE_PROPERTY_LABEL,
                                    _ ("loading presets"), -1);
    gtk_spinner_start (GTK_SPINNER (spinner));
    bind_input (GTK_WIDGET (popover),
                { .key = [weak = weak_from_this (), target,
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
                        {
                          if (auto *id = std::get_if<instance_id> (&target))
                            return s->reset (*id);
                          return s->reset (
                              *std::get<const color_panel *> (target));
                        }
                      return false;
                    } });
    pending.push_back ({ target, menu_query{} });
    next_step ();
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
    if (groups)
      groups->reveal (panel.name);
    gtk_toggle_button_set_active (GTK_TOGGLE_BUTTON (r->heading), true);
    return gtk_widget_grab_focus (r->heading);
  }

  bool
  reset (const color_panel &panel)
  {
    cancel_recipe ();
    const auto changed = send (
        set_colors{ panel.defaults (context.editor.current ()->input) });
    // also discard an unfinished file choice if the defaults already apply
    if (auto *r = find (panel))
      r->content.refresh (true);
    return changed;
  }

  void
  apply_color (const color_panel &panel, const preset_entry &entry,
               const std::map<asset_id, pinned_asset> &profiles)
  {
    const auto colors = resolve_color_preset (
        panel.name, std::get<color_change> (entry.value),
        initial_color (context.editor.current ()->input));
    present (document).change (colors, profiles);
    if (auto *r = find (panel))
      {
        r->content.refresh (true);
        remember_preset (r->menu, { panel.name, entry.name });
      }
  }

  void
  preset (const color_panel &panel, std::string name, color_preset choice)
  {
    cancel_recipe ();
    preset_entry entry{ std::move (name), choice.colors };
    apply_color (panel, entry, choice.profiles);
    cursor.emplace (&panel, context.editor.current (), std::move (entry));
  }

  void
  preset (const color_panel &panel, const std::string &name)
  {
    preset (panel, name, load_color_preset (store, panel.name, name));
  }

  void
  automatic (const color_panel &panel)
  {
    if (auto choice = automatic_color_preset (
            store, panel.name,
            read_metadata (store, context.editor.current ()->source)))
      preset (panel, std::move (choice->first), std::move (choice->second));
    else
      reset (panel);
  }

  GtkPopover *
  menu (const color_panel &panel, int delta = 0)
  {
    return open_menu (&panel, delta);
  }

  void
  add (const color_panel &panel)
  {
    const auto menu
        = run<int> ([&panel] (state &s, int step) { s.menu (panel, step); });
    const frame f (_ (panel.label), nullptr, panel.name, menu);
    add_module_header_buttons (
        f.heading, f.menu, run ([&panel] (state &s) { s.reset (panel); }),
        nullptr, run ([&panel] (state &s) { s.automatic (panel); }));
    bind_input (f.heading,
                { .secondary = [menu] (pointer_sample) { menu (0); } });
    auto content = panel.build (*document);
    // most photographs need no other colors, so it is the user who opens it
    f.fill (content.widget, false);
    gtk::on (f.heading, "toggled", run ([] (state &s) { s.select ({}); }));
    auto *focus = gtk_event_controller_focus_new ();
    gtk::on (focus, "enter",
             run (
                 [&panel, module = f.module] (state &s)
                   {
                     s.select ({});
                     gtk_widget_add_css_class (module, "focused");
                     s.remember_focus (&panel);
                   }));
    gtk::on (focus, "leave", [module = f.module]
               { gtk_widget_remove_css_class (module, "focused"); });
    gtk_widget_add_controller (f.module, focus);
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

  static const char *
  alias (const instance &item)
  {
    if (item.name.empty () || item.name == "0")
      return "";
    return item.name_edited ? item.name.c_str () : _ (item.name.c_str ());
  }

  std::string
  label (const instance &item, const char *separator = " - ") const
  {
    const auto *def = definition (item.params);
    std::string title = def ? _ (def->label) : _ ("operation");
    if (const auto *name = alias (item); *name)
      return title + separator + name;
    return title;
  }

  static bool
  blending (const instance &item, input_kind kind)
  {
    const auto &spec = operation (item.params.name);
    // earlier edits could blend a sensor operation on an RGB original
    return spec.preserves_frame ()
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
    gtk_widget_add_css_class (enabled, "module-power");
    gtk_widget_set_tooltip_text (enabled, _ ("enable or disable this module"));
    const auto &spec = operation (item.params.name);
    gtk_widget_set_visible (
        enabled, spec.reads == spec.gives
                     && !module_unavailable (context, item.params.name));
    const auto title = label (item);
    gtk::attach<field_address> (enabled, id, "");
    const auto description = title + " - " + _ ("enabled");
    gtk_accessible_update_property (GTK_ACCESSIBLE (enabled),
                                    GTK_ACCESSIBLE_PROPERTY_LABEL,
                                    description.c_str (), -1);
    const frame f (
        title.c_str (), enabled, def ? def->name : nullptr,
        run<int> ([id] (state &s, int step) { s.menu (id, step); }));
    gtk::attach<field_address> (f.heading, id, "");
    const bool blend = blending (item, context.editor.current ()->input.kind);
    auto *body = GTK_BOX (gtk_box_new (GTK_ORIENTATION_VERTICAL, 0));
    const bool initially_open
        = !groups
          || context.preferences->text (
                 std::format ("plugins/darkroom/{}", spec.name), "expanded")
                 == "1";
    f.fill (GTK_WIDGET (body), initially_open);
    if (!def || !def->build)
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
                     s.remember_focus (id);
                   }));
    gtk_widget_add_controller (f.module, focus);
    gtk::on (
        f.heading, "toggled",
        run (
            [id] (state &s)
              {
                auto *r = s.find (id);
                if (!r)
                  return;
                if (s.groups && s.groups->quick ())
                  {
                    s.focus (id);
                    return;
                  }
                const bool open = gtk_toggle_button_get_active (
                    GTK_TOGGLE_BUTTON (r->heading));
                if (s.groups)
                  s.context.preferences->set_text (
                      std::format ("plugins/darkroom/{}", r->definition->name),
                      "expanded", open ? "1" : "0");
                const bool collapse = s.groups
                                      && (s.preference (single_module)
                                          != r->header->reverse_single ());
                if (open)
                  {
                    if (collapse)
                      for (const auto &other : s.rows)
                        if (other.id != id
                            && (!s.preference (group_only)
                                || gtk_widget_get_visible (other.module ())))
                          gtk_toggle_button_set_active (
                              GTK_TOGGLE_BUTTON (other.heading), false);
                    s.populate (*r);
                    if (s.groups && s.preference (scroll_to_module))
                      scroll_to_header (r->heading);
                    s.select (id);
                  }
                else if (s.selected == id)
                  s.select ({});
              }));
    gtk_box_append (modules, f.module);

    gtk_check_button_set_active (GTK_CHECK_BUTTON (enabled), item.enabled);
    auto toggle = run (
        [id] (state &s)
          {
            const auto *it = s.context.find (id);
            const auto *r = s.find (id);
            if (!it || !r)
              return;
            auto *button = GTK_CHECK_BUTTON (r->enabled);
            if (gtk_check_button_get_active (button) == it->enabled)
              return;
            const bool on = !it->enabled;
            if (!s.send (set_enabled{ id, on }))
              gtk_check_button_set_active (button, !on);
            else if (s.groups && s.preference (activate_expand))
              {
                if (auto *current = s.find (id))
                  gtk_toggle_button_set_active (
                      GTK_TOGGLE_BUTTON (current->heading), on);
              }
            else if (!on && s.selected == id)
              s.blur_hidden ();
          });
    gtk::on (enabled, "toggled", std::move (toggle));
    auto &r
        = rows.emplace_back (id, def, f.heading, enabled, f.menu,
                             panel_content{}, panel_content{}, blend, body);
    if (groups)
      header (r);
    if (initially_open || find_instance (*context.editor.current (), id))
      populate (r);
  }

  void
  populate (row &r)
  {
    if (r.content.widget || !r.definition || !r.definition->build)
      return;
    const auto id = r.id;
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
    if (groups)
      if (auto *reason = module_unavailable (context, r.definition->name))
        {
          r.content.widget = gtk_label_new (reason);
          gtk_label_set_wrap (GTK_LABEL (r.content.widget), true);
          gtk_box_append (r.body, r.content.widget);
          return;
        }
    r.content = r.definition->build (binding, id);
    if (r.content.widget)
      gtk_box_append (r.body, r.content.widget);
    if (binding.preferences)
      if (const auto *key = guide_autoshow (r.definition->name))
        {
          r.guides = module_guide_controls (
              *binding.preferences, *key,
              run ([] (state &s) { s.refresh_guides (); }),
              [weak = weak_from_this (), id, body = gtk::weak (r.body)]
                {
                  auto s = weak.lock ();
                  auto *r = s && s->attached ? s->find (id) : nullptr;
                  return r && r->body == body.get () && s->context.find (id);
                });
          gtk_box_append (r.body, r.guides->widget);
        }
    if (!groups && r.definition->quick)
      r.quick = r.definition->quick (binding, id);
    for (const auto *panel : { &r.content, &r.quick })
      {
        if (panel->display)
          panel->display (sliders);
        bind_presets (panel->widget);
      }
    if (r.quick.widget)
      gtk_box_append (quick, r.quick.widget);
    if (hooks.blend && r.blend && r.content.widget)
      hooks.blend (GTK_BOX (gtk_widget_get_parent (r.heading)), r.body, id);
  }

  void
  ensure (const panel_definition &def)
  {
    const auto name = std::string_view (def.name);
    if (notices.contains (name)
        || std::ranges::any_of (rows, [&] (const row &r)
                                  { return r.definition == &def; }))
      return;
    std::string reason;
    if (auto *notice = module_unavailable (context, name))
      reason = notice;
    else
      {
        auto id = context.editor.prepare (module_defaults (context, name));
        if (id)
          return add (present (context.find (*id)));
        reason = explain (id.error ());
      }
    const frame f (_ (def.label), nullptr, def.name, [] (int) {});
    gtk_widget_set_visible (f.menu, false);
    auto *message = gtk_label_new (reason.c_str ());
    gtk_label_set_wrap (GTK_LABEL (message), true);
    f.fill (message, false);
    gtk_box_append (modules, f.module);
    notices.emplace (name, f.module);
  }

  void
  project (row &r, const std::vector<std::string> &keys)
  {
    if (r.controls == keys)
      return;
    if (r.quick.widget)
      {
        r.quick.unbind ();
        gtk_box_remove (GTK_BOX (r.module ()), r.quick.widget);
        r.quick = {};
      }
    r.controls = keys;
    if (!keys.empty ())
      {
        populate (r);
        r.quick = project_fields (r.content.widget, keys);
        gtk_box_append (GTK_BOX (r.module ()), r.quick.widget);
      }
    gtk_widget_set_visible (
        GTK_WIDGET (r.body),
        keys.empty ()
            && gtk_toggle_button_get_active (GTK_TOGGLE_BUTTON (r.heading)));
  }

  void
  arrange ()
  {
    // an unaccepted preview must keep its dormant identity on cancellation
    const auto root = context.editor.accepted ();
    const bool compact = groups && groups->quick ();
    if (compact)
      select ({});
    std::map<std::string, std::vector<std::string>, std::less<>> controls;
    if (groups)
      {
        if (compact)
          for (const auto &control : hooks.layouts->active ().controls)
            if (control.label ())
              controls[control.operation].push_back (control.key);
        for (const auto &def : definitions)
          if (groups->visible (def.name, false, false)
              || controls.contains (def.name))
            ensure (def);
      }
    order.clear ();
    for (const auto &item : root->stack)
      {
        auto *r = find (item.id);
        if (!r->live)
          {
            context.editor.discard (item.id);
            r->live = true;
            populate (*r);
            auto *header = GTK_BOX (gtk_widget_get_parent (r->heading));
            if (hooks.header)
              hooks.header (header, r->id);
          }
        const auto &spec = operation (item.params.name);
        order.emplace_back (spec.order, r->module (), item.id, spec.name);
      }
    if (document)
      {
        for (const auto &r : colors)
          {
            auto *module
                = gtk_widget_get_parent (gtk_widget_get_parent (r.heading));
            gtk_widget_set_visible (
                module,
                !groups || groups->visible (r.definition->name, true, true));
            order.insert (
                r.definition == &input_colors
                    ? order.begin () + root.working_start ()
                    : order.end (),
                { r.definition == &input_colors ? 0. : double (INT_MAX),
                  module });
          }
      }
    const auto pending
        = [&] (std::string_view name, GtkWidget *module, instance_id id = {})
      {
        const auto &spec = operation (name);
        const auto at
            = std::ranges::find_if (order, [&] (const module_position &p)
                                      { return p.rank > spec.order; });
        order.insert (at, { spec.order, module, id, spec.name });
      };
    for (const auto &[name, module] : notices)
      {
        gtk_widget_set_visible (module, groups->visible (name, false, false));
        pending (name, module);
      }
    for (auto &r : rows)
      {
        const auto &item = present (context.find (r.id));
        if (!r.live)
          pending (item.params.name, r.module (), r.id);
        if (groups)
          {
            const auto choice = controls.find (item.params.name);
            const auto last = std::ranges::find_if (
                root->stack | std::views::reverse, [&] (const instance &other)
                  { return other.params.name == item.params.name; });
            const bool chosen = choice != controls.end ()
                                && (!r.live || last->id == item.id);
            project (r, chosen ? choice->second : std::vector<std::string>{});
          }
        const bool shown = !groups || !r.controls.empty ()
                           || groups->visible (item.params.name, item.enabled,
                                               r.live, item.name);
        gtk_widget_set_visible (r.module (), shown);
      }
    if (groups)
      {
        // hidden and unavailable headers still constrain movement
        const auto missing = [&] (std::string_view name)
          {
            if (!std::ranges::contains (order, name, &module_position::name))
              pending (name, nullptr);
          };
        for (auto name : mosaic_order)
          missing (name);
        for (auto name : { "demosaic", "flip", "crop" })
          missing (name);
        std::ranges::reverse (order);
      }
    GtkWidget *previous = nullptr;
    for (const auto &p : order)
      {
        if (!p.module)
          continue;
        if (gtk_widget_get_prev_sibling (p.module) != previous)
          gtk_box_reorder_child_after (modules, p.module, previous);
        previous = p.module;
      }
  }

  void
  refresh ()
  {
    context.actions.automatic_names = preference (automatic_name);
    const auto root = context.editor.current ();
    if (document && colors.empty ())
      {
        add (input_colors);
        add (output_colors);
      }
    const bool now = monochrome_sensor (root);
    const bool changed = std::exchange (monochrome, now) != now;
    if (changed)
      {
        for (const auto &[name, module] : notices)
          gtk_box_remove (modules, module);
        notices.clear ();
      }
    // each widget owns its gesture, even while other instances come or go
    std::erase_if (rows,
                   [&] (row &r)
                     {
                       const auto *item = context.find (r.id);
                       if (item && r.definition == definition (item->params)
                           && r.blend == blending (*item, root->input.kind)
                           && !(changed
                                && (item->params.name == "channelmixerrgb"
                                    || item->params.name == "colorreconstruct"
                                    || item->params.name == "highlights"
                                    || item->params.name == "cacorrect")))
                         return false;
                       release (r);
                       return true;
                     });
    for (const auto &item : root->stack)
      if (!find (item.id))
        add (item);
    arrange ();
    for (auto &r : colors)
      {
        if (context.preferences)
          update_module_header_buttons (
              r.heading, context.preferences->get (header_buttons));
        r.content.refresh (false);
      }
    for (auto &r : rows)
      {
        const auto &item = present (context.find (r.id));
        gtk_check_button_set_active (GTK_CHECK_BUTTON (r.enabled),
                                     item.enabled);
        if (r.header)
          r.header->update (alias (item), r.enabled,
                            preference (module_warnings)
                                ? module_warning (context, item)
                                : nullptr,
                            context.preferences->get (header_buttons));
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
  binding->context.preferred = [&c = binding->context] (instance_id target)
    {
      return module_defaults (c, present (c.find (target)).params.name,
                              target);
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
  binding->context.report = hooks.report;
  binding->context.cancel_pick = std::move (hooks.cancel_pick);
  binding->context.force_pan = std::move (hooks.force_pan);
  binding->context.pick = std::move (pick);
  binding->context.pick_area = std::move (pick_area);
  binding->context.sample = std::move (hooks.sample);
  binding->context.analyze = std::move (hooks.analyze);
  binding->context.pick_input = std::move (hooks.pick_input);
  binding->context.canvas_free = std::move (hooks.canvas_free);
  if (workers)
    binding->document.emplace (
        binding->image, original, *workers,
        hooks.preferences && hooks.preferences->get (files::allow_lab_output),
        hooks.installed);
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
panel_stack::field (instance_id id, std::string_view key,
                    field_lookup lookup) const
{
  const auto *r = binding->find (id);
  if (!r)
    return nullptr;
  if (auto *field = module_field (r->content.widget, key, lookup))
    return field;
  return module_field (r->quick.widget, key, lookup);
}

std::optional<instance_id>
panel_stack::prepare (std::string_view operation)
{
  auto &s = *binding;
  const auto def
      = std::ranges::find (s.definitions, operation, &panel_definition::name);
  if (def == s.definitions.end () || !s.groups)
    return {};
  const auto size = s.rows.size ();
  s.ensure (*def);
  if (size != s.rows.size ())
    s.arrange ();
  const auto it = std::ranges::find (s.rows, &*def, &row::definition);
  if (it == s.rows.end ())
    return {};
  s.populate (*it);
  return it->id;
}

std::optional<instance_id>
panel_stack::focused () const
{
  return binding->selected;
}

bool
panel_stack::frame_guides () const
{
  auto &s = *binding;
  if (const auto claim = s.tool.lock (); claim && claim->active ())
    if (const auto *r = s.find (*s.owner); r && r->content.draws_guides)
      return false;
  const auto *item = s.selected ? s.context.find (*s.selected) : nullptr;
  return s.context.preferences
         && guides_visible (*s.context.preferences,
                            item ? item->params.name : "");
}

void
panel_stack::refresh_guides ()
{
  binding->refresh_guides ();
}

void
panel_stack::publish (const operation_readings &readings,
                      const view_frame *frame)
{
  binding->publish (readings, frame);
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

void
panel_stack::refresh ()
{
  binding->refresh ();
}

module_groups &
panel_stack::groups ()
{
  return binding->groups.value ();
}

settings
panel_stack::initial (std::string_view name) const
{
  return module_defaults (binding->context, name);
}

bool
panel_stack::available (std::string_view name) const
{
  return !module_unavailable (binding->context, name);
}

bool
panel_stack::toggle (std::string_view name, std::optional<instance_id> target)
{
  if (!binding->groups)
    return false;
  show (panel_page::modules);
  const auto &layouts = *binding->hooks.layouts;
  const auto *item = target ? binding->context.find (*target) : nullptr;
  if (layouts.active ().visible (layouts.tab (), name, item && item->enabled,
                                 item != nullptr))
    groups ().show (layouts.tab ());
  else
    groups ().reveal (name);
  for (const auto &r : binding->rows)
    if (r.definition && name == r.definition->name
        && (!target || r.id == *target))
      {
        if (!expanded (r.id))
          return focus (r.id);
        gtk_toggle_button_set_active (GTK_TOGGLE_BUTTON (r.heading), false);
        return true;
      }
  const auto notice = binding->notices.find (name);
  if (notice == binding->notices.end ())
    return false;
  auto *button = *gtk::attached<GtkWidget *> (notice->second);
  gtk_toggle_button_set_active (GTK_TOGGLE_BUTTON (button), true);
  return gtk_widget_grab_focus (button);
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
  return binding->loading || binding->navigating || binding->parked
         || writing_presets (binding->root) || reading_presets (binding->root);
}

void
panel_stack::resume_presets ()
{
  resume_preset_focus (binding->root);
  if (binding->parked)
    binding->next_step ();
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
