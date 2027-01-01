/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ui/views/darkroom.hpp"
#include "catalog/edit_presets.h"
#include "catalog/variables.hpp"
#include "ops/highlights/settings.h"
#include "runtime/focus.h"
#include "runtime/photo.h"
#include "ui/dtgtk/paint.hpp"
#include "ui/gui/guides.hpp"
#include "ui/gui/presets.hpp"
#include "ui/gui/settings.hpp"
#include "ui/gui/workspace.hpp"
#include "ui/libs/scopes.hpp"
#include "ui/masks/editor.hpp"
#include "ui/views/inspection.hpp"
#include <cmath>

#include <algorithm>
#include <glib/gi18n.h>
#include <limits>
#include <utility>

namespace dt
{
static bound_target
_profile (dt_colorspaces_color_profile_type_t type)
{
  return bind_target ({ type, "", DT_INTENT_RELATIVE_COLORIMETRIC, 0,
                        DT_HDR_REFERENCE_WHITE_NITS });
}

static gtk::owned<GtkBox>
_column ()
{
  return gtk::hold (GTK_BOX (gtk_box_new (GTK_ORIENTATION_VERTICAL, 4)));
}

darkroom::darkroom (GtkApplication *app, catalog_store &store,
                    edit_events &events, work_queue &workers,
                    GtkWindow *window, std::shared_ptr<render_dispatch> engine)
    : darkroom (
          editor_host{ window ? window : open_window (app, "darktable") },
          store, events, workers,
          engine ? std::move (engine) : std::make_shared<render_dispatch> ())
{
  owned = !window;
  arrange ();
}

darkroom::darkroom (editor_host place, catalog_store &store,
                    edit_events &events, work_queue &workers,
                    std::shared_ptr<render_dispatch> engine)
    : store (store), events (events), workers (workers),
      host (std::move (place)), execution (std::move (engine)),
      images (store, events, workers, progress.remote ()), owned (false),
      primary{ host.window, nullptr, {}, _profile (DT_COLORSPACE_LIN_REC709) },
      second{ nullptr, nullptr, {}, primary.monitor },
      stage (
          gtk::hold (GTK_BOX (gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 0)))),
      center (gtk::hold (GTK_OVERLAY (gtk_overlay_new ()))),
      controls (_column ()),
      pages{ _column (), _column (), _column (), _column () }
{
  gtk_widget_set_hexpand (GTK_WIDGET (center.get ()), true);
  gtk_box_append (stage.get (), GTK_WIDGET (center.get ()));
  if (host.output)
    primary.output = *host.output;
  else
    follow_display (primary);
  screen_label = gtk_drawing_area_new ();
  gtk_widget_add_css_class (screen_label, "screen-status");
  gtk::attach<std::string> (screen_label);
  gtk::draw (
      GTK_DRAWING_AREA (screen_label),
      [] (GtkDrawingArea *area, cairo_t *cr, int width, int height)
        {
          g_autoptr (PangoLayout) layout = pango_cairo_create_layout (cr);
          g_autoptr (PangoFontDescription) font = pango_font_description_copy (
              pango_context_get_font_description (
                  gtk_widget_get_pango_context (GTK_WIDGET (area))));
          pango_font_description_set_weight (font, PANGO_WEIGHT_BOLD);
          pango_font_description_set_absolute_size (font, 20 * PANGO_SCALE);
          pango_layout_set_font_description (layout, font);
          pango_layout_set_width (layout,
                                  std::max (1, width - 48) * PANGO_SCALE);
          pango_layout_set_ellipsize (layout, PANGO_ELLIPSIZE_MIDDLE);
          pango_layout_set_text (
              layout, gtk::attached<std::string> (area)->c_str (), -1);
          PangoRectangle ink;
          pango_layout_get_pixel_extents (layout, &ink, nullptr);
          cairo_move_to (cr, 24, height - ink.height - 32);
          pango_cairo_layout_path (cr, layout);
          cairo_set_source_rgb (cr, .7, .7, .7);
          cairo_fill_preserve (cr);
          cairo_set_line_width (cr, .7);
          cairo_set_source_rgb (cr, .3, .3, .3);
          cairo_stroke (cr);
        });
  gtk_widget_set_can_target (screen_label, false);
  gtk_widget_set_visible (screen_label, false);
  gtk_overlay_add_overlay (center.get (), screen_label);
  information = GTK_LABEL (gtk_label_new (nullptr));
  gtk_label_set_ellipsize (information, PANGO_ELLIPSIZE_END);
  gtk_label_set_ellipsize (footer.get (), PANGO_ELLIPSIZE_END);
  gtk_widget_set_visible (information_line (), false);
  auto *info_widget = GTK_WIDGET (information);
  gtk_widget_set_can_target (info_widget, false);
  gtk_widget_set_visible (info_widget, false);
  gtk_widget_add_css_class (info_widget, "osd");
  gtk_overlay_add_overlay (center.get (), info_widget);
  loading = GTK_LABEL (gtk_label_new (nullptr));
  gtk_label_set_ellipsize (loading, PANGO_ELLIPSIZE_MIDDLE);
  gtk_label_set_justify (loading, GTK_JUSTIFY_CENTER);
  gtk_label_set_yalign (loading, .88f);
  g_autoptr (PangoAttrList) attrs = pango_attr_list_new ();
  pango_attr_list_insert (attrs, pango_attr_weight_new (PANGO_WEIGHT_BOLD));
  pango_attr_list_insert (attrs,
                          pango_attr_size_new_absolute (14 * PANGO_SCALE));
  pango_attr_list_insert (attrs,
                          pango_attr_foreground_new (65535, 65535, 65535));
  gtk_label_set_attributes (loading, attrs);
  gtk_widget_set_can_target (GTK_WIDGET (loading), false);
  gtk_widget_set_visible (GTK_WIDGET (loading), false);
  gtk_overlay_add_overlay (center.get (), GTK_WIDGET (loading));
  gtk_widget_set_vexpand (widget (), true);
  definitions.assign (editor_panels ().begin (), editor_panels ().end ());
  const char *items[]{ _ ("scopes off"), _ ("color picker"),
                       _ ("histogram"),  _ ("waveform"),
                       _ ("RGB parade"), _ ("vectorscope"),
                       _ ("split"),      nullptr };
  mode = GTK_DROP_DOWN (gtk_drop_down_new_from_strings (items));
  gtk_accessible_update_property (
      GTK_ACCESSIBLE (mode), GTK_ACCESSIBLE_PROPERTY_LABEL, _ ("scopes"), -1);
  gtk_box_append (controls.get (), GTK_WIDGET (mode));
  gtk_widget_set_visible (GTK_WIDGET (mode), false);
  gtk_drop_down_set_selected (
      mode, host.preferences ? host.preferences->get (inspection::mode) : 3);
  links.push_back (
      gtk::connect (mode, "notify::selected", [this] { select_scope (); }));
  sample = GTK_LABEL (gtk_label_new (nullptr));
  gtk_box_append (controls.get (), GTK_WIDGET (sample));
  apply_sample = gtk_button_new_with_label (_ ("set exposure to middle gray"));
  gtk_widget_set_visible (apply_sample, false);
  gtk_box_append (controls.get (), apply_sample);
  links.push_back (
      gtk::connect (apply_sample, "clicked",
                    [this]
                      {
                        auto action = std::exchange (suggestion, {});
                        if (action && shown)
                          action->accept (*primary.view, *shown->edit);
                      }));
  graphs
      = std::make_unique<dt::scopes> (*this, host.preferences, workers, mode);
  scope = graphs->widget ();
  gtk_box_append (controls.get (), scope);
  for (const auto *event : { "map", "unmap" })
    links.push_back (gtk::connect (
        scope, event,
        [this]
          {
            if (shown && primary.canvas && !(samples && samples->wanted ())
                && gtk_widget_get_mapped (primary.canvas.get ()))
              request (primary);
          }));
  links.push_back (
      gtk::connect (host.window, "notify::focus-widget",
                    [this]
                      {
                        if (primary.canvas)
                          gtk_widget_queue_draw (primary.canvas.get ());
                        if (picker && modules)
                          if (const auto id = modules->focused ();
                              id && id != picker->measurement.through)
                            clear_sample ();
                      }));
  listener = events.subscribe (
      [this] (const edit_event &event)
        {
          if (!primary.window || !shown)
            return;
          const auto &document = shown->edit->document;
          if (const auto *update = std::get_if<catalog_change> (&event);
              update && (shown->variables || shown->loading_variables)
              && std::ranges::contains (update->versions,
                                        document.version ().id))
            {
              if (auto old = std::exchange (shown->loading_variables, {}))
                old->cancel ();
              shown->variables.reset ();
              request (primary);
              request (second);
              return;
            }
          const auto *change = std::get_if<live_edit> (&event);
          if (!change || change->session != document.editor.id ())
            return;
          if (picker && picker->region ())
            {
              picker->cancel ();
              selection.reset ();
              sampling->redraw ();
            }
          else if (picker)
            clear_sample ();
          request (primary);
          if (!second.reference)
            request (second);
          // the end of a gesture has no event of its own
          if (document.editor.dragging () || document.unsaved ())
            plan_save ();
        });
}

