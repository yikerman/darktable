/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ui/views/darkroom.hpp"
#include "codecs/input.h"
#include "runtime/photo.h"
#include "ui/dtgtk/paint.hpp"
#include "ui/gui/workspace.hpp"
#include "ui/masks/editor.hpp"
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

static GtkBox *
_column ()
{
  auto *box = gtk_box_new (GTK_ORIENTATION_VERTICAL, 4);
  g_object_ref_sink (box);
  return GTK_BOX (box);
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
      images (events), owned (false),
      primary{ host.window, nullptr, {}, _profile (DT_COLORSPACE_LIN_REC709) },
      proof{
        nullptr, nullptr, {}, primary.monitor, _profile (DT_COLORSPACE_SRGB)
      },
      center (_column ()), controls (_column ()),
      pages{ _column (), _column (), _column (), _column () }
{
  g_object_add_weak_pointer (G_OBJECT (primary.window),
                             reinterpret_cast<gpointer *> (&primary.window));
  follow_display (primary);
  definitions.assign (editor_panels ().begin (), editor_panels ().end ());
  const char *items[]{ _ ("scopes off"), _ ("color picker"), _ ("histogram"),
                       _ ("waveform"), nullptr };
  mode = GTK_DROP_DOWN (gtk_drop_down_new_from_strings (items));
  gtk_accessible_update_property (
      GTK_ACCESSIBLE (mode), GTK_ACCESSIBLE_PROPERTY_LABEL, _ ("scopes"), -1);
  gtk_box_append (controls, GTK_WIDGET (mode));
  g_signal_connect (
      mode, "notify::selected",
      G_CALLBACK (+[] (GtkDropDown *, GParamSpec *, darkroom *room)
                    { room->select_scope (); }),
      this);
  sample = GTK_LABEL (gtk_label_new (nullptr));
  gtk_box_append (controls, GTK_WIDGET (sample));
  apply_sample = gtk_button_new_with_label (_ ("set exposure to middle gray"));
  gtk_widget_set_visible (apply_sample, false);
  gtk_box_append (controls, apply_sample);
  g_signal_connect (apply_sample, "clicked",
                    G_CALLBACK (+[] (GtkButton *, darkroom *room)
                                  {
                                    auto action
                                        = std::exchange (room->suggestion, {});
                                    if (action && room->current ())
                                      action->accept (*room->primary.view,
                                                      *room->current ());
                                  }),
                    this);
  scope = drawing_area (
      _ ("RGB scope"), 140, 104,
      [this] (const paint_context &ctx)
        {
          if (!primary.view)
            return;
          const auto result = primary.view->accepted ();
          if (!result || result->frame->observations.empty ())
            return;
          const auto *counts = std::get_if<scope_counts> (
              &result->frame->observations.front ().values);
          if (!counts)
            return;
          const auto maximum = *std::ranges::max_element (counts->values ());
          if (!maximum)
            return;
          cairo_set_line_width (ctx.cr, 1);
          for (int c = 0; c < 3; ++c)
            {
              cairo_set_source_rgba (ctx.cr, c == 0, c == 1, c == 2, .85);
              for (int x = 0; x < counts->columns; ++x)
                for (int bin = 0; bin < counts->bins; ++bin)
                  {
                    const double n = counts->at (c, bin, x);
                    if (counts->columns == 1)
                      cairo_line_to (ctx.cr, bin * (ctx.width - 1.) / 255.,
                                     (ctx.height - 1.) * (1 - n / maximum));
                    else if (n)
                      cairo_rectangle (
                          ctx.cr, x * double (ctx.width) / counts->columns,
                          (255 - bin) * (ctx.height - 1.) / 255., 1, 1);
                  }
              if (counts->columns == 1)
                cairo_stroke (ctx.cr);
              else
                cairo_fill (ctx.cr);
            }
        });
  gtk_widget_set_visible (scope, false);
  gtk_box_append (controls, scope);
  auto *adder = gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 3);
  auto *names = gtk_string_list_new (nullptr);
  for (const auto *spec : operations ())
    gtk_string_list_append (names, _ (spec->label));
  auto *choices
      = GTK_DROP_DOWN (gtk_drop_down_new (G_LIST_MODEL (names), nullptr));
  gtk_accessible_update_property (GTK_ACCESSIBLE (choices),
                                  GTK_ACCESSIBLE_PROPERTY_LABEL,
                                  _ ("operation"), -1);
  gtk_drop_down_set_enable_search (choices, true);
  gtk_widget_set_hexpand (GTK_WIDGET (choices), true);
  gtk_box_append (GTK_BOX (adder), GTK_WIDGET (choices));
  auto *add = gtk_button_new_with_label (_ ("add"));
  g_object_set_data (G_OBJECT (add), "dt-operations", choices);
  g_signal_connect (
      add, "clicked",
      G_CALLBACK (+[] (GtkButton *button, darkroom *room)
                    {
                      auto *choices = GTK_DROP_DOWN (g_object_get_data (
                          G_OBJECT (button), "dt-operations"));
                      const auto i = gtk_drop_down_get_selected (choices);
                      if (i < operations ().size ()
                          && !room->add_operation (operations ()[i]->name))
                        room->report (
                            _ ("operation unavailable at this stage"));
                    }),
      this);
  gtk_box_append (GTK_BOX (adder), add);
  gtk_box_append (pages[unsigned (panel_page::modules)], adder);
  listener = events.subscribe (
      [this] (const edit_event &event)
        {
          const auto *change = std::get_if<live_edit> (&event);
          if (!change || !primary.window || !current ()
              || change->session != current ()->document.editor.id ())
            return;
          for (const auto &item : change->root->stack)
            last_id = std::max (last_id, item.id.value);
          clear_sample ();
          request (primary);
          if (!proof.reference)
            request (proof);
          // the end of a gesture has no event of its own
          if (current ()->document.editor.dragging ()
              || current ()->document.unsaved ())
            plan_save ();
        });
}

