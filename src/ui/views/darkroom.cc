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
      images (events), owned (false),
      primary{ host.window, nullptr, {}, _profile (DT_COLORSPACE_LIN_REC709) },
      second{ nullptr, nullptr, {}, primary.monitor },
      center (gtk::hold (GTK_OVERLAY (gtk_overlay_new ()))),
      controls (_column ()),
      pages{ _column (), _column (), _column (), _column () }
{
  follow_display (primary);
  proof_label = gtk_drawing_area_new ();
  gtk::attach<std::string> (proof_label);
  gtk::draw (
      GTK_DRAWING_AREA (proof_label),
      [] (GtkDrawingArea *area, cairo_t *cr, int width, int height)
        {
          g_autoptr (PangoLayout) layout = gtk_widget_create_pango_layout (
              GTK_WIDGET (area), gtk::attached<std::string> (area)->c_str ());
          g_autoptr (PangoFontDescription) font = pango_font_description_copy (
              pango_context_get_font_description (
                  pango_layout_get_context (layout)));
          pango_font_description_set_weight (font, PANGO_WEIGHT_BOLD);
          pango_font_description_set_absolute_size (font, 20 * PANGO_SCALE);
          pango_layout_set_font_description (layout, font);
          pango_layout_set_width (layout,
                                  std::max (1, width - 48) * PANGO_SCALE);
          pango_layout_set_ellipsize (layout, PANGO_ELLIPSIZE_MIDDLE);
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
  gtk_widget_set_can_target (proof_label, false);
  gtk_widget_set_visible (proof_label, false);
  gtk_overlay_add_overlay (center.get (), proof_label);
  gtk_widget_set_vexpand (widget (), true);
  definitions.assign (editor_panels ().begin (), editor_panels ().end ());
  const char *items[]{ _ ("scopes off"), _ ("color picker"), _ ("histogram"),
                       _ ("waveform"), nullptr };
  mode = GTK_DROP_DOWN (gtk_drop_down_new_from_strings (items));
  gtk_accessible_update_property (
      GTK_ACCESSIBLE (mode), GTK_ACCESSIBLE_PROPERTY_LABEL, _ ("scopes"), -1);
  gtk_box_append (controls.get (), GTK_WIDGET (mode));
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
  gtk_box_append (controls.get (), scope);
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
  links.push_back (
      gtk::connect (add, "clicked",
                    [this, choices]
                      {
                        const auto i = gtk_drop_down_get_selected (choices);
                        if (i < operations ().size ()
                            && !add_operation (operations ()[i]->name))
                          report (_ ("operation unavailable at this stage"));
                      }));
  gtk_box_append (GTK_BOX (adder), add);
  gtk_box_append (pages[unsigned (panel_page::modules)].get (), adder);
  listener = events.subscribe (
      [this] (const edit_event &event)
        {
          const auto *change = std::get_if<live_edit> (&event);
          if (!change || !primary.window || !shown)
            return;
          const auto &document = shown->edit->document;
          if (change->session != document.editor.id ())
            return;
          for (const auto &item : change->root->stack)
            last_id = std::max (last_id, item.id.value);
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
  links.push_back (gtk::connect (window, "close-request",
                                 [this]
                                   {
                                     if (!save ())
                                       return true;
                                     disconnect ();
                                     return false;
                                   }));
  gtk_window_present (window);
}

bool
darkroom::key (guint key, GdkModifierType modifiers)
{
  return primary.canvas && canvas_key (primary.canvas.get (), key, modifiers);
}

void
darkroom::disconnect ()
{
  listener.reset ();
  links.clear ();
  sampling.reset ();
  clear_sample ();
  save_timer = {};
  if (pending)
    pending->result.cancel ();
  pending.reset ();
  masks.reset ();
  modules.reset ();
  if (primary.view)
    primary.view->hide ();
  if (second.view)
    second.view->hide ();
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
    save_timer = gtk::after (save_bound, [this] { begin_save (); });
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
  auto stored = saver.submit (
      [file = store.file (), snapshot] (std::stop_token)
        {
          auto store = catalog_store::existing (file);
          return _commit (store, snapshot);
        },
      progress.remote ());
  if (stored)
    committing.emplace (image, snapshot, std::move (*stored));
}

void
darkroom::finish_save (saving done)
{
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
  if (auto last = std::exchange (committing, {}))
    finish_save (std::move (*last));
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
          [root = document.editor.current (),
           resources = document.resources] (std::stop_token stop)
            {
              check_canceled (stop);
              return decode_original (*root, resources);
            },
          progress.remote ());
      if (!load)
        throw std::runtime_error (_ ("image queue closed"));
      pending.emplace (*token, std::move (next), std::move (*load));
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
  const auto &image = shown->edit;
  s.view = std::make_shared<render_view> (image->document.editor.id (),
                                          view_id{ &s == &second ? 2u : 1u });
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
      if (&s == &second)
        {
          gtk_window_set_child (s.window.get (), s.canvas.get ());
          set_assessment (s.canvas.get (), second_assessment);
        }
      else
        gtk_overlay_set_child (center.get (), s.canvas.get ());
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
  if (!shown || last_id == std::numeric_limits<std::int64_t>::max ())
    return;
  const auto &image = shown->edit;
  const auto root = image->document.editor.current ();
  const bool first
      = std::ranges::none_of (root->stack, [] (const instance &i)
                                { return i.params.is<exposure_settings> (); });
  const auto e = default_exposure (first, root->input.kind != input_kind::rgb,
                                   root->input.kind == input_kind::monochrome,
                                   shown->source ().facts.baseline_exposure);
  image->actions.send (image->document.editor.id (),
                       add_default{ { instance_id{ ++last_id }, e } });
}

bool
darkroom::add_operation (std::string_view name)
{
  const auto image = current ();
  if (!image || last_id == std::numeric_limits<std::int64_t>::max ())
    return false;
  const auto result = image->actions.send (
      image->document.editor.id (),
      add_default{ { instance_id{ ++last_id }, defaults (name) } });
  return result == action_result::changed;
}

void
darkroom::set_panels (std::span<const panel_definition> next)
{
  definitions.assign (next.begin (), next.end ());
  if (shown)
    bind_panels ();
}

void
darkroom::bind_panels ()
{
  clear_sample ();
  masks.reset ();
  modules.reset ();
  const auto &image = shown->edit;
  const auto &facts = shown->source ().facts;
  for (const auto &item : image->document.editor.current ()->stack)
    last_id = std::max (last_id, item.id.value);
  modules = std::make_unique<panel_stack> (
      (layout ? controls : pages[0]).get (), store, image, events,
      camera_exposure (facts), facts.baseline_exposure, definitions,
      [this] (auto reference) { show_reference (std::move (reference)); },
      [this] (instance_id id, auto receive)
        {
          const auto &stack = current ()->document.editor.current ()->stack;
          const auto item = std::ranges::find (stack, id, &instance::id);
          if (item == stack.end ())
            return;
          const auto space
              = operation (item->params.name).model == color_model::lab
                    ? measurement_space::linear_rec709
                    : measurement_space::working;
          start_sample (
              id, space,
              [receive = std::move (receive)] (const picker_values &v)
                { receive (v.mean); }, false);
        },
      [this] (instance_id id, measurement_space space, sample_receiver receive)
        { start_sample (id, space, std::move (receive), true); },
      shown->originals.first (), [this] (canvas_tool tool)
        { return claim_canvas (primary.canvas.get (), std::move (tool)); },
      host.modules, &workers);
  if (!layout)
    modules->place (
        { pages[0].get (), pages[1].get (), pages[2].get (), pages[3].get () },
        host.reveal ? host.reveal : [] (panel_page) {});
  masks = std::make_unique<mask_editor> (modules->mask_tools (),
                                         primary.canvas.get (), image, events);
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
darkroom::assess_second (bool enabled)
{
  second_assessment = enabled;
  if (second.canvas)
    set_assessment (second.canvas.get (), enabled);
}

void
darkroom::toggle_second ()
{
  if (second.window
      && gtk_widget_get_visible (GTK_WIDGET (second.window.get ())))
    gtk_window_close (second.window.get ());
  else
    show_reference ({});
}

void
darkroom::show_reference (std::optional<edit_session::snapshot> reference)
{
  second.reference = std::move (reference);
  if (!second.window)
    {
      second.canvas = nullptr;
      second.window
          = open_window (gtk_window_get_application (primary.window.get ()),
                         _ ("second preview"));
      auto *window = second.window.get ();
      gtk_window_set_transient_for (window, primary.window.get ());
      gtk_window_set_destroy_with_parent (window, true);
      gtk_window_set_hide_on_close (window, true);
      follow_display (second);
      if (host.shortcut)
        bind_input (GTK_WIDGET (window), { .key = host.shortcut });
      if (host.display_changed)
        links.push_back (
            gtk::connect (window, "notify::visible", host.display_changed));
    }
  gtk_window_set_title (second.window.get (), second.reference
                                                  ? _ ("snapshot")
                                                  : _ ("second preview"));
  gtk_window_present (second.window.get ());
  if (shown)
    {
      if (!second.canvas)
        bind (second);
      else
        request (second);
    }
}

void
darkroom::set_monitor (bound_target preference)
{
  for (auto *s : { &primary, &second })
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
      s.window.get (), s.monitor,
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
  auto &s = secondary ? second : primary;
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
      primary.canvas.get (),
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
      0, 0, float (gtk_widget_get_width (primary.canvas.get ())),
      float (gtk_widget_get_height (primary.canvas.get ())));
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
  if (!shown)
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
                 measurement_space::delivery,
                 photo_frame (shown->source ()).bounds } });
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
  const sample_box box{ selection && picker && picker->area ? selection->start
                                                            : point,
                        point };
  if (phase != drag_phase::end)
    {
      selection = box;
      sampling->redraw ();
      return;
    }
  selection.reset ();
  const auto [from, to] = box;
  sampling->redraw ();

  const auto &stack = shown.request->closure.root->stack;
  pixel_point start = from, end = to;
  if (picker)
    {
      const auto projection = frame.project (picker->instance);
      if (!projection)
        return;
      start = projection->reverse (from);
      end = projection->reverse (to);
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
      if (!stack.empty () && stack.back ().params.is<exposure_settings> ())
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
  const bool active = result->frame->display->proof.has_value ();
  if (active)
    {
      auto &caption = *gtk::attached<std::string> (proof_label);
      g_autofree char *text
          = g_strdup_printf (_ ("proof: %s"), proof_name.c_str ());
      caption = proof_name.empty () ? _ ("soft proof") : text;
      gtk_accessible_update_property (GTK_ACCESSIBLE (proof_label),
                                      GTK_ACCESSIBLE_PROPERTY_LABEL,
                                      caption.c_str (), -1);
      gtk_widget_queue_draw (proof_label);
    }
  gtk_widget_set_visible (proof_label, active);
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
      const auto receive = std::move (picker->receive);
      picker.reset ();
      primary.readings.clear ();
      receive (*pick);
      return;
    }
  suggestion = exposure_suggestion::from (
      *primary.view, 0, camera_exposure (shown->source ().facts));
  gtk_widget_set_visible (apply_sample, suggestion.has_value ());
}