void
darkroom::arrange ()
{
  auto *window = primary.window.get ();
  auto shell
      = show_workspace (window, gtk_box_new (GTK_ORIENTATION_VERTICAL, 0));
  shell.show_sidebar (shell.left, false);
  layout = gtk_window_get_child (window);
  gtk_box_append (GTK_BOX (shell.center), widget ());
  gtk_widget_set_size_request (GTK_WIDGET (shell.right), 266, -1);
  gtk_box_append (shell.right, scopes ());
  gtk_box_append (shell.right, snapshots ());
  for (const auto &page : pages)
    gtk_box_append (shell.right, GTK_WIDGET (page.get ()));
  status = GTK_LABEL (gtk_label_new (nullptr));
  gtk_box_append (shell.bottom, GTK_WIDGET (status));
  const auto button = [&] (const char *name, auto run)
    {
      auto *widget = gtk_button_new_with_label (name);
      links.push_back (gtk::connect (widget, "clicked", std::move (run)));
      gtk_box_append (shell.toolbar, widget);
    };
  button (_ ("undo"), [this] { history (false); });
  button (_ ("redo"), [this] { history (true); });
  button (_ ("add exposure"), [this] { add_exposure (); });
  bind_input (layout, { .key = [this] (guint key, GdkModifierType modifiers)
                          {
                            if (modifiers != GDK_CONTROL_MASK)
                              return this->key (key, modifiers);
                            if (key == GDK_KEY_z || key == GDK_KEY_y)
                              history (key == GDK_KEY_y);
                            else
                              return this->key (key, modifiers);
                            return true;
                          } });
  links.push_back (
      gtk::connect (window, "close-request",
                    [this]
                      {
                        finish_controls ();
                        if (images.durable () && !events.publishing ()
                            && !writing_presets (widget ()))
                          {
                            disconnect ();
                            return false;
                          }
                        depart = [this] (const std::string &reason)
                          {
                            if (reason.empty ())
                              gtk_window_close (this->window ());
                            else
                              resume_saving ();
                          };
                        progress ();
                        return true;
                      }));
  gtk_window_present (window);
}

bool
darkroom::key (guint key, GdkModifierType modifiers)
{
  return (masks && masks->key (key, modifiers))
         || (primary.canvas
             && canvas_key (primary.canvas.get (), key, modifiers));
}

void
darkroom::disconnect ()
{
  listener.reset ();
  if (info)
    info->cancel ();
  info.reset ();
  panel_request = {};
  links.clear ();
  comparison.reset ();
  samples.reset ();
  sampling.reset ();
  clear_sample ();
  save_timer = {};
  retry = {};
  images.cancel ();
  masks.reset ();
  modules.reset ();
  for (auto *s : { &primary, &second })
    if (s->canvas)
      {
        s->retire ();
        unbind_canvas (s->canvas.get ());
      }
  shown.reset ();
  primary.display.reset ();
  second.display.reset ();
  if (second.window)
    {
      unbind_input (GTK_WIDGET (second.window.get ()));
      gtk_window_destroy (second.window.get ());
    }
  if (auto *window = primary.window.get ();
      window && layout && gtk_window_get_child (window) == layout)
    {
      unbind_input (layout);
      gtk_window_set_child (window, nullptr);
    }
}

darkroom::~darkroom ()
{
  disconnect ();
  if (owned && primary.window)
    gtk_window_destroy (primary.window.get ());
}

void
darkroom::report (std::string text)
{
  message = std::move (text);
  if (host.report)
    host.report (message);
  // a save observer can close the window before save returns
  else if (layout && primary.window
           && gtk_window_get_child (primary.window.get ()) == layout)
    gtk_label_set_text (status, message.c_str ());
}

void
darkroom::history (bool forward)
{
  if (auto image = current ())
    {
      if (host.modules.layouts)
        modules->groups ().show (layouts ().tab ());
      image->actions.send (image->document.editor.id (),
                           forward ? edit_command{ redo{} }
                                   : edit_command{ undo{} });
    }
}

void
darkroom::plan_save ()
{
  // the first change sets the time. later ones must not postpone it
  if (!deciding && !save_timer)
    save_timer = gtk::after (save_bound, [this] { begin_save (); });
}

void
darkroom::begin_save ()
{
  images.save ();
  if (images.durable ())
    save_failed ({});
  else if (!images.saving ())
    plan_save ();
}

void
darkroom::save_failed (std::string reason)
{
  if (reason == failure)
    return;
  failure = std::move (reason);
  if (host.unsaved)
    host.unsaved (failure);
  else
    report (failure);
}

void
darkroom::finish_controls ()
{
  if (modules)
    modules->cancel_recipe ();
  // a released click is pending until GTK rules out a double click
  if (shown && shown->edit->document.editor.dragging ())
    {
      masks.reset ();
      modules.reset ();
      images.cancel_drag ();
    }
}

bool
darkroom::save ()
{
  if (deciding)
    return false;
  begin_save ();
  return images.saving () || images.durable ();
}

bool
darkroom::switching (version_id id) const
{
  const auto next = requested ();
  const auto bound = images.current ();
  return next == id
         || ((next || deciding || depart) && bound
             && bound->document.version ().id == id);
}

std::future<std::optional<version_info>>
darkroom::observe_save (std::function<void ()> wake)
{
  if (!save ())
    throw std::runtime_error (_ ("cannot save this edit"));
  receipt observer{ {}, std::move (wake) };
  auto result = observer.result.get_future ();
  if (images.saving ())
    receipts.push_back (std::move (observer));
  else
    {
      observer.result.set_value (images.current ()->document.version ());
      observer.wake ();
    }
  return result;
}

void
darkroom::settled (std::optional<version_info> version,
                   std::exception_ptr error)
{
  for (auto &observer : std::exchange (receipts, {}))
    {
      if (error)
        observer.result.set_exception (error);
      else
        observer.result.set_value (version);
      observer.wake ();
    }
}

void
darkroom::resume_saving ()
{
  deciding = false;
  if (current () && !modules)
    bind_panels ();
  plan_save ();
  progress ();
}

void
darkroom::leave (std::function<void (std::string)> done)
{
  depart = std::move (done);
  deciding = false;
  retry = {};
  // a save observer can ask to leave while the session is publishing
  if (events.publishing ())
    return progress ();
  finish_controls ();
  if (images.requested ())
    {
      const auto target = images.requested ();
      images.cancel ();
      restore (target);
    }
  begin_save ();
  if (images.durable () && !writing_presets (widget (), progress.remote ()))
    {
      // a continuation can stay in this editor. the save wakeup may have
      // carried a frame completion that poll has not consumed yet
      progress ();
      return std::exchange (depart, {}) ({});
    }
}

void
darkroom::show_loading (const std::string &text)
{
  gtk_label_set_text (loading, text.c_str ());
  gtk_widget_set_visible (GTK_WIDGET (loading), !text.empty ());
}

bool
darkroom::open (version_id version, const std::string &name,
                bool loading_screen)
{
  if (depart || deciding)
    return false;
  report ({});
  retry = {};
  attempts = 0;
  finish_controls ();
  images.request (version);
  if (!images.requested ())
    {
      restore ();
      return true;
    }
  filename = name;
  g_autofree char *text
      = g_strdup_printf (_ ("loading `%s' ..."), name.c_str ());
  show_loading (loading_screen ? text : name);
  if (!loading_screen && host.report)
    host.report (name);
  gtk_widget_set_visible (screen_label, false);
  gtk_widget_set_visible (GTK_WIDGET (information), false);
  gtk_widget_set_visible (information_line (), false);
  if (info)
    info->cancel ();
  info.reset ();
  sampling.reset ();
  clear_sample ();
  suggestion.reset ();
  gtk_widget_set_visible (apply_sample, false);
  gtk_label_set_text (sample, "");
  panel_request = {};
  masks.reset ();
  modules.reset ();
  for (auto *s : { &primary, &second })
    if (s->canvas && (s == &primary || !pin))
      {
        s->retire ();
        unbind_canvas (s->canvas.get (), s == &primary && !loading_screen);
      }
  if (shown)
    shown->retire_preview ();
  if (navigation)
    navigation ();
  graphs->refresh ();
  if (comparison)
    comparison->stop ();
  if (samples)
    samples->retire ();
  return true;
}

void
darkroom::restore (std::optional<version_id> failed)
{
  if (shown)
    {
      if (!pin)
        second.reference.reset ();
      bind (primary);
      if (shown->presented)
        {
          show_loading ({});
          bind_panels ();
        }
      if (second.window && !pin)
        bind (second);
    }
  else
    show_loading ({});
  if (host.changed && current ())
    host.changed (failed);
}