void
darkroom::arrange ()
{
  auto shell = show_workspace (primary.window,
                               gtk_box_new (GTK_ORIENTATION_VERTICAL, 0));
  shell.show_sidebar (shell.left, false);
  layout = gtk_window_get_child (primary.window);
  gtk_box_append (GTK_BOX (shell.center), widget ());
  gtk_widget_set_size_request (GTK_WIDGET (shell.right), 266, -1);
  gtk_box_append (shell.right, scopes ());
  for (auto *page : pages)
    gtk_box_append (shell.right, GTK_WIDGET (page));
  status = GTK_LABEL (gtk_label_new (nullptr));
  gtk_box_append (shell.bottom, GTK_WIDGET (status));
  const auto button = [&] (const char *name, GCallback callback)
    {
      auto *widget = gtk_button_new_with_label (name);
      g_signal_connect (widget, "clicked", callback, this);
      gtk_box_append (shell.toolbar, widget);
    };
  button (_ ("undo"), G_CALLBACK (+[] (GtkButton *, darkroom *room)
                                    { room->history (false); }));
  button (_ ("redo"), G_CALLBACK (+[] (GtkButton *, darkroom *room)
                                    { room->history (true); }));
  button (_ ("add exposure"), G_CALLBACK (+[] (GtkButton *, darkroom *room)
                                            { room->add_exposure (); }));
  bind_input (
      layout,
      { .key = [this] (guint key, GdkModifierType modifiers)
          {
            if (key == GDK_KEY_z
                && (modifiers == GDK_CONTROL_MASK
                    || modifiers == (GDK_CONTROL_MASK | GDK_SHIFT_MASK)))
              history (modifiers & GDK_SHIFT_MASK);
            else if (key == GDK_KEY_s && modifiers == GDK_CONTROL_MASK)
              (void)save ();
            else
              return this->key (key, modifiers);
            return true;
          } });
  g_signal_connect (primary.window, "close-request",
                    G_CALLBACK (+[] (GtkWindow *, darkroom *room) -> gboolean
                                  {
                                    if (!room->save ())
                                      return true;
                                    room->disconnect ();
                                    return false;
                                  }),
                    this);
  gtk_window_present (primary.window);
}