void
darkroom::request (screen &s)
{
  if (!shown || !s.window
      || !gtk_widget_get_visible (GTK_WIDGET (s.window.get ())))
    return;
  try
    {
      const auto &doc = shown->edit->document;
      const auto root = s.reference.value_or (doc.editor.current ());
      if (&s == &primary)
        {
          suggestion.reset ();
          gtk_widget_set_visible (apply_sample, false);
        }
      decode_missing ();
      // until then the last picture stays
      auto original = shown->originals.find (*root);
      s.waiting = !original;
      if (s.waiting)
        {
          s.view->supersede ();
          return;
        }
      s.input = std::move (original);
      render_options options{};
      if (&s == &primary)
        adjust_view (s.canvas.get (), options);
      options.region = photo_bounds (*root, *s.input, options);
      for (auto &reading : s.readings)
        if (reading.kind != measurement_kind::picker)
          reading.region = options.region;
      options.display = display_targets{ s.display->output ().image,
                                         simulation, simulate_paper };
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
      progress ();
    }
  catch (const std::exception &error)
    {
      s.view->hide ();
      s.view->show ();
      report (error.what ());
    }
}

void
darkroom::decode_missing ()
{
  if (!shown)
    return;
  std::vector<edit_session::snapshot> roots;
  const auto &doc = shown->edit->document;
  for (const auto *s : { &primary, &second })
    if (s->window && gtk_widget_get_visible (GTK_WIDGET (s->window.get ())))
      roots.push_back (s->reference.value_or (doc.editor.current ()));
  shown->originals.want (roots, doc.resources, workers, progress.remote ());
}