void
darkroom::bind (screen &s)
{
  const auto &image = shown->edit;
  if (!s.view)
    s.view = std::make_shared<render_view> (
        image->document.editor.id (), view_id{ &s == &second ? 2u : 1u });
  if (&s == &primary)
    sampling.reset ();
  const auto &original = shown->originals.first ();
  const auto refresh = [this, &s] { request (s); };
  if (s.canvas)
    bind_canvas (s.canvas.get (), s.view, original, refresh);
  else
    {
      s.canvas = image_canvas (&s == &second ? _ ("second preview")
                                             : _ ("photograph"),
                               s.view, original, refresh);
      links.push_back (
          gtk::connect (s.canvas.get (), "unmap", [&s] { s.retire (); }));
      if (&s == &second)
        {
          second_canvas ();
        }
      else
        {
          gtk_overlay_set_child (center.get (), s.canvas.get ());
          links.push_back (gtk::connect (s.canvas.get (), "unmap",
                                         [this]
                                           {
                                             if (shown)
                                               shown->retire_preview ();
                                             if (samples)
                                               samples->retire ();
                                             clear_sample ();
                                             panel_request = {};
                                             if (modules)
                                               modules->publish ({});
                                           }));
          links.push_back (gtk::connect (s.canvas.get (), "map",
                                         [this]
                                           {
                                             if (primary.view
                                                 && !primary.view->busy ()
                                                 && !primary.view->accepted ())
                                               request (primary);
                                           }));
        }
    }
  if (&s == &primary)
    dt::canvas_overlay (s.canvas.get (), [this] (GtkSnapshot *snapshot,
                                                 const canvas_frame &frame)
                          { draw_overlays (snapshot, frame); });
  configure_inspection ();
  on_canvas_scale (
      s.canvas.get (),
      [this, &s] (double scale)
        {
          if (&s == &primary && modules)
            modules->zoom (scale);
          if (s.native.width
              && canvas_grid (s.canvas.get (), s.native) != s.grid)
            s.rescale = gtk::idle (
                [this, &s]
                  {
                    if (s.canvas && gtk_widget_get_mapped (s.canvas.get ()))
                      request (s);
                  });
          else
            s.rescale = {};
        });
  s.readings.clear ();
  if (&s == &primary)
    select_scope ();
  else
    request (s);
}

void
darkroom::orient (ops::orientation step)
{
  const auto image = current ();
  if (!image)
    return;
  auto &editor = image->document.editor;
  const auto &stack = editor.current ()->stack;
  const auto item = std::ranges::find_if (
      stack,
      [] (const instance &i) { return i.params.is<ops::flip_settings> (); });
  const bool insert = item == stack.end ();
  const auto id = insert ? checked (editor.next_instance ()) : item->id;
  image->actions.send (editor.id (),
                       orient_photo{ id, step,
                                     shown->source ().facts.exif_orientation,
                                     insert });
}

void
darkroom::add_exposure ()
{
  if (current ())
    add_operation (new_settings (exposure_settings::name));
}

settings
darkroom::new_settings (std::string_view name) const
{
  return modules->initial (name);
}

bool
darkroom::add_operation (std::string_view name)
{
  return current () && add_operation (new_settings (name));
}

bool
darkroom::add_operation (settings params)
{
  const auto image = current ();
  const auto unavailable = [this]
    {
      const auto *message = _ ("operation unavailable at this stage");
      if (host.modules.report)
        host.modules.report (message);
      else
        report (message);
      return false;
    };
  if (!image || !modules->available (params.name))
    return unavailable ();
  auto &editor = image->document.editor;
  const auto selected = modules->focused ();
  const auto *current = selected ? editor.control (*selected) : nullptr;
  const bool focus = !current || current->params.name == params.name;
  auto added = activate_operation (editor, std::move (params));
  if (!added)
    return unavailable ();
  const auto result = image->actions.send (editor.id (), added->change);
  if (result == action_result::rejected)
    return false;
  if (host.modules.layouts && focus)
    modules->focus (added->id);
  return true;
}

void
darkroom::set_panels (std::span<const panel_definition> next)
{
  definitions.assign (next.begin (), next.end ());
  if (current ())
    {
      bind_panels ();
      const auto result = primary.view->accepted ();
      if (result && primary.view->current (result->id))
        modules->publish (result->frame->readings, result.get ());
    }
}

void
darkroom::bind_panels ()
{
  clear_sample ();
  masks.reset ();
  modules.reset ();
  const auto &image = shown->edit;
  const auto &facts = shown->source ().facts;
  auto hooks = host.modules;
  if (!hooks.report)
    hooks.report = [this] (const std::string &text) { report (text); };
  hooks.preferences = host.preferences;
  hooks.monitor = [this] { return primary.output.device; };
  hooks.harmony = graphs->services ();
  hooks.history_layout = [this] (GtkBox *bar)
    {
      snapshots ();
      comparison->history_layout (bar);
    };
  hooks.history_compare = [this] (GtkBox *row, const valid_edit &step)
    { return comparison->history_compare (row, step); };
  hooks.canvas_free = [this]
    {
      return current () && gtk_widget_get_mapped (primary.canvas.get ())
             && canvas_free (primary.canvas.get ());
    };
  hooks.force_pan = [this] { return canvas_bypassed (primary.canvas.get ()); };
  hooks.cancel_pick = [this] (GtkWidget *button)
    {
      if (picker && picker->button.get () == button)
        clear_sample ();
    };
  hooks.redraw_canvas
      = [this] { gtk_widget_queue_draw (primary.canvas.get ()); };
  hooks.request_readings = [this]
    {
      // changing focus can move directly between two modules
      panel_request = gtk::idle (
          [this]
            {
              if (modules)
                request (primary);
            });
    };
  // navigation unbinds the panels before the photograph's save is settled
  hooks.saving = [this, photo = std::weak_ptr (shown)]
    { return !photo.expired () && images.saving (); };
  hooks.after_save = [this] (std::function<void ()> ready)
    { observe_save (std::move (ready)); };
  hooks.analyze = [this] (instance_id id, measurement_grid grid,
                          input_analysis reduce, analysis_receiver receive)
    { return analyze (id, grid, std::move (reduce), std::move (receive)); };
  hooks.pick_input
      = [this] (GtkWidget *button, instance_id id, sample_extent extent,
                std::function<input_analysis (pixel_rect)> reduce,
                analysis_receiver receive)
    {
      arm ({ .button = button,
             .id = id,
             .space = measurement_space::working,
             .extent = extent,
             .grid = measurement_grid::preview },
           {}, std::move (reduce), std::move (receive));
    };
  hooks.sample = [this] (auto request, auto extent, auto receive)
    { return start_sample (request, extent, std::move (receive)); };
  masks = std::make_unique<mask_editor> (
      primary.canvas.get (), image, events, store, workers,
      shown->originals.first (), primary.view, execution,
      [this] { modules->show (panel_page::masks); }, host.preferences);
  hooks.may_display_mask = [this] (instance_id id, const char *notice)
    {
      if (!masks->displaying (id))
        return true;
      report (notice);
      return false;
    };
  hooks.editing_mask = [this] (instance_id id)
    {
      return masks->displaying (id) || masks->editing (id)
             || (picker && !picker->region ()
                 && picker->measurement.through == id);
    };
  hooks.blur = [this] (instance_id id) { masks->blur (id); };
  hooks.blend = [this] (GtkBox *header, GtkBox *body, instance_id id)
    { masks->attach (header, body, id); };
  modules = std::make_unique<panel_stack> (
      (layout ? controls : pages[0]).get (), store, image, events,
      camera_exposure (facts), facts.baseline_exposure, definitions,
      [this] (auto reference) { show_reference (std::move (reference)); },
      [this] (instance_id id, auto receive)
        {
          const auto *item = current ()->document.editor.control (id);
          if (!item)
            return;
          const auto space
              = operation (item->params.name).model == color_model::lab
                    ? measurement_space::linear_rec709
                    : measurement_space::working;
          start_sample (
              { measurement_kind::picker, space, {}, id, true },
              sample_extent::point,
              [receive = std::move (receive)] (const observation *v)
                {
                  if (v)
                    receive (std::get<picker_values> (v->values).mean);
                },
              false);
        },
      [this] (picker_control control, prepare_sample prepare)
        { arm (control, std::move (prepare)); }, shown->originals.first (),
      [this] (canvas_tool tool)
        { return claim_canvas (primary.canvas.get (), std::move (tool)); },
      std::move (hooks), &workers);
  if (!layout)
    modules->place (
        { pages[0].get (), pages[1].get (), pages[2].get (), pages[3].get () },
        host.reveal ? host.reveal : [] (panel_page) {});
  modules->zoom (canvas_magnification (primary.canvas.get ()).scale);
  masks->place (modules->mask_tools (), stage.get (), center.get (),
                host.hide_masks);
  masks->sides (sides[0], sides[1]);
}