bool
darkroom::key (guint key, GdkModifierType modifiers)
{
  return primary.canvas && canvas_key (primary.canvas, key, modifiers);
}

void
darkroom::disconnect ()
{
  listener.reset ();
  sampling.reset ();
  clear_sample ();
  for (auto *source : { &timer, &save_timer })
    if (*source)
      g_source_remove (std::exchange (*source, 0));
  if (pending)
    pending->result.cancel ();
  pending.reset ();
  masks.reset ();
  modules.reset ();
  if (primary.view)
    primary.view->hide ();
  if (proof.view)
    proof.view->hide ();
  primary.display.reset ();
  proof.display.reset ();
  if (proof.window)
    {
      g_object_remove_weak_pointer (
          G_OBJECT (proof.window),
          reinterpret_cast<gpointer *> (&proof.window));
      gtk_window_destroy (std::exchange (proof.window, nullptr));
    }
  if (primary.window)
    {
      g_signal_handlers_disconnect_by_data (primary.window, this);
      if (layout && gtk_window_get_child (primary.window) == layout)
        {
          unbind_input (layout);
          gtk_window_set_child (primary.window, nullptr);
        }
    }
}

darkroom::~darkroom ()
{
  disconnect ();
  if (primary.window)
    {
      g_object_remove_weak_pointer (
          G_OBJECT (primary.window),
          reinterpret_cast<gpointer *> (&primary.window));
      if (owned)
        gtk_window_destroy (primary.window);
    }
  g_object_unref (center);
  g_object_unref (controls);
  for (auto *page : pages)
    g_object_unref (page);
}

void
darkroom::report (std::string text)
{
  message = std::move (text);
  if (host.report)
    host.report (message);
  // a save observer can close the window before save returns
  else if (layout && primary.window
           && gtk_window_get_child (primary.window) == layout)
    gtk_label_set_text (status, message.c_str ());
}

void
darkroom::history (bool forward)
{
  if (auto image = current ())
    image->actions.send (image->document.editor.id (),
                         forward ? edit_command{ redo{} }
                                 : edit_command{ undo{} });
}

// a backup or another window can hold the catalog for longer than one attempt
// waits. that is not a failure yet
static std::optional<version_info>
_commit (catalog_store &store, const save_snapshot &snapshot)
{
  for (int attempt = 1;; ++attempt)
    try
      {
        return save_apart (store, snapshot);
      }
    catch (const catalog_error &error)
      {
        if (!error.busy () || attempt == 3)
          throw;
      }
}

void
darkroom::plan_save ()
{
  // the first change sets the time. later ones must not postpone it
  if (!save_timer)
    save_timer = g_timeout_add_once (
        save_bound,
        [] (gpointer data)
          {
            auto *room = static_cast<darkroom *> (data);
            room->save_timer = 0;
            room->begin_save ();
          },
        this);
}

void
darkroom::begin_save ()
{
  const auto image = current ();
  if (!image || committing)
    return;
  const auto &document = image->document;
  if (!document.unsaved ())
    {
      save_failed ({});
      if (document.editor.dragging ())
        plan_save ();
      return;
    }
  const auto snapshot = document.capture_save ();
  auto result = saver.submit (
      [file = store.file (), snapshot] (std::stop_token)
        {
          auto store = catalog_store::existing (file);
          return _commit (store, snapshot);
        });
  committing.emplace (image, snapshot, std::move (*result));
  schedule ();
}