bool
darkroom::busy () const
{
  return pending || (shown && shown->originals.busy ())
         || (primary.view && primary.view->busy ())
         || (second.view && second.view->busy ());
}

void
darkroom::poll ()
{
  if (!primary.window)
    return;
  if (auto done = take_finished (committing, &saving::result))
    finish_save (std::move (*done));
  // a gesture on the photograph still shown ends first
  const bool dragging = shown && shown->edit->document.editor.dragging ();
  if (auto ready
      = dragging ? std::nullopt : take_finished (pending, &loading::result))
    {
      try
        {
          auto decoded = ready->result.get ();
          if (!ready->image->document.version ().head)
            ready->image->document.editor.initialize (initial_edit (decoded));
          // old controls can cancel their gestures while being detached
          const auto previous = shown;
          ready->image->actions.set_exposure_facts (
              camera_exposure (decoded.facts));
          (void)save ();
          if (!images.complete (ready->token, ready->image))
            throw std::runtime_error (
                _ ("edit changed while opening the image"));
          ready->image->actions.gesture_ended = progress.remote ();
          shown = std::make_shared<photograph> (ready->image,
                                                std::move (decoded));
          masks.reset ();
          bind (primary);
          bind_panels ();
          second.reference.reset ();
          if (second.window)
            bind (second);
          if (host.changed)
            host.changed ();
        }
      catch (const std::exception &error)
        {
          images.complete (ready->token, {});
          report (error.what ());
          if (host.changed)
            host.changed ();
        }
    }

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
  if (arrived)
    decode_missing ();
  for (auto *s : { &primary, &second })
    if (arrived && s->waiting)
      request (*s);

  for (auto *s : { &primary, &second })
    if (s->view && s->view->busy ())
      {
        try
          {
            if (s->view->poll (
                    workers,
                    [input = s->input, engine = execution] (
                        request_ptr request, std::stop_token stop)
                      {
                        const auto image
                            = engine->render (request, *input, stop);
                        check_canceled (stop);
                        return std::make_shared<const render_frame> (
                            make_frame (*request, image));
                      },
                    progress.remote ()))
              {
                present_canvas (s->canvas.get ());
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
  return (secondary ? second : primary).window.get ();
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