void
darkroom::mask_sides (bool left, bool right)
{
  sides = { left, right };
  if (masks)
    masks->sides (left, right);
}

void
darkroom::set_warnings (std::optional<gamut_warning> next,
                        std::optional<raw_warning> sensor)
{
  if (gamut == next && raw == sensor)
    return;
  gamut = next;
  raw = sensor;
  if (primary.view)
    request (primary);
}

void
darkroom::screen::retire ()
{
  rescale = {};
  if (peaking)
    peaking->cancel ();
  peaking.reset ();
  texture.reset ();
}

void
darkroom::set_peaking (bool enabled)
{
  if (peaking == enabled)
    return;
  peaking = enabled;
  for (auto *s : { &primary, &second })
    update_texture (*s);
}

void
darkroom::update_texture (screen &s)
{
  if (s.peaking)
    s.peaking->cancel ();
  s.peaking.reset ();
  const auto accepted = s.view ? s.view->accepted () : nullptr;
  if (!accepted || !s.view->current (accepted->id) || !s.canvas
      || !gtk_widget_get_mapped (s.canvas.get ()))
    return;
  s.texture = accepted->frame;
  if (s.texture->warnings)
    {
      auto display = *s.texture;
      if (display.target ().linear_rgb && !display.monitor_codes)
        display.pixels = *display.warnings;
      else
        display.monitor_codes = display.warnings;
      s.texture = std::make_shared<const render_frame> (std::move (display));
    }
  set_display_texture (s.canvas.get (), s.texture);
  if (peaking)
    s.peaking = workers.submit (
        [frame = s.texture] (std::stop_token stop)
          {
            check_canceled (stop);
            return focus_peaking (frame->monitor_codes ? *frame->monitor_codes
                                                       : frame->pixels,
                                  frame->monitor_codes.has_value ());
          },
        progress.remote ());
}

GtkWidget *
darkroom::color_picker ()
{
  if (!samples)
    samples
        = std::make_unique<screen_picker> (*this, workers, host.preferences);
  return samples->widget ();
}

void
darkroom::draw_overlays (GtkSnapshot *snapshot, const canvas_frame &frame)
{
  if (samples)
    samples->draw (snapshot, frame);
  const auto *settings = host.preferences;
  if (!settings || !modules || !modules->frame_guides ())
    return;
  const auto &map = frame.map;
  const auto area = GRAPHENE_RECT_INIT (
      0, 0, float (gtk_widget_get_width (primary.canvas.get ())),
      float (gtk_widget_get_height (primary.canvas.get ())));
  auto *cr = gtk_snapshot_append_cairo (snapshot, &area);
  draw_guides (cr, current_guides (*settings), map.origin.x, map.origin.y,
               map.bounds.width * map.scale, map.bounds.height * map.scale,
               current_guide_color (*settings));
  cairo_destroy (cr);
}

void
darkroom::update_information ()
{
  if (info)
    info->cancel ();
  info.reset ();
  auto *label = GTK_WIDGET (information);
  gtk_widget_set_visible (information_line (), false);
  gtk_widget_set_visible (label, false);
  if (!host.preferences || !shown || images.requested ())
    return;
  const auto where = host.preferences->get (inspection::info_position);
  const auto pattern = host.preferences->get (inspection::info_pattern);
  if (where == 4 || pattern.empty ())
    return;
  gtk_widget_set_halign (label, where == 0   ? GTK_ALIGN_START
                                : where == 1 ? GTK_ALIGN_END
                                             : GTK_ALIGN_CENTER);
  gtk_widget_set_valign (label, where == 3 ? GTK_ALIGN_END : GTK_ALIGN_START);
  info = workers.submit (
      [pattern, path = store.file (),
       version = shown->edit->document.version ().id] (std::stop_token stop)
        {
          check_canceled (stop);
          auto db = catalog_store::read_only (path);
          const auto data
              = capture_variables (db, version, { .local_categories = true });
          return expand_variables (pattern, data, variable_context::text);
        },
      progress.remote ());
}

void
darkroom::configure_inspection ()
{
  if (modules)
    modules->refresh_guides ();
  const auto *prefs = host.preferences;
  const auto read = [prefs] (const auto &setting)
    { return prefs ? prefs->get (setting) : setting.initial; };
  using namespace inspection;
  update_information ();
  if (prefs)
    set_warnings (read (inspection::gamut)
                      ? std::optional (gamut_warning{ read (scheme),
                                                      float (read (lower)),
                                                      float (read (upper)) })
                      : std::nullopt,
                  read (sensor) ? std::optional (raw_warning{
                                      read (raw_mode), read (raw_scheme),
                                      float (read (inspection::threshold)) })
                                : std::nullopt);
  for (auto *s : { &primary, &second })
    if (s->canvas)
      {
        configure_canvas (s->canvas.get (),
                          { s == &primary ? read (inspection::margin) : 0,
                            read (inspection::border),
                            read (inspection::white),
                            read (inspection::cycle) });
        set_assessment (s->canvas.get (), s == &primary
                                              ? read (inspection::assess)
                                              : second_assessment);
      }
}
void
darkroom::configure_masks ()
{
  if (masks)
    masks->configure ();
}

void
darkroom::set_proof (std::optional<bound_target> target, bool paper,
                     const std::string &name)
{
  simulation = std::move (target);
  simulate_paper = proofing () && paper;
  proof_name = name;
  if (host.display_changed)
    host.display_changed ();
  request (primary);
  request (second);
}

void
darkroom::set_engine (std::shared_ptr<render_dispatch> engine)
{
  execution = std::move (engine);
  if (picker && picker->pending)
    {
      const auto pending = picker;
      clear_sample ();
      restore_sample_mode (*pending);
    }
  request (primary);
  request (second);
}

void
darkroom::set_monitor (bound_target preference,
                       display_profile_source secondary)
{
  if (host.output)
    present_on (primary, *host.output);
  else
    primary.display->prefer (preference);
  second.source = secondary;
  second.monitor = std::move (preference);
  if (second.display)
    second.display->prefer (second.monitor, secondary);
}

void
darkroom::present_on (screen &s, const display_output &output)
{
  const auto previous = std::exchange (s.output, output);
  if (&s == &primary && modules && previous.device != output.device)
    modules->display (output.device);
  if (s.view
      && (output.image != previous.image
          || output.compositor_managed != previous.compositor_managed))
    request (s);
}

void
darkroom::follow_display (screen &s)
{
  s.display = std::make_unique<window_display> (
      s.window.get (), s.monitor, [this, &s] (const display_output &)
        { present_on (s, s.display->output ()); }, s.source);
  present_on (s, s.display->output ());
}

void
darkroom::observe (std::vector<measurement_request> measurements,
                   bool secondary)
{
  auto &s = secondary ? second : primary;
  s.readings = std::move (measurements);
  if (s.view)
    request (s);
}

std::function<void ()>
darkroom::analyze (instance_id id, measurement_grid grid,
                   input_analysis reduce, analysis_receiver receive)
{
  const auto image = current ();
  const auto frame = image ? primary.view->accepted () : nullptr;
  const auto unavailable = [&] () -> std::function<void ()>
    {
      receive (nullptr);
      return {};
    };
  if (!frame || !primary.view->current (frame->id))
    return unavailable ();
  const auto &doc = image->document;
  const auto &snapshot = frame->request->closure.root;
  const auto draft = doc.editor.with_instance (id);
  if (!draft || snapshot != doc.editor.current ())
    return unavailable ();
  render_options options{};
  options.through = id;
  if (grid == measurement_grid::preview)
    {
      options.grid = frame->request->options.grid;
      options.unframed = frame->request->options.unframed;
    }
  else
    options.purpose = render_purpose::export_file;
  const auto &item = present (find_instance (**draft, id));
  const auto &spec = operation (item.params.name);
  if (spec.reframes ())
    options.unframed.insert (id);
  options.filters = frame->request->options.filters;
  options.variables = frame->request->options.variables;
  const auto input = primary.input;
  options.region
      = spec.formats ((*draft)->input.kind).reads == picture::mosaic
            ? pixel_rect (edit_projection (**draft, id,
                                           original_frame (*input), options)
                              .bounds)
            : photo_bounds (**draft, *input, options);
  auto request = capture_request (*draft, doc.resources, std::move (options));
  auto pending = workers.submit (
      [request, input, engine = execution,
       reduce = std::move (reduce)] (std::stop_token stop)
        { return engine->analyze (request, *input, reduce, stop); },
      progress.remote ());
  if (!pending)
    return unavailable ();
  auto task = std::make_shared<input_task> (
      frame->id, snapshot, id, grid, std::move (receive), std::move (pending));
  analyses.push_back (task);
  return [weak = std::weak_ptr (task)]
    {
      if (auto t = weak.lock (); t && t->pending)
        {
          t->receive = {};
          t->pending->cancel ();
        }
    };
}