void
darkroom::finish_save ()
{
  auto done = std::move (*committing);
  committing.reset ();
  try
    {
      saved (done.snapshot, done.result.get ());
    }
  catch (const std::exception &error)
    {
      save_failed (error.what ());
      plan_save ();
      return;
    }
  const auto &document = done.image->document;
  if (document.unsaved () || document.editor.dragging ())
    plan_save ();
}

void
darkroom::saved (const save_snapshot &snapshot,
                 const std::optional<version_info> &stored)
{
  save_failed ({});
  const auto image = current ();
  if (!stored)
    {
      image->document.abandon ();
      report (_ ("this version was removed - its last changes are not kept"));
      events.publish (catalog_change{ { snapshot.expected.id } });
      return;
    }
  if (!image->document.acknowledge (snapshot, *stored, events)
      || stored->id == snapshot.expected.id)
    return;
  report (
      _ ("the edit changed elsewhere - this one is kept as a new version"));
  if (host.changed)
    host.changed ();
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

bool
darkroom::save ()
{
  const auto image = current ();
  if (!image)
    return true;
  auto &document = image->document;
  if (auto drag = document.editor.dragging ())
    image->actions.send (drag->session, end_drag{ *drag, true });
  if (committing)
    finish_save ();
  try
    {
      // an observer of the save can edit in turn, which has to end somewhere
      for (int round = 0; document.dirty () && !document.editor.dragging ();
           ++round)
        {
          if (round == 3)
            throw std::runtime_error (_ ("new edits remain unsaved"));
          const auto snapshot = document.capture_save ();
          saved (snapshot, _commit (store, snapshot));
        }
    }
  catch (const std::exception &error)
    {
      save_failed (error.what ());
    }
  if (!document.dirty ())
    save_failed ({});
  return !document.dirty () && !document.editor.dragging ();
}

bool
darkroom::open (version_id version)
{
  if (pending)
    pending->result.cancel ();
  pending.reset ();
  try
    {
      report ({});
      if (!save ())
        throw std::runtime_error (
            failure.empty () ? _ ("cannot leave the current edit") : failure);
      auto token = images.request (store, version);
      if (!token)
        throw std::runtime_error (_ ("cannot leave the current edit"));
      auto next = std::make_shared<bound_image> (store, version, events);
      const auto &document = next->document;
      const auto &file
          = document.resources.originals.at (document.version ().source);
      if (!file)
        throw std::invalid_argument (_ ("original is offline"));
      auto load = workers.submit (
          [source = *file, working = document.editor.current ()->working] (
              std::stop_token stop)
            {
              check_canceled (stop);
              return decode_source (source, decode_quality::full, working);
            });
      if (!load)
        throw std::runtime_error (_ ("image queue closed"));
      pending.emplace (*token, std::move (next), std::move (*load));
      schedule ();
      return true;
    }
  catch (const std::exception &error)
    {
      if (auto token = images.requested ())
        images.complete (*token, {});
      report (error.what ());
      return false;
    }
}

void
darkroom::bind (screen &s)
{
  s.view = std::make_shared<render_view> (current ()->document.editor.id (),
                                          view_id{ &s == &proof ? 2u : 1u });
  if (&s == &primary)
    sampling.reset ();
  const auto frame = photo_frame (*source);
  const auto refresh = [this, &s] { request (s); };
  if (s.canvas)
    bind_canvas (s.canvas, s.view, frame, refresh);
  else
    {
      s.canvas
          = image_canvas (&s == &proof ? _ ("soft proof") : _ ("photograph"),
                          s.view, frame, refresh);
      if (&s == &proof)
        gtk_window_set_child (s.window, s.canvas);
      else
        gtk_box_append (center, s.canvas);
    }
  s.readings.clear ();
  if (&s == &primary)
    select_scope ();
  else
    request (s);
}

void
darkroom::add_exposure ()
{
  const auto image = current ();
  if (!image || last_id == std::numeric_limits<std::int64_t>::max ())
    return;
  const auto root = image->document.editor.current ();
  const bool first = std::ranges::none_of (
      root->stack, [] (const instance &i)
        { return std::holds_alternative<exposure> (i.params); });
  const auto e = default_exposure (first, root->input != input_kind::rgb,
                                   root->input == input_kind::monochrome,
                                   source->facts.baseline_exposure);
  image->actions.send (image->document.editor.id (),
                       add_instance{ { instance_id{ ++last_id }, e } });
}

bool
darkroom::add_operation (std::string_view name)
{
  const auto image = current ();
  if (!image || last_id == std::numeric_limits<std::int64_t>::max ())
    return false;
  const auto root = image->document.editor.current ();
  std::optional<instance_id> before;
  if (operation (name).model == color_model::none)
    {
      auto it = std::ranges::find_if (
          root->stack, [] (const instance &i)
            { return std::holds_alternative<demosaic> (i.params); });
      if (it == root->stack.end ())
        return false;
      before = it->id;
    }
  const auto result = image->actions.send (
      image->document.editor.id (),
      add_instance{ { instance_id{ ++last_id }, defaults (name) }, before });
  return result == action_result::changed;
}

void
darkroom::set_panels (std::span<const panel_definition> next)
{
  definitions.assign (next.begin (), next.end ());
  if (current ())
    bind_panels ();
}

void
darkroom::bind_panels ()
{
  clear_sample ();
  masks.reset ();
  modules.reset ();
  for (const auto &item : current ()->document.editor.current ()->stack)
    last_id = std::max (last_id, item.id.value);
  modules = std::make_unique<panel_stack> (
      layout ? controls : pages[0], store, current (), events,
      camera_exposure (*source), source->facts.baseline_exposure, definitions,
      [this] (auto reference) { show_reference (std::move (reference)); },
      [this] (instance_id id, auto receive)
        {
          const auto &stack = current ()->document.editor.current ()->stack;
          const auto item = std::ranges::find (stack, id, &instance::id);
          if (item == stack.end ())
            return;
          const auto *op = std::get_if<operation_values> (&item->params);
          const auto space
              = op && operation (op->name).model == color_model::lab
                    ? measurement_space::linear_rec709
                    : measurement_space::working;
          start_sample (
              id, space,
              [receive = std::move (receive)] (const picker_values &v)
                { receive (v.mean); }, false);
        },
      [this] (instance_id id, measurement_space space, sample_receiver receive)
        { start_sample (id, space, std::move (receive), true); },
      std::make_shared<const input_facts> (source->facts),
      [this] (canvas_tool tool)
        { return claim_canvas (primary.canvas, std::move (tool)); },
      host.modules);
  if (!layout)
    modules->place (pages, host.reveal ? host.reveal : [] (panel_page) {});
  masks = std::make_unique<mask_editor> (modules->mask_tools (),
                                         primary.canvas, current (), events);
}

void
darkroom::show_proof (display_targets targets)
{
  proof.simulation = std::move (targets.proof);
  proof.paper = targets.paper;
  proof.monitor = std::move (targets.monitor);
  if (proof.display)
    proof.display->prefer (proof.monitor);
  show_reference ({});
}

void
darkroom::show_reference (edit_session::snapshot reference)
{
  proof.reference = std::move (reference);
  if (!proof.window)
    {
      proof.canvas = nullptr;
      proof.window = open_window (gtk_window_get_application (primary.window),
                                  _ ("soft proof"));
      g_object_add_weak_pointer (G_OBJECT (proof.window),
                                 reinterpret_cast<gpointer *> (&proof.window));
      gtk_window_set_transient_for (proof.window, primary.window);
      gtk_window_set_destroy_with_parent (proof.window, true);
      gtk_window_set_hide_on_close (proof.window, true);
      follow_display (proof);
    }
  gtk_window_set_title (proof.window,
                        proof.reference ? _ ("snapshot") : _ ("soft proof"));
  gtk_window_present (proof.window);
  if (current ())
    {
      if (!proof.canvas)
        bind (proof);
      else
        request (proof);
    }
}

void
darkroom::set_monitor (bound_target preference)
{
  for (auto *s : { &primary, &proof })
    {
      s->monitor = preference;
      if (s->display)
        s->display->prefer (preference);
    }
}

void
darkroom::follow_display (screen &s)
{
  s.display = std::make_unique<window_display> (
      s.window, s.monitor,
      [this, &s] (const display_output &previous)
        {
          if (s.view && s.display->output ().image != previous.image)
            request (s);
        });
}

void
darkroom::observe (std::vector<measurement_request> measurements,
                   bool secondary)
{
  auto &s = secondary ? proof : primary;
  s.readings = std::move (measurements);
  if (s.view)
    request (s);
}

void
darkroom::clear_sample ()
{
  if (picker && picker->pending)
    primary.readings.clear ();
  picker.reset ();
  selection.reset ();
  if (sampling)
    sampling->redraw ();
}

void
darkroom::take_canvas ()
{
  if (sampling && sampling->active ())
    return;
  sampling = claim_canvas (
      primary.canvas,
      { .drag =
            [this] (drag_phase phase, pointer_sample p,
                    const canvas_frame &frame)
          {
            pick (phase, p, frame);
            return true;
          },
        .overlay = [this] (GtkSnapshot *snapshot, const canvas_frame &frame)
          { draw_selection (snapshot, frame); },
        .ended = [this] { gtk_drop_down_set_selected (mode, 0); } });
  sampling->set_cursor ("crosshair");
}

void
darkroom::draw_selection (GtkSnapshot *snapshot, const canvas_frame &frame)
{
  if (!selection || !picker || !picker->area)
    return;
  const auto start = frame.map.forward (selection->start),
             end = frame.map.forward (selection->end);
  const auto area = GRAPHENE_RECT_INIT (
      0, 0, float (gtk_widget_get_width (primary.canvas)),
      float (gtk_widget_get_height (primary.canvas)));
  auto *cr = gtk_snapshot_append_cairo (snapshot, &area);
  cairo_rectangle (cr, start.x, start.y, end.x - start.x, end.y - start.y);
  cairo_set_source_rgba (cr, 0, 0, 0, .8);
  cairo_set_line_width (cr, 3);
  cairo_stroke_preserve (cr);
  cairo_set_source_rgb (cr, 1, 1, 1);
  cairo_set_line_width (cr, 1);
  cairo_stroke (cr);
  cairo_destroy (cr);
}

void
darkroom::start_sample (instance_id id, measurement_space space,
                        sample_receiver receive, bool area)
{
  clear_sample ();
  gtk_drop_down_set_selected (mode, 1);
  picker = sample_target{ id, space, std::move (receive), area };
  gtk_label_set_text (sample, area ? _ ("drag on the image to sample an area")
                                   : _ ("click the image to pick a color"));
}

void
darkroom::select_scope ()
{
  clear_sample ();
  const auto selected = gtk_drop_down_get_selected (mode);
  gtk_widget_set_visible (scope, selected >= 2);
  gtk_label_set_text (sample,
                      selected == 1 ? _ ("click the image to sample") : "");
  gtk_widget_set_visible (apply_sample, false);
  if (!source)
    return;
  if (selected == 1)
    take_canvas ();
  else
    sampling.reset ();
  if (selected < 2)
    observe ({});
  else
    observe ({ { selected == 2 ? measurement_kind::histogram
                               : measurement_kind::waveform,
                 measurement_space::delivery, photo_frame (*source) } });
}

void
darkroom::pick (drag_phase phase, pointer_sample p, const canvas_frame &frame)
{
  const auto &shown = *frame.image;
  if (phase == drag_phase::cancel || !primary.view->current (shown.id))
    {
      if (selection)
        select_scope ();
      return;
    }
  const auto &r = frame.map.bounds;
  auto point = frame.map.reverse ({ p.x, p.y });
  if (phase == drag_phase::begin)
    {
      if (point.x < r.x - .5 || point.y < r.y - .5
          || point.x >= r.x + r.width - .5 || point.y >= r.y + r.height - .5)
        return;
    }
  else if (!selection)
    return;
  point.x = std::clamp (point.x, double (r.x), double (r.x + r.width - 1));
  point.y = std::clamp (point.y, double (r.y), double (r.y + r.height - 1));
  if (!selection || !picker || !picker->area)
    selection = sample_box{ point, point };
  else
    selection->end = point;
  if (phase != drag_phase::end)
    {
      sampling->redraw ();
      return;
    }
  auto [start, end] = *std::exchange (selection, {});
  sampling->redraw ();

  const auto &stack = shown.request->closure.root->stack;
  if (picker)
    {
      const auto projection = frame.project (picker->instance);
      if (!projection)
        return;
      start = projection->reverse (start);
      end = projection->reverse (end);
    }
  const auto at = [] (double x) { return int (std::floor (x + .5)); };
  const pixel_rect region{ at (std::min (start.x, end.x)),
                           at (std::min (start.y, end.y)),
                           std::abs (at (end.x) - at (start.x)) + 1,
                           std::abs (at (end.y) - at (start.y)) + 1 };
  if (picker)
    observe ({ { measurement_kind::picker, picker->space, region,
                 picker->instance, true } });
  else
    {
      std::optional<instance_id> through;
      if (!stack.empty ()
          && std::holds_alternative<exposure> (stack.back ().params))
        through = stack.back ().id;
      observe ({ { measurement_kind::picker, measurement_space::working,
                   region, through } });
    }
}

void
darkroom::refresh_readings ()
{
  gtk_widget_queue_draw (scope);
  const auto result = primary.view->accepted ();
  if (result->frame->observations.empty ())
    return;
  const auto *pick = std::get_if<picker_values> (
      &result->frame->observations.front ().values);
  if (!pick)
    return;
  const bool lab
      = result->frame->observations.front ().format.model == color_model::lab;
  auto *label = g_strdup_printf (lab ? "L* %.4f   a* %.4f   b* %.4f"
                                     : "R %.4f   G %.4f   B %.4f",
                                 pick->mean[0], pick->mean[1], pick->mean[2]);
  gtk_label_set_text (sample, label);
  g_free (label);
  if (picker && picker->pending == result->id
      && primary.view->current (result->id)
      && current ()->document.editor.current ()
             == result->request->closure.root)
    {
      auto target = std::exchange (picker, {});
      primary.readings.clear ();
      target->receive (*pick);
      return;
    }
  suggestion = exposure_suggestion::from (*primary.view, 0);
  gtk_widget_set_visible (apply_sample, suggestion.has_value ());
}

void
darkroom::request (screen &s)
{
  if (!s.window || !gtk_widget_get_visible (GTK_WIDGET (s.window)))
    return;
  try
    {
      const auto &doc = current ()->document;
      const auto root = s.reference ? s.reference : doc.editor.current ();
      render_options options{};
      if (&s == &primary)
        adjust_view (s.canvas, options);
      options.region = photo_bounds (*root, *source, options);
      for (auto &reading : s.readings)
        if (reading.kind != measurement_kind::picker)
          reading.region = options.region;
      options.display = display_targets{ s.display->output ().image };
      if (!s.reference)
        {
          options.display->proof = s.simulation;
          options.display->paper = s.paper;
        }
      options.exposure.emplace (source->source, camera_exposure (*source));
      if (&s == &primary)
        {
          suggestion.reset ();
          gtk_widget_set_visible (apply_sample, false);
        }
      std::erase_if (s.readings,
                     [&] (const auto &reading)
                       {
                         return reading.through
                                && std::ranges::find (root->stack,
                                                      *reading.through,
                                                      &instance::id)
                                       == root->stack.end ();
                       });
      options.measurements = s.readings;
      const auto id
          = s.view->request (capture_request (root, doc.resources, options));
      if (&s == &primary && picker && !s.readings.empty ()
          && s.readings.front ().before)
        picker->pending = id;
      schedule ();
    }
  catch (const std::exception &error)
    {
      s.view->hide ();
      s.view->show ();
      report (error.what ());
    }
}

bool
darkroom::busy () const
{
  return pending || (primary.view && primary.view->busy ())
         || (proof.view && proof.view->busy ());
}

void
darkroom::schedule ()
{
  if (timer)
    return;
  timer = g_timeout_add (
      8,
      [] (gpointer data) -> gboolean
        {
          auto &room = *static_cast<darkroom *> (data);
          if (room.primary.window)
            room.poll ();
          if (room.primary.window && (room.busy () || room.committing))
            return G_SOURCE_CONTINUE;
          room.timer = 0;
          return G_SOURCE_REMOVE;
        },
      this);
}

void
darkroom::poll ()
{
  if (committing && committing->result.status () != job_status::accepted
      && committing->result.status () != job_status::running)
    finish_save ();

  // a gesture on the photograph still shown ends first
  if (pending && !(current () && current ()->document.editor.dragging ())
      && pending->result.status () != job_status::accepted
      && pending->result.status () != job_status::running)
    {
      auto ready = std::move (*pending);
      pending.reset ();
      try
        {
          auto decoded = ready.result.get ();
          if (!ready.image->document.version ().head)
            ready.image->document.editor.initialize (initial_edit (decoded));
          // old controls can cancel their gestures while being detached
          auto previous = current ();
          ready.image->actions.set_exposure_facts (camera_exposure (decoded));
          (void)save ();
          if (!images.complete (ready.token, ready.image))
            throw std::runtime_error (
                _ ("edit changed while opening the image"));
          source = std::move (decoded);
          masks.reset ();
          bind (primary);
          bind_panels ();
          proof.reference.reset ();
          if (proof.window)
            bind (proof);
          if (host.changed)
            host.changed ();
        }
      catch (const std::exception &error)
        {
          images.complete (ready.token, {});
          report (error.what ());
          if (host.changed)
            host.changed ();
        }
    }

  for (auto *s : { &primary, &proof })
    if (s->view && s->view->busy ())
      {
        try
          {
            if (s->view->poll (
                    workers,
                    [input = *source, engine = execution] (
                        request_ptr request, std::stop_token stop)
                      {
                        const auto image
                            = engine->render (request, input, stop);
                        check_canceled (stop);
                        return std::make_shared<const render_frame> (
                            make_frame (*request, image));
                      }))
              {
                present_canvas (s->canvas);
                if (s == &primary)
                  refresh_readings ();
              }
          }
        catch (const std::exception &error)
          {
            report (error.what ());
          }
      }
}

GtkWindow *
darkroom::window (bool secondary) const
{
  return (secondary ? proof : primary).window;
}
GtkWidget *
darkroom::canvas (bool secondary) const
{
  return (secondary ? proof : primary).canvas;
}
std::shared_ptr<render_view>
darkroom::view (bool secondary) const
{
  return (secondary ? proof : primary).view;
}

GtkWidget *
darkroom::exposure_slider (instance_id target) const
{
  if (!modules)
    return nullptr;
  const auto &stack = current ()->document.editor.current ()->stack;
  const auto item = std::ranges::find (stack, target, &instance::id);
  return item != stack.end ()
                 && std::holds_alternative<exposure> (item->params)
             ? modules->control (target)
             : nullptr;
}
}
