/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "codecs/ai/segmentation.hpp"
#include "runtime/point.h"
#include "ui/gui/preferences_ai.hpp"
#include "ui/masks/editor.hpp"
#include "ui/masks/outline.hpp"

#include <algorithm>
#include <cmath>
#include <numbers>

namespace dt
{
namespace
{
constexpr auto group = "plugins/darkroom/masks/object";
const setting<double> smoothing{ group, "smoothing", N_ ("smoothing"),
                                 0,     0,           1.3 };
const setting<int> cleanup{ group, "cleanup", N_ ("cleanup"), 10, 0, 100 };
const setting<double> feather{ group, "feather", N_ ("feather"),
                               .0005, .0005,     1 };
const setting<double> cutoff{
  group, "threshold", N_ ("threshold"), .5, .3, .9
};
const setting<bool> paths{ group, "paths", N_ ("apply as paths") };

image_buffer
_at_input (const valid_edit &root, instance_id id,
           const revision_resources &resources, const decoded_image &original,
           render_dispatch &engine, interpolation_filters filters,
           std::stop_token stop)
{
  auto pos = std::ranges::find (root->stack, id, &instance::id);
  auto pixels = [&]
    {
      if (pos == root->stack.begin ())
        return original.rgb ();
      render_options options{ .region = {}, .through = std::prev (pos)->id };
      options.filters = filters;
      options.region = photo_bounds (*root, original, options);
      return engine
          .render (capture_request (root, resources, options), original, stop)
          .pixels;
    }();
  return on_host (
      [&] (device_chain &chain)
        {
          return change_space (chain, pixels, root->working,
                               DT_COLORSPACE_LIN_REC709);
        });
}
}

void
mask_editor::object_button (GtkBox *bar)
{
  if (!preferences || !preferences->get (neural::enabled)
      || !ai::inference_available ())
    return;
  auto *w
      = button (bar, "find-location-symbolic", _ ("select object"), [this]
                  { use (mode == tool::object ? tool::pan : tool::object); });
  gtk_widget_set_name (w, "mask-object");
  gtk_widget_set_tooltip_text (
      w, _ ("click to add, shift+click to subtract, ctrl+shift+click to "
            "clear, right-click to apply"));
  if (mode != tool::object)
    return;
  gtk_widget_set_state_flags (w, GTK_STATE_FLAG_CHECKED, false);
  auto *toggle = gtk_check_button_new_with_label (_ ("apply as paths"));
  auto *parent = GTK_BOX (gtk_widget_get_parent (GTK_WIDGET (bar)));
  gtk_box_append (parent, toggle);
  gtk_check_button_set_active (GTK_CHECK_BUTTON (toggle),
                               preferences->get (paths));
  controls.push_back (gtk::connect (
      toggle, "toggled",
      [this] (GtkCheckButton *b)
        {
          preferences->set (paths, bool (gtk_check_button_get_active (b)));
          analyze_object ();
          update ();
        }));
  if (preferences->get (paths))
    {
      const auto parameter
          = [&] (const char *label, bauhaus::limits limits, double value,
                 std::function<void (double)> store)
        {
          auto *widget = bauhaus::slider (
              label, limits, value,
              [this, life = std::weak_ptr (binding),
               store = std::move (store)] (drag_phase phase, double next)
                {
                  if (phase != drag_phase::end || life.expired ())
                    return;
                  store (next);
                  analyze_object ();
                });
          gtk_box_append (parent, widget);
        };
      parameter (_ ("smoothing"), { 0, 1.3, .05, 0, 2 },
                 preferences->get (smoothing),
                 [this] (double v) { preferences->set (smoothing, v); });
      parameter (_ ("cleanup"), { 0, 100, 5, 10 }, preferences->get (cleanup),
                 [this] (double v) { preferences->set (cleanup, int (v)); });
      parameter (_ ("threshold"), { .3, .9, .01, .5, 2 },
                 preferences->get (cutoff),
                 [this] (double v) { preferences->set (cutoff, v); });
      parameter (_ ("feather"), { .0005, 1, .0005, .0005, 4 },
                 preferences->get (feather),
                 [this] (double v) { preferences->set (feather, v); });
    }
}

void
mask_editor::clear_object ()
{
  if (object.pending)
    object.pending->cancel ();
  if (object.transient)
    image->document.resources.assets.erase (*object.transient);
  if (mode == tool::object)
    overlay = false;
  object = {};
}

void
mask_editor::object_point (pointer_sample p, const canvas_frame &frame)
{
  auto where = frame.project (*target);
  if (!where || !claim || !binding || *binding != editor.accepted ())
    return;
  if ((p.modifiers & GDK_SHIFT_MASK) && (p.modifiers & GDK_CONTROL_MASK))
    {
      use (tool::object);
      return;
    }
  const auto point
      = masks::coordinates{ *where, frame.map }.normalize ({ p.x, p.y });
  if (point.x < 0 || point.x > 1 || point.y < 0 || point.y > 1)
    return;
  object.points.emplace_back (point, object.points.empty ()
                                         || !(p.modifiers & GDK_SHIFT_MASK));
  analyze_object ();
}

void
mask_editor::analyze_object ()
{
  if (object.points.empty ())
    return;
  if (object.pending)
    object.pending->cancel ();
  if (token)
    {
      overlay = false;
      end (true);
      object.selected.reset ();
      if (auto old = std::exchange (object.transient, {}))
        image->document.resources.assets.erase (*old);
    }
  object.apply = false;
  claim->redraw ();
  gtk_label_set_text (error, _ ("object mask: analyzing image..."));
  gtk_widget_set_visible (GTK_WIDGET (error), true);
  object.pending = workers.submit (
      [root = editor.accepted (), id = *target, points = object.points,
       at = focus, doc = image->document.resources, source = original,
       render = engine, config = neural::preferences (*preferences),
       filters = preferred_filters (*preferences),
       trace = preferences->get (paths), smooth = preferences->get (smoothing),
       cut = preferences->get (cutoff), border = preferences->get (feather),
       specks = preferences->get (cleanup)] (std::stop_token stop)
        {
          ai::inference model (config, "mask");
          auto input
              = _at_input (root, id, doc, *source, *render, filters, stop);
          auto b = input.bounds ();
          std::vector<ai::prompt> prompts;
          for (auto &p : points)
            prompts.push_back (
                { { b.x + p.first.x * b.width, b.y + p.first.y * b.height },
                  p.second });
          auto coverage = ai::segment (model, input, prompts, stop);
          check_canceled (stop);
          if (trace)
            {
              auto contours = masks::trace_coverage (
                  coverage, float (cut), specks, smooth, float (border));
              if (contours.empty ())
                throw std::runtime_error (
                    _ ("no mask extracted from AI segmentation"));
              return object_result{ root, id, at, std::move (contours) };
            }
          return object_result{ root, id, at, encode_raster (coverage) };
        },
      done.remote ());
}

void
mask_editor::object_ready ()
{
  auto work = take_finished (object.pending);
  if (!work)
    return;
  auto result = work->get ();
  if (mode != tool::object || !item () || item ()->mask_locked
      || target != result.id || editor.accepted () != result.root
      || focus != result.at)
    return;
  if (!token && !begin ())
    return;
  gtk_widget_set_visible (GTK_WIDGET (error), false);
  mask form{ result.id, mask_group{}, object.opacity, false,
             true,      {},           _ ("object") };
  if (auto *asset = std::get_if<pinned_asset> (&result.value))
    {
      if (!image->document.resources.assets.contains (asset->id ()))
        object.transient = asset->id ();
      form.value = image->document.own (std::move (*asset));
    }
  bool ok = change (
      [&] (tree &t)
        {
          auto node = t.add (destination (t), std::move (form));
          if (auto *outlines
              = std::get_if<std::vector<masks::contour>> (&result.value))
            {
              for (auto &p : *outlines)
                {
                  auto member
                      = t.add (node.id, mask{ result.id, std::move (p.path) });
                  if (p.hole)
                    t.edge (member).combine = DT_MASKS_COMBINE_DIFFERENCE;
                }
            }
          object.selected = node;
        });
  if (!ok)
    {
      use (tool::pan);
      return;
    }
  overlay = true;
  claim->render ();
  if (object.apply)
    apply_object ();
}

void
mask_editor::apply_object ()
{
  if (object.pending)
    {
      object.apply = true;
      return;
    }
  if (object.selected)
    {
      focus_one (object.selected);
      object.transient.reset ();
      end (false);
    }
  use (tool::pan);
  overlay = false;
  claim->render ();
}

bool
mask_editor::object_scroll (pointer_sample p, double delta)
{
  if (p.modifiers & GDK_CONTROL_MASK)
    {
      object.opacity
          = std::clamp (object.opacity - float (delta) * .05f, 0.f, 1.f);
      if (object.selected)
        {
          auto doc = editor.current ();
          auto *op = find_instance (*doc, *target);
          if (!op || !doc->masks.contains (object.selected->id))
            return false;
          tree t (*doc, *op, last_id);
          t.change.drag = token;
          t.write (object.selected->id).opacity = object.opacity;
          send (std::move (t.change));
        }
      return true;
    }
  if (!preferences->get (paths))
    return false;
  if (p.modifiers & GDK_SHIFT_MASK)
    preferences->set (cleanup,
                      std::clamp (preferences->get (cleanup)
                                      - 5 * int (std::copysign (1., delta)),
                                  0, 100));
  else
    preferences->set (
        smoothing,
        std::clamp (preferences->get (smoothing) - .05 * delta, 0., 1.3));
  analyze_object ();
  update ();
  return true;
}

void
mask_editor::draw_object (cairo_t *cr, const canvas_frame &frame)
{
  auto where = frame.project (*target);
  if (!where)
    return;
  masks::coordinates coords{ *where, frame.map };
  for (const auto &[point, include] : object.points)
    {
      auto pos = coords.project (point);
      cairo_arc (cr, pos.x, pos.y, 4, 0, 2 * std::numbers::pi);
      cairo_set_source_rgb (cr, include ? .2 : 1, include ? .95 : .2, .2);
      cairo_fill_preserve (cr);
      cairo_set_source_rgb (cr, 0, 0, 0);
      cairo_set_line_width (cr, 1);
      cairo_stroke (cr);
    }
}
}