void
darkroom::finish_analyses ()
{
  // publishing a palette can synchronously replace panels and start more jobs
  for (const auto &task : std::exchange (analyses, {}))
    {
      auto done = take_finished (task->pending);
      if (!done)
        {
          analyses.push_back (task);
          continue;
        }
      if (!task->receive)
        continue;
      const auto image = current ();
      std::optional<typed_settings> result;
      if (image && image->document.editor.id () == task->frame.session
          && image->document.editor.current () == task->snapshot
          && image->document.editor.control (task->instance)
          && (task->grid == measurement_grid::native
              || primary.view->current (task->frame))
          && done->status () != job_status::canceled)
        try
          {
            result = done->get ();
          }
        catch (const std::exception &error)
          {
            report (error.what ());
          }
      task->receive (result ? &*result : nullptr);
    }
}

void
darkroom::sample_target::cancel ()
{
  waiting = false;
  if (auto old = std::exchange (pending, {}))
    old->cancel ();
  if (auto cancel = std::exchange (cancel_input, {}))
    cancel ();
}

void
darkroom::clear_sample ()
{
  auto abandoned = std::exchange (picker, {});
  selection.reset ();
  if (abandoned)
    abandoned->cancel ();
  if (abandoned && abandoned->region ())
    sampling.reset ();
  if (abandoned && (abandoned->prepare || abandoned->reduce))
    {
      if (samples)
        samples->refresh ();
      if (abandoned->button)
        gtk_widget_unset_state_flags (abandoned->button.get (),
                                      GTK_STATE_FLAG_CHECKED);
      if (gtk_drop_down_get_selected (mode) != 1)
        sampling.reset ();
    }
  if (sampling)
    sampling->redraw ();
  if (abandoned && abandoned->receive)
    abandoned->receive (nullptr);
  if (abandoned && abandoned->reduced)
    abandoned->reduced (nullptr);
  if (abandoned && abandoned->canceled)
    abandoned->canceled ();
}

void
darkroom::take_canvas ()
{
  if (sampling && sampling->active ())
    return;
  std::function<void ()> double_click;
  if (picker && picker->region ())
    double_click = [this] { sampling->end (); };
  sampling = claim_canvas (
      primary.canvas.get (),
      { .drag = [this] (drag_phase phase, pointer_sample p,
                        const canvas_frame &frame)
          { return pick (phase, p, frame); },
        .secondary =
            [this] (pointer_sample p, const canvas_frame &frame)
          {
            if (!picker
                || picker->measurement.grid != measurement_grid::preview)
              return sampling->end ();
            const auto *saved
                = samples ? samples->at ({ p.x, p.y }, frame.map) : nullptr;
            if (saved)
              {
                selection = *saved;
                picker->extent = saved->start == saved->end
                                     ? sample_extent::point
                                     : sample_extent::area;
              }
            else if (picker->extent == sample_extent::area)
              selection = sample_box{};
            else
              return;
            sampling->redraw ();
            measure_sample (p.modifiers);
          },
        .overlay = [this] (GtkSnapshot *snapshot, const canvas_frame &frame)
          { draw_selection (snapshot, frame); },
        .key =
            [this] (tool_key key)
          {
            return key == tool_key::cancel && picker
                   && picker->extent == sample_extent::area
                   && (picker->region ()
                       || picker->measurement.grid
                              == measurement_grid::preview);
          },
        .ended =
            [this]
          {
            if (picker
                && (picker->region () || picker->prepare || picker->reduce))
              clear_sample ();
            else
              gtk_drop_down_set_selected (mode, 0);
          },
        .double_click = std::move (double_click) });
  sampling->set_cursor ("crosshair");
}

void
darkroom::draw_selection (GtkSnapshot *snapshot, const canvas_frame &frame)
{
  if (!selection || !picker || picker->button)
    return;
  if (picker->region ()
      && (picker->waiting || selection->start == selection->end))
    return;
  const auto area = GRAPHENE_RECT_INIT (
      0, 0, float (gtk_widget_get_width (primary.canvas.get ())),
      float (gtk_widget_get_height (primary.canvas.get ())));
  auto *cr = gtk_snapshot_append_cairo (snapshot, &area);
  if (picker->region ())
    {
      const auto &map = frame.map;
      const auto a
          = map.forward (selection->position (selection->start, map.bounds));
      const auto b
          = map.forward (selection->position (selection->end, map.bounds));
      cairo_set_line_width (cr, 1);
      cairo_set_source_rgb (cr, .2, .2, .2);
      cairo_rectangle (cr, a.x, a.y, b.x - a.x, b.y - a.y);
      cairo_stroke (cr);
      cairo_set_source_rgb (cr, .8, .8, .8);
      cairo_rectangle (cr, a.x + 2, a.y + 1, b.x - a.x - 3, b.y - a.y - 2);
      cairo_stroke (cr);
    }
  else
    draw_sample (cr, frame.map, *selection,
                 picker->extent == sample_extent::area, true);
  cairo_destroy (cr);
}

namespace
{
struct remembered_pick
{
  sample_box area;
  sample_box point{ { .5, .5 }, { .5, .5 } };
  sample_box &
  get (sample_extent extent)
  {
    return extent == sample_extent::area ? area : point;
  }
};
}

void
darkroom::arm (picker_control control, prepare_sample prepare,
               std::function<input_analysis (pixel_rect)> reduce,
               analysis_receiver receive)
{
  auto *button = control.button;
  if (picker && picker->button.get () == button
      && (picker->extent == control.extent
          || control.grid == measurement_grid::preview))
    return clear_sample ();
  clear_sample ();
  take_canvas ();
  measurement_request request{ .kind = measurement_kind::picker,
                               .space = control.space,
                               .region = {},
                               .through = control.id,
                               .before = true,
                               .denoise = control.denoise,
                               .grid = control.grid };
  picker = std::make_shared<sample_target> (
      sample_target{ request, control.extent, {}, {} });
  auto *saved = gtk::attached<remembered_pick> (button);
  if (!saved)
    saved = &gtk::attach<remembered_pick> (button);
  selection = saved->get (control.extent);
  picker->button = button;
  picker->prepare = std::move (prepare);
  picker->reduce = std::move (reduce);
  picker->reduced = std::move (receive);
  picker->paired = control.paired;
  picker->canceled = std::move (control.canceled);
  picker->unmap = gtk::connect (button, "unmap", [this] { clear_sample (); });
  gtk_widget_set_state_flags (button, GTK_STATE_FLAG_CHECKED, false);
  color_picker ();
  sampling->redraw ();
  measure_sample ();
}

void
darkroom::measure_sample (GdkModifierType modifiers)
{
  const auto current = picker;
  if (current->button && !current->waiting)
    samples->refresh ();
  current->cancel ();
  current->modifiers = modifiers;
  const auto frame = primary.view->accepted ();
  const auto &doc = shown->edit->document;
  current->waiting = !frame || !primary.view->current (frame->id)
                     || frame->request->closure.root != doc.editor.current ();
  if (current->waiting)
    return;
  const auto input = primary.input;
  auto measurement = current->measurement;
  const auto id = present (measurement.through);
  auto draft = doc.editor.with_instance (id);
  if (!draft)
    return clear_sample ();
  const bool preview = measurement.grid == measurement_grid::preview;
  if (preview)
    current->preview = frame->id;
  if (current->extent != sample_extent::whole)
    {
      // normalized image edges refer to the full photograph. rounding a
      // preview grid outward must not enlarge the selected region
      auto geometry = frame->request->options;
      if (!preview)
        geometry.grid = {};
      edit_projection projection (**draft, id, original_frame (*input),
                                  geometry);
      if (geometry.grid != sample_grid{})
        {
          const grid_map grid (projection.bounds, 1, geometry.grid);
          transform<space::input, space::input> native{
            projection.bounds,
            [grid] (auto p) { return tag<space::input> (grid.reverse (p)); },
            [grid] (auto p) { return tag<space::input> (grid.forward (p)); }
          };
          projection.map = std::move (native) | std::move (projection.map);
          projection.bounds = tag<space::input> (grid.bounds ());
        }
      const auto region
          = selection->region (projection.map, projection.bounds);
      if (current->region ())
        selection.reset ();
      if (!region
          || (measurement.kind == measurement_kind::range
              && (region->width <= 1 || region->height <= 1)))
        return;
      measurement.region = *region;
      if (current->button)
        gtk::attached<remembered_pick> (current->button.get ())
            ->get (current->extent) = *selection;
    }
  if (current->reduce)
    {
      current->cancel_input
          = analyze (id, measurement_grid::preview,
                     current->reduce (measurement.region), current->reduced);
      return;
    }
  // enabling an input transfer can move the camera profile past the picker
  if (measurement.space == measurement_space::input_rgb
      && !present (find_instance (**draft, id)).enabled)
    {
      auto active = **draft;
      std::ranges::find (active.stack, id, &instance::id)->enabled = true;
      draft = validate_order (std::move (active));
      if (!draft)
        return clear_sample ();
    }
  const auto &root = *draft;
  // an edit uses native samples, without preview marks, even if proof or zoom
  // changes
  render_options options{};
  if (preview)
    options.grid = frame->request->options.grid;
  else
    options.purpose = render_purpose::export_file;
  options.filters = frame->request->options.filters;
  options.variables = frame->request->options.variables;
  options.through = id;
  const auto bounds = photo_bounds (*root, *input, options);
  // only observations are retained, the requested output need not span the
  // image
  options.region = { bounds.x, bounds.y, 1, 1 };
  options.measurements.push_back (measurement);
  if (current->paired)
    {
      measurement.before = false;
      options.measurements.push_back (measurement);
    }
  auto request = capture_request (root, doc.resources, std::move (options));
  if (current->prepare)
    current->deliver = current->prepare ();
  current->pending = workers.submit (
      [request, input, engine = execution] (std::stop_token stop)
        { return engine->render (request, *input, stop).observations; },
      progress.remote ());
  if (!current->pending)
    clear_sample ();
}

void
darkroom::finish_sample ()
{
  auto target = picker;
  auto done = take_finished (target->pending);
  if (!done)
    return;
  if (target->preview && !primary.view->current (*target->preview))
    return clear_sample ();
  std::vector<observation> readings;
  try
    {
      readings = done->get ();
    }
  catch (const std::exception &error)
    {
      clear_sample ();
      return report (error.what ());
    }
  if (target->region ())
    return target->receive (&readings.front ());
  if (target->receive)
    {
      auto receive = std::move (target->receive);
      clear_sample ();
      restore_sample_mode (*target);
      receive (&readings.front ());
      return;
    }
  if (!target->button)
    return clear_sample ();
  const auto deliver = std::exchange (target->deliver, {});
  picked_colors value{ .input
                       = std::get<picker_values> (readings.front ().values),
                       .modifiers = target->modifiers };
  if (target->paired)
    value.output = std::get<picker_values> (readings.back ().values);
  // the receiver may synchronously publish its edit or unbind the entire panel
  picker.reset ();
  const auto owner = sampling;
  deliver (value);
  if (!picker && sampling == owner && owner->active () && target->button
      && gtk_widget_get_mapped (target->button.get ()))
    {
      selection = gtk::attached<remembered_pick> (target->button.get ())
                      ->get (target->extent);
      picker = std::move (target);
    }
  else if (samples)
    samples->refresh ();
}

std::function<void ()>
darkroom::start_sample (measurement_request measurement, sample_extent extent,
                        observation_receiver receive, bool restore_mode)
{
  pre (measurement.before && measurement.through);
  pre (extent != sample_extent::whole
       || measurement.kind == measurement_kind::range);
  const auto previous = gtk_drop_down_get_selected (mode);
  const auto target = std::make_shared<sample_target> (
      sample_target{ measurement, extent, std::move (receive), {} });
  if (restore_mode && (!target->region () || previous == 1))
    target->return_mode
        = picker ? picker->return_mode.value_or (previous) : previous;
  clear_sample ();
  // range selection leaves the scopes in place and has its own double click
  if (target->region ())
    sampling.reset ();
  else if (extent != sample_extent::whole)
    gtk_drop_down_set_selected (mode, 1);
  picker = target;
  if (extent == sample_extent::whole)
    measure_sample ();
  else
    {
      take_canvas ();
      if (!target->region ())
        gtk_label_set_text (sample,
                            extent == sample_extent::area
                                ? _ ("drag on the image to sample an area")
                                : _ ("click the image to pick a color"));
    }
  return [this, weak = std::weak_ptr (target)]
    {
      if (const auto requested = weak.lock ();
          requested && picker == requested)
        {
          clear_sample ();
          restore_sample_mode (*requested);
        }
    };
}

void
darkroom::restore_sample_mode (const sample_target &target)
{
  if (const auto previous = target.return_mode)
    {
      if (gtk_drop_down_get_selected (mode) == *previous)
        select_scope ();
      else
        gtk_drop_down_set_selected (mode, *previous);
    }
}

void
darkroom::select_scope ()
{
  clear_sample ();
  const auto selected = gtk_drop_down_get_selected (mode);
  gtk_widget_set_visible (scope, selected >= 2);
  gtk_widget_set_visible (GTK_WIDGET (mode), selected < 2);
  gtk_widget_set_visible (GTK_WIDGET (sample), selected == 1);
  gtk_label_set_text (sample,
                      selected == 1 ? _ ("click the image to sample") : "");
  gtk_widget_set_visible (apply_sample, false);
  if (!shown || images.requested ())
    return;
  if (selected == 1)
    take_canvas ();
  else
    sampling.reset ();
  if (selected >= 2 && host.preferences)
    host.preferences->set (inspection::mode, int (selected));
  observe ({});
}

bool
darkroom::pick (drag_phase phase, pointer_sample p, const canvas_frame &frame)
{
  if (phase == drag_phase::cancel
      || frame.image->request->closure.root
             != shown->edit->document.editor.current ())
    {
      if (picker && picker->region ())
        {
          selection.reset ();
          if (sampling)
            sampling->redraw ();
          return true;
        }
      // a native picker can stay armed while its own edit replaces the frame
      if (phase != drag_phase::cancel && picker && picker->prepare
          && picker->measurement.grid == measurement_grid::native)
        return false;
      if (selection)
        clear_sample ();
      return false;
    }
  if (picker && picker->switching)
    {
      if (phase == drag_phase::end)
        picker->switching = false;
      return true;
    }
  const auto r = frame.map.bounds;
  auto point = frame.map.fraction ({ p.x, p.y });
  const bool area = picker && picker->extent == sample_extent::area;
  const bool preview
      = picker && picker->measurement.grid == measurement_grid::preview;
  if (phase == drag_phase::begin)
    {
      if (!preview
          && (point.x < 0 || point.y < 0 || point.x >= 1 || point.y >= 1))
        return false;
      if (picker)
        picker->cancel ();
      // edit pickers own the modifiers at release
      if (preview && picker->button && p.modifiers == GDK_CONTROL_MASK)
        {
          picker->switching = true;
          picker->extent = picker->extent == sample_extent::point
                               ? sample_extent::area
                               : sample_extent::point;
          selection = gtk::attached<remembered_pick> (picker->button.get ())
                          ->get (picker->extent);
          sampling->redraw ();
          measure_sample ();
          return true;
        }
      if (area)
        {
          // extend preview areas by one processed pixel. native edit
          // regions retain the exact half-open interval
          const double margin
              = preview ? frame.map.grid.scale * frame.map.scale : 0.;
          picker->drag.emplace (selection && !picker->region () ? &*selection
                                                                : nullptr,
                                point, frame.map.extent (), margin);
        }
    }
  else if (!selection)
    return false;
  if (!preview && !area)
    {
      point.x = std::clamp (point.x, 0., 1. - .5 / r.width);
      point.y = std::clamp (point.y, 0., 1. - .5 / r.height);
    }
  selection = area ? picker->drag->box (point) : sample_box::point (point);
  sampling->redraw ();
  if (preview && !area)
    {
      if (phase != drag_phase::end)
        measure_sample (p.modifiers);
      return true;
    }
  if (phase != drag_phase::end)
    {
      if (picker && picker->button)
        samples->refresh ();
      return true;
    }
  if (picker)
    {
      measure_sample (p.modifiers);
      return true;
    }
  const auto &stack = frame.image->request->closure.root->stack;
  std::optional<instance_id> through;
  if (!stack.empty () && stack.back ().params.is<exposure_settings> ())
    through = stack.back ().id;
  const pixel_rect region{ r.x + int (point.x * r.width),
                           r.y + int (point.y * r.height), 1, 1 };
  selection.reset ();
  observe ({ { measurement_kind::picker, measurement_space::working, region,
               through } });
  return true;
}

static std::string
_screen_status (const render_frame &frame, const std::string &proof)
{
  std::string caption;
  const auto line = [&] (const char *text)
    {
      if (!caption.empty ())
        caption += '\n';
      caption += text;
    };
  if (frame.display->proof)
    {
      g_autofree char *text
          = g_strdup_printf (_ ("proof: %s"), proof.c_str ());
      line (proof.empty () ? _ ("soft proof") : text);
    }
  if (const auto peak = frame.limited_peak ())
    {
      g_autofree char *text
          = g_strdup_printf (_ ("display limited to %.0f of %.0f nits"),
                             frame.display->monitor.settings.peak, *peak);
      line (text);
    }
  if (frame.exceeds_display_gamut)
    line (_ ("display gamut exceeded"));
  return caption;
}

void
darkroom::refresh_readings ()
{
  graphs->refresh ();
  if (comparison)
    comparison->refresh ();
  if (samples)
    samples->refresh ();
  const auto result = primary.view->accepted ();
  auto &caption = *gtk::attached<std::string> (screen_label);
  caption = _screen_status (*result->frame, proof_name);
  if (!caption.empty ())
    {
      gtk_accessible_update_property (GTK_ACCESSIBLE (screen_label),
                                      GTK_ACCESSIBLE_PROPERTY_LABEL,
                                      caption.c_str (), -1);
      gtk_widget_queue_draw (screen_label);
    }
  gtk_widget_set_visible (screen_label, !caption.empty ());
  const auto photo = current ();
  if (!photo || !primary.view->current (result->id)
      || photo->document.editor.current () != result->request->closure.root)
    return;
  const auto &readings = result->frame->readings;
  const auto &editor = photo->document.editor;
  const auto &options = result->request->options;
  if (!options.view && !options.through && !options.channel
      && !options.show_mask && !options.suppress_mask
      && options.unframed.empty () && !options.uncropped && images.untouched ()
      && shown->source ().facts.mosaic ())
    for (const auto &item : editor.current ()->stack)
      if (item.params.is<ops::highlights_settings> ())
        {
          const auto it = readings.find (item.id);
          if (it != readings.end () && !it->second.as<bool> ())
            {
              photo->actions.send (editor.id (),
                                   set_enabled{ item.id, false });
              return;
            }
        }
  if (modules)
    modules->publish (readings, result.get ());
  if (picker && picker->waiting)
    measure_sample (picker->modifiers);
  if (result->frame->observations.empty ())
    return;
  const auto &reading = result->frame->observations.front ();
  const auto *pick = std::get_if<picker_values> (&reading.values);
  if (pick)
    {
      const bool lab = reading.format.model == color_model::lab;
      auto *label = g_strdup_printf (
          lab ? "L* %.4f   a* %.4f   b* %.4f" : "R %.4f   G %.4f   B %.4f",
          pick->mean[0], pick->mean[1], pick->mean[2]);
      gtk_label_set_text (sample, label);
      g_free (label);
    }
  if (!pick)
    return;
  suggestion = exposure_suggestion::from (
      *primary.view, 0, camera_exposure (shown->source ().facts));
  gtk_widget_set_visible (apply_sample, suggestion.has_value ());
}

static bool
_diagnostic (const render_options &options)
{
  return options.view && (options.show_mask || options.view->monitor_codes);
}

void
darkroom::navigation_mapped (std::function<void ()> refresh)
{
  const bool changed = bool (navigation) != bool (refresh);
  navigation = std::move (refresh);
  if (!changed || !current () || !primary.canvas
      || gtk_widget_get_mapped (scope) || (samples && samples->wanted ())
      || !gtk_widget_get_mapped (primary.canvas.get ()))
    return;
  render_options options{};
  adjust_view (primary.canvas.get (), options);
  if (_diagnostic (options))
    request (primary);
}

std::shared_ptr<const render_frame>
darkroom::panel_frame () const
{
  const auto frame = primary.view ? primary.view->accepted () : nullptr;
  if (!frame || !primary.view->current (frame->id))
    return {};
  if (!_diagnostic (frame->request->options))
    return frame->frame;
  if (!shown || shown->preview_for != frame->id)
    return {};
  const auto photo = shown->preview.accepted ();
  return photo && shown->preview.current (photo->id) ? photo->frame : nullptr;
}

void
darkroom::request (screen &s)
{
  const bool pinned = &s == &second && pin.has_value ();
  if (!shown || (!pinned && images.requested ()) || !s.window
      || !gtk_widget_get_visible (GTK_WIDGET (s.window.get ())))
    return;
  s.retire ();
  try
    {
      const auto &doc = shown->edit->document;
      const auto root
          = s.reference ? s.reference->root : doc.editor.current ();
      if (&s == &primary)
        {
          shown->preview.hide ();
          if (shown->reusable
              && (shown->reusable->request->closure.root != root
                  || shown->presented_by.lock () != execution))
            shown->reusable.reset ();
          if (picker && picker->preview)
            clear_sample ();
          if (samples)
            samples->retire ();
          suggestion.reset ();
          gtk_widget_set_visible (apply_sample, false);
          if (modules)
            modules->publish ({});
        }
      decode_missing ();
      // until then the last picture stays
      auto original = pinned ? s.input : shown->originals.find (*root);
      render_options tool{};
      tool.display = s.output.targets (simulation, simulate_paper);
      if (&s == &primary)
        {
          adjust_view (s.canvas.get (), tool);
          if (proofing () || s.reference)
            tool.suppress_mask.reset ();
        }
      const auto frozen = s.reference ? s.reference->variables : nullptr;
      const bool variables = !frozen && uses_variables (*root, tool.channel);
      if (variables && !shown->variables && !shown->loading_variables)
        {
          shown->loading_variables = workers.submit (
              [path = store.file (),
               id = doc.version ().id] (std::stop_token stop)
                {
                  check_canceled (stop);
                  auto db = catalog_store::read_only (path);
                  return std::make_shared<const output_variables> (
                      capture_output_variables (db, id));
                },
              progress.remote ());
          if (!shown->loading_variables)
            throw std::runtime_error (_ ("image queue closed"));
        }
      s.waiting = !original || (variables && !shown->variables);
      if (s.waiting)
        {
          s.view->supersede ();
          return;
        }
      s.input = std::move (original);
      std::erase_if (s.readings,
                     [&] (const auto &reading)
                       {
                         return reading.through
                                && std::ranges::find (root->stack,
                                                      *reading.through,
                                                      &instance::id)
                                       == root->stack.end ();
                       });
      const auto capture = [&] (render_options options, bool canvas)
        {
          if (host.preferences)
            options.filters = preferred_filters (*host.preferences);
          if (&s == &primary)
            {
              options.scope = gtk_widget_get_mapped (scope)
                              || (samples && samples->wanted ());
              options.gamut = gamut;
              options.raw = raw;
              const auto focused
                  = modules ? modules->focused () : std::nullopt;
              for (const auto &item : root->stack)
                {
                  const auto domain = operation (item.params.name).reading;
                  if (item.enabled && domain != reading_domain::none
                      && (domain != reading_domain::focused_input
                          || item.id == focused)
                      && (domain == reading_domain::summary || !modules
                          || !modules->control (item.id)
                          || modules->expanded (item.id)))
                    options.readings.insert (item.id);
                  if (item.id == options.through)
                    break;
                }
            }
          // derive the grid from the original extent, independent of rounding
          // in the last preview
          const auto native = photo_bounds (*root, *s.input, options);
          options.grid = canvas_grid (s.canvas.get (), native);
          if (canvas)
            {
              s.native = native;
              s.grid = options.grid;
            }
          options.region = options.grid.scale == 1
                               ? native
                               : photo_bounds (*root, *s.input, options);
          options.variables = frozen;
          if (variables)
            {
              auto v = *shown->variables;
              v.crop = { native.width, native.height };
              options.variables
                  = std::make_shared<const output_variables> (std::move (v));
            }
          options.measurements = s.readings;
          for (auto &reading : options.measurements)
            if (reading.kind == measurement_kind::histogram
                || reading.kind == measurement_kind::waveform)
              reading.region = options.region;
          return capture_request (root, pinned ? *pin : doc.resources,
                                  std::move (options));
        };
      auto main = capture (std::move (tool), true);
      const auto id = s.view->request (main);
      if (&s == &primary && s.view->busy () && _diagnostic (main->options)
          && (navigation || main->options.scope))
        {
          // a tool can omit later stages and their resources
          const auto last = s.view->accepted ();
          if (last && !last->request->options.view
              && last->request->closure.root == root
              && shown->presented_by.lock () == execution)
            shown->reusable = last;
          try
            {
              render_options photo{};
              photo.display = main->options.display;
              shown->preview_for = id;
              shown->preview.show ();
              shown->preview.request (capture (std::move (photo), false));
            }
          catch (const std::exception &error)
            {
              shown->retire_preview ();
              report (error.what ());
            }
        }
      progress ();
    }
  catch (const std::exception &error)
    {
      s.view->hide ();
      s.view->show ();
      rendering_failed (s, error.what ());
    }
}

void
darkroom::rendering_failed (screen &s, const std::string &reason)
{
  if (&s == &primary && shown)
    shown->retire_preview ();
  if (&s == &primary && picker && picker->waiting)
    clear_sample ();
  if (&s == &primary && shown && !shown->presented)
    {
      unbind_canvas (s.canvas.get ());
      show_loading ({});
    }
  report (reason);
}

void
darkroom::decode_missing ()
{
  if (!shown || images.requested ())
    return;
  std::vector<edit_session::snapshot> roots;
  const auto &doc = shown->edit->document;
  for (const auto *s : { &primary, &second })
    if ((s == &primary || !pin) && s->window
        && gtk_widget_get_visible (GTK_WIDGET (s->window.get ())))
      roots.push_back (s->reference ? s->reference->root
                                    : doc.editor.current ());
  shown->originals.want (roots, doc.resources, workers, progress.remote ());
}

bool
darkroom::busy () const
{
  return (comparison && comparison->busy ()) || (samples && samples->busy ())
         || primary.rescale || second.rescale || info || !analyses.empty ()
         || (picker && (picker->pending || picker->waiting)) || panel_request
         || images.requested () || images.saving () || depart
         || (modules && modules->loading_recipe ())
         || (masks && masks->busy ())
         || (shown
             && (shown->originals.busy () || shown->loading_variables
                 || shown->preview.busy ()))
         || primary.peaking || second.peaking
         || (primary.view && primary.view->busy ())
         || (second.view && second.view->busy ());
}

void
darkroom::load_failed (const std::string &reason)
{
  show_loading (reason);
  if (++attempts == 1)
    report (reason);
  if (host.unavailable && attempts <= 8)
    retry = gtk::after (1000, progress.remote ());
  else
    {
      images.cancel ();
      if (host.unavailable)
        {
          auto leave = host.unavailable;
          return leave ();
        }
      restore ();
    }
}

static render_view::frame_ptr
_reuse_photo (const view_frame &last, const render_request &request,
              const decoded_image &input)
{
  const auto &before = last.request;
  // display keys identify pixels, but observations belong to their request
  if (before->closure.root != request.closure.root || before->options.view
      || before->options.through != request.options.through
      || before->options.unframed != request.options.unframed
      || before->options.measurements != request.options.measurements
      || make_cache_key (*before, input, cache_stage::display)
             != make_cache_key (request, input, cache_stage::display))
    return {};
  return last.frame;
}

void
darkroom::poll ()
{
  if (!primary.window)
    return;
  try
    {
      const auto previous
          = shown ? std::optional (shown->edit->document.version ().id)
                  : std::nullopt;
      if (const auto outcome = images.poll_save ())
        {
          if (*outcome == save_outcome::repeated)
            throw std::runtime_error (_ ("new edits remain unsaved"));
          settled (
              *outcome == save_outcome::removed
                  ? std::nullopt
                  : std::optional (images.current ()->document.version ()));
          save_failed ({});
          if (*outcome == save_outcome::removed)
            report (_ (
                "this version was removed - its last changes are not kept"));
          if (*outcome == save_outcome::branched)
            {
              report (_ ("the edit changed elsewhere - this one is kept as a "
                         "new version"));
              if (!images.requested () && host.changed)
                host.changed (previous);
            }
          if (!images.durable ())
            begin_save ();
        }
    }
  catch (const std::exception &error)
    {
      settled ({}, std::current_exception ());
      save_failed (error.what ());
      if (const auto failed = images.requested ())
        {
          images.cancel ();
          restore (failed);
        }
      if (depart)
        {
          deciding = true;
          save_timer = {};
          return std::exchange (depart, {}) (failure);
        }
      plan_save ();
    }
  if (depart && !images.saving ())
    return leave (std::move (depart));
  if (modules && !images.saving () && !images.requested ())
    modules->resume_presets ();
  if (images.requested () && host.sync_focus)
    host.sync_focus ();
  if (images.requested ())
    {
      if (retry)
        return;
      std::optional<decoded_image> source;
      try
        {
          source = images.poll_open ();
        }
      catch (const unavailable_original &)
        {
          g_autofree char *text = g_strdup_printf (
              _ ("file `%s' is not available, switching to lighttable now.\n\n"
                 "if stored on an external drive, ensure that the drive is "
                 "connected and files\n"
                 "can be accessed in the same locations as when you imported "
                 "this image"),
              filename.c_str ());
          return load_failed (text);
        }
      catch (const std::exception &error)
        {
          g_autofree char *text = g_strdup_printf (
              _ ("darktable could not load `%s', switching to lighttable now"),
              filename.c_str ());
          return load_failed (std::string (text) + "\n" + error.what ());
        }
      if (!source)
        return;
      report ({});
      primary.view.reset ();
      if (!pin)
        second.view.reset ();
      if (host.modules.layouts)
        host.modules.layouts->auto_apply (source->metadata);
      shown = std::make_shared<photograph> (images.current (),
                                            std::move (*source));
      restore ();
    }

  if (auto done = take_finished (info))
    {
      try
        {
          const auto text = done->get ();
          auto *label = host.preferences->get (inspection::info_position) == 3
                                && gtk_widget_get_parent (information_line ())
                            ? footer.get ()
                            : information;
          gtk_label_set_text (label, text.c_str ());
          gtk_widget_set_visible (GTK_WIDGET (label), !text.empty ());
        }
      catch (const std::exception &e)
        {
          report (e.what ());
        }
    }
  if (!analyses.empty ())
    finish_analyses ();
  if (picker && picker->pending)
    finish_sample ();
  bool arrived = false;
  try
    {
      arrived = shown && shown->originals.poll ();
    }
  catch (const std::exception &error)
    {
      // the picture stays that of the last colors that could be read
      report (error.what ());
      arrived = true;
    }
  if (shown)
    if (auto ready = take_finished (shown->loading_variables))
      {
        try
          {
            shown->variables = ready->get ();
            arrived = true;
          }
        catch (const std::exception &error)
          {
            for (auto *s : { &primary, &second })
              if (s->waiting)
                rendering_failed (*s, error.what ());
            return;
          }
      }
  if (arrived)
    decode_missing ();
  for (auto *s : { &primary, &second })
    if (arrived && s->waiting)
      request (*s);

  for (auto *s : { &primary, &second })
    if (auto result = take_finished (s->peaking))
      {
        try
          {
            auto display = *s->texture;
            (display.monitor_codes ? *display.monitor_codes : display.pixels)
                = result->get ();
            s->texture
                = std::make_shared<const render_frame> (std::move (display));
            set_display_texture (s->canvas.get (), s->texture);
          }
        catch (const std::exception &error)
          {
            report (error.what ());
          }
      }
  const auto render = [this] (screen &s)
    {
      const bool primary_output = &s == &primary;
      std::weak_ptr<const view_frame> previous;
      if (primary_output)
        previous = shown->reusable;
      return [input = s.input, engine = execution, previous,
              primary_output] (request_ptr request, std::stop_token stop)
        {
          if (!request->options.view)
            if (auto last = previous.lock ())
              if (auto photo = _reuse_photo (*last, *request, *input))
                return photo;
          const auto image = engine->render (request, *input, stop);
          check_canceled (stop);
          auto frame = make_frame (*request, image, input.get (), stop,
                                   primary_output);
          if (primary_output)
            frame.projection = prepare_projection (
                *request, *input, [&] (std::size_t bytes)
                  { return engine->reserve (bytes, stop); });
          return std::make_shared<const render_frame> (std::move (frame));
        };
    };
  for (auto *s : { &primary, &second })
    if (s->view && s->view->busy ())
      {
        try
          {
            if (s->view->poll (workers, render (*s), progress.remote ()))
              {
                if (s == &primary)
                  {
                    shown->presented_by = execution;
                    if (!shown->preview.busy ())
                      shown->reusable.reset ();
                  }
                present_canvas (s->canvas.get ());
                update_texture (*s);
                if (s == &primary)
                  {
                    show_loading ({});
                    if (!shown->presented)
                      {
                        shown->presented = true;
                        bind_panels ();
                        if (host.changed)
                          host.changed ({});
                      }
                    refresh_readings ();
                  }
              }
          }
        catch (const std::exception &error)
          {
            rendering_failed (*s, error.what ());
          }
      }
  // let the indicator reach the screen before dispatching the full photo
  if (shown && shown->preview.busy () && !primary.view->busy ())
    {
      if (!primary.view->current (shown->preview_for))
        return shown->retire_preview ();
      try
        {
          if (shown->preview.poll (workers, render (primary),
                                   progress.remote ()))
            {
              shown->reusable = shown->preview.accepted ();
              if (navigation)
                navigation ();
              graphs->refresh ();
              if (samples)
                samples->refresh ();
            }
        }
      catch (const std::exception &error)
        {
          shown->retire_preview ();
          report (error.what ());
        }
    }
}

GtkWindow *
darkroom::window (bool secondary) const
{
  return (secondary ? second : primary).window.get ();
}
std::optional<pixel_rect>
darkroom::processed_bounds (version_id id) const
{
  const auto active = current ();
  if (!active || active->document.version ().id != id)
    return {};
  return photo_bounds (*active->document.editor.current (), shown->source ());
}

GtkWidget *
darkroom::canvas (bool secondary) const
{
  return (secondary ? second : primary).canvas.get ();
}
std::shared_ptr<render_view>
darkroom::view (bool secondary) const
{
  return (secondary ? second : primary).view;
}

GtkWidget *
darkroom::exposure_slider (instance_id target) const
{
  if (!modules)
    return nullptr;
  const auto &stack = current ()->document.editor.current ()->stack;
  const auto item = std::ranges::find (stack, target, &instance::id);
  return item != stack.end () && item->params.is<exposure_settings> ()
             ? modules->control (target)
             : nullptr;
}
}
