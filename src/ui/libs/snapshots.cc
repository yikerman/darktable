/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "catalog/variables.hpp"
#include "ui/bauhaus/controls.h"
#include "ui/gui/settings.hpp"
#include "ui/views/darkroom.hpp"
#include "ui/views/inspection.hpp"

#include <algorithm>
#include <cmath>
#include <glib/gi18n.h>

namespace dt
{
namespace
{
constexpr unsigned capacity = 10;
const setting<bool> vertical{ "plugins/darkroom/snapshots", "vertical",
                              N_ ("vertical split"), true };
const setting<bool> inverted{ "plugins/darkroom/snapshots", "inverted",
                              N_ ("invert split") };
const setting<bool> side{ "plugins/darkroom/snapshots", "sidebyside",
                          N_ ("side by side") };

struct snapshot
{
  revision_closure closure;
  render_options options;
  std::weak_ptr<const decoded_image> input;
  std::string name;
  version_id version;
};
}

struct snapshot_panel::state : std::enable_shared_from_this<state>
{
  darkroom &room;
  gtk::owned<GtkBox> root
      = gtk::hold (GTK_BOX (gtk_box_new (GTK_ORIENTATION_VERTICAL, 2)));
  GtkBox *list = nullptr;
  GtkWidget *take = nullptr, *turn = nullptr;
  std::vector<std::shared_ptr<const snapshot>> saved;
  unsigned serial = 0;
  std::shared_ptr<const snapshot> selected;
  gtk::weak<GtkToggleButton> history_button;
  GtkWidget *mode = nullptr;
  std::shared_ptr<canvas_claim> claim{};
  std::optional<job<render_frame>> pending{};
  gtk::wakeup done{ [this] { finish (); } };
  gtk::owned<GdkTexture> texture{}, live{};
  std::optional<bound_target> monitor{};
  sample_grid grid{};
  bool upright = true, reverse = false, pair = false, rotating = false;
  double split = .5, origin = .5;
  gtk::connections links{}, row_links{};
  explicit state (darkroom &room) : room (room)
  {
    if (auto *settings = room.host.preferences)
      {
        upright = settings->get (vertical);
        reverse = settings->get (inverted);
        pair = settings->get (side);
      }
  }

  void
  redraw ()
  {
    if (auto *settings = room.host.preferences)
      {
        settings->set (vertical, upright);
        settings->set (inverted, reverse);
        settings->set (side, pair);
      }
    if (claim)
      claim->redraw ();
  }

  void
  rotate ()
  {
    if (!upright)
      reverse = !reverse;
    upright = !upright;
    redraw ();
  }

  void
  stop ()
  {
    if (pending)
      pending->cancel ();
    pending.reset ();
    selected.reset ();
    if (auto *button = history_button.get ())
      {
        history_button = {};
        gtk_toggle_button_set_active (button, false);
      }
    claim.reset ();
    live.reset ();
    texture.reset ();
    monitor.reset ();
    gtk_widget_set_sensitive (turn, false);
  }

  void
  finish ()
  {
    if (auto task = take_finished (pending))
      {
        try
          {
            texture.reset (frame_texture (task->get ()));
            if (claim)
              claim->redraw ();
          }
        catch (const std::exception &error)
          {
            stop ();
            room.report (error.what ());
          }
      }
  }

  void
  refresh ()
  {
    if (!selected)
      return;
    const auto frame = room.view ()->accepted ();
    if (!frame)
      return;
    live.reset (frame_texture (*frame->frame));
    const auto &entry = selected;
    const auto next = frame->request->options.grid;
    auto output = present (frame->request->options.display);
    output.proof = present (entry->options.display).proof;
    output.paper = entry->options.display->paper;
    if (monitor == output.monitor && grid == next)
      return;
    monitor = output.monitor;
    grid = next;
    if (pending)
      pending->cancel ();
    texture.reset ();
    pending = room.workers.submit (
        [entry, output, next, engine = room.execution,
         path = room.store.file ()] (std::stop_token stop)
          {
            const auto &closure = entry->closure;
            auto input = entry->input.lock ();
            if (!input)
              input = std::make_shared<const decoded_image> (
                  decode_original (*closure.root, closure.resources));
            check_canceled (stop);
            auto options = entry->options;
            if (!options.variables && uses_variables (*closure.root))
              {
                auto db = catalog_store::read_only (path);
                auto v = capture_output_variables (db, entry->version);
                const auto full
                    = photo_bounds (*closure.root, *input, options);
                v.crop = { full.width, full.height };
                options.variables
                    = std::make_shared<const output_variables> (std::move (v));
              }
            options.grid = next;
            options.display = output;
            options.region = photo_bounds (*closure.root, *input, options);
            auto request
                = capture_request (closure.root, closure.resources, options);
            auto image = engine->render (request, *input, stop);
            check_canceled (stop);
            return make_frame (*request, image);
          },
        done.remote ());
  }

  void
  paint (GtkSnapshot *draw, const canvas_frame &frame)
  {
    if (!texture || !live)
      return;
    const float w = gtk_widget_get_width (room.canvas ()),
                h = gtk_widget_get_height (room.canvas ());
    const auto clip = [&] (bool first)
      {
        const auto fraction = first ? 0.f : float (split),
                   span = first ? float (split) : float (1 - split);
        return upright ? GRAPHENE_RECT_INIT (fraction * w, 0, span * w, h)
                       : GRAPHENE_RECT_INIT (0, fraction * h, w, span * h);
      };
    const auto target = [&] (GdkTexture *image, const graphene_rect_t &box)
      {
        const auto width = gdk_texture_get_width (image),
                   height = gdk_texture_get_height (image);
        const auto scale
            = std::min (box.size.width / width, box.size.height / height);
        const auto rect = GRAPHENE_RECT_INIT (
            box.origin.x + (box.size.width - scale * width) / 2,
            box.origin.y + (box.size.height - scale * height) / 2,
            scale * width, scale * height);
        gtk_snapshot_append_texture (draw, image, &rect);
      };
    if (pair)
      {
        const GdkRGBA gray{ .2f, .2f, .2f, 1 };
        const auto all = GRAPHENE_RECT_INIT (0, 0, w, h);
        gtk_snapshot_append_color (draw, &gray, &all);
        target (texture.get (), clip (!reverse));
        target (live.get (), clip (reverse));
      }
    else
      {
        const auto region = clip (!reverse);
        gtk_snapshot_push_clip (draw, &region);
        const auto &map = frame.map;
        const auto rect
            = GRAPHENE_RECT_INIT (float (map.origin.x), float (map.origin.y),
                                  float (map.scale * map.bounds.width),
                                  float (map.scale * map.bounds.height));
        target (texture.get (), rect);
        gtk_snapshot_pop (draw);
      }
    const auto bounds = GRAPHENE_RECT_INIT (0, 0, w, h);
    auto *cr = gtk_snapshot_append_cairo (draw, &bounds);
    cairo_translate (cr, w * (upright ? split : .5),
                     h * (upright ? .5 : split));
    if (!upright)
      cairo_rotate (cr, .5 * G_PI);
    cairo_move_to (cr, 0, -w - h);
    cairo_line_to (cr, 0, w + h);
    cairo_new_sub_path (cr);
    cairo_arc (cr, 0, 0, 10, 0, 2 * G_PI);
    cairo_set_line_width (cr, 3);
    cairo_set_source_rgb (cr, 0, 0, 0);
    cairo_stroke_preserve (cr);
    cairo_set_line_width (cr, 1);
    cairo_set_source_rgb (cr, 1, 1, 1);
    cairo_stroke (cr);
    cairo_destroy (cr);
  }

  bool
  drag (drag_phase phase, pointer_sample p)
  {
    const double w = gtk_widget_get_width (room.canvas ()),
                 h = gtk_widget_get_height (room.canvas ());
    const double distance = (upright ? p.x : p.y) - split * (upright ? w : h);
    if (phase == drag_phase::begin)
      {
        if (std::abs (distance) > 10)
          return false;
        origin = split;
        rotating = std::abs (upright ? p.y - h / 2 : p.x - w / 2) <= 10;
      }
    else
      {
        if (rotating && phase == drag_phase::end && std::abs (distance) < 4)
          {
            rotate ();
            return true;
          }
        if (std::abs (distance) >= 4)
          rotating = false;
        split = phase == drag_phase::cancel
                    ? origin
                    : std::clamp (upright ? p.x / w : p.y / h, .01, .99);
        if (claim)
          claim->redraw ();
      }
    return true;
  }

  void
  select (const std::shared_ptr<const snapshot> &entry)
  {
    const bool active = selected == entry;
    stop ();
    if (active || !room.current ())
      return;
    selected = entry;
    gtk_widget_set_sensitive (turn, true);
    claim = claim_canvas (
        room.canvas (),
        { .drag = [this] (drag_phase phase, pointer_sample p,
                          const canvas_frame &) { return drag (phase, p); },
          .secondary
          = [this] (pointer_sample, const canvas_frame &) { stop (); },
          .overlay = [this] (GtkSnapshot *snapshot, const canvas_frame &frame)
            { paint (snapshot, frame); },
          .ended = [this] { stop (); } });
    refresh ();
  }

  void
  restore (std::size_t i)
  {
    const auto current = room.current ();
    if (!current)
      return;
    const auto &capture = saved.at (i)->closure;
    const auto before = current->document.editor.current ();
    if (capture.root->source == before->source)
      room.modules->apply_recipe (capture.root, capture.resources);
    else
      {
        auto style = copy_parts (capture.root, capture.resources);
        if (auto next
            = preview_style (before, style.fragment, paste_mode::overwrite))
          room.modules->apply_recipe (*next, std::move (style.resources));
        else
          room.report (_ ("snapshot is not compatible with this photograph"));
      }
  }

  void
  rows ()
  {
    row_links.clear ();
    while (auto *child = gtk_widget_get_first_child (GTK_WIDGET (list)))
      gtk_box_remove (list, child);
    gtk_widget_set_sensitive (take, saved.size () < capacity);
    for (std::size_t index = 0; index < saved.size (); ++index)
      {
        auto *row = GTK_BOX (gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 1));
        const auto append = [&] (GtkWidget *button, auto action)
          {
            gtk_box_append (row, button);
            row_links.push_back (gtk::connect (
                button, "clicked",
                [weak = weak_from_this (), action, index]
                  {
                    if (auto s = weak.lock (); s && index < s->saved.size ())
                      action (*s, index);
                  }));
          };
        auto *title = gtk_button_new_with_label (saved[index]->name.c_str ());
        gtk_widget_set_hexpand (title, true);
        gtk_widget_set_tooltip_text (title, _ ("compare snapshot"));
        append (title,
                [] (state &s, std::size_t i) { s.select (s.saved[i]); });
        auto *second = gtk_button_new_from_icon_name ("window-new-symbolic");
        gtk_widget_set_tooltip_text (second, _ ("compare in second preview"));
        append (second,
                [] (state &s, std::size_t i)
                  {
                    const auto &capture = s.saved[i]->closure;
                    const auto current = s.room.current ();
                    if (current
                        && current->document.editor.current ()->source
                               == capture.root->source)
                      s.room.modules->apply_recipe (
                          capture.root, capture.resources,
                          [weak = s.weak_from_this (),
                           variables
                           = s.saved[i]->options.variables] (auto root)
                            {
                              if (auto owner = weak.lock ())
                                owner->room.show_reference (std::move (root),
                                                            variables);
                            });
                    else
                      s.room.report (_ (
                          "use split view to compare different photographs"));
                  });
        auto *restore = gtk_button_new_from_icon_name ("edit-undo-symbolic");
        gtk_widget_set_tooltip_text (
            restore, _ ("restore snapshot into current history"));
        append (restore, [] (state &s, std::size_t i) { s.restore (i); });
        auto *remove = gtk_button_new_from_icon_name ("edit-delete-symbolic");
        gtk_widget_set_tooltip_text (remove, _ ("remove snapshot"));
        append (remove,
                [] (state &s, std::size_t i)
                  {
                    s.stop ();
                    s.saved.erase (s.saved.begin () + i);
                    s.rows ();
                  });
        gtk_box_append (list, GTK_WIDGET (row));
      }
  }

  std::shared_ptr<const snapshot>
  make (const valid_edit &root, std::string name,
        std::shared_ptr<const output_variables> variables = {})
  {
    const auto &doc = room.current ()->document;
    const auto input = room.shown->originals.find (*root);
    render_options options{};
    if (room.host.preferences)
      options.filters = preferred_filters (*room.host.preferences);
    options.variables = std::move (variables);
    options.display = display_targets{ room.primary.output.image,
                                       room.simulation, room.simulate_paper };
    return std::make_shared<const snapshot> (
        resolve_authored (root, doc.resources), std::move (options), input,
        std::move (name), doc.version ().id);
  }

  void
  capture ()
  {
    const auto image = room.current ();
    if (!image || saved.size () == capacity)
      return;
    const auto root = image->document.editor.accepted ();
    if (!room.shown->originals.find (*root))
      return;
    std::shared_ptr<const output_variables> variables;
    if (uses_variables (*root))
      {
        const auto frame = room.primary.view->accepted ();
        if (!frame || frame->request->closure.root != root
            || !frame->request->options.variables)
          return room.report (
              _ ("wait for the preview before taking a snapshot"));
        variables = frame->request->options.variables;
      }
    saved.push_back (make (root,
                           std::string (_ ("compare snapshot")) + " "
                               + std::to_string (++serial),
                           std::move (variables)));
    rows ();
  }

  void
  build ()
  {
    auto *bar = GTK_BOX (gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 1));
    gtk_box_append (root.get (), GTK_WIDGET (bar));
    take = gtk_button_new_with_label (_ ("take snapshot"));
    gtk_widget_set_hexpand (take, true);
    gtk_box_append (bar, take);
    links.push_back (gtk::connect (take, "clicked", [this] { capture (); }));
    auto *toggle = mode = gtk_toggle_button_new ();
    gtk_button_set_icon_name (GTK_BUTTON (toggle), "view-dual-symbolic");
    gtk_widget_set_tooltip_text (toggle, _ ("side by side"));
    gtk_toggle_button_set_active (GTK_TOGGLE_BUTTON (toggle), pair);
    links.push_back (gtk::connect (toggle, "toggled",
                                   [this, toggle]
                                     {
                                       pair = gtk_toggle_button_get_active (
                                           GTK_TOGGLE_BUTTON (toggle));
                                       redraw ();
                                     }));
    gtk_box_append (bar, toggle);
    turn = gtk_button_new_from_icon_name ("object-rotate-right-symbolic");
    gtk_widget_set_sensitive (turn, false);
    gtk_widget_set_tooltip_text (turn, _ ("rotate split"));
    links.push_back (gtk::connect (turn, "clicked", [this] { rotate (); }));
    gtk_box_append (bar, turn);
    list = GTK_BOX (gtk_box_new (GTK_ORIENTATION_VERTICAL, 1));
    gtk_box_append (root.get (), GTK_WIDGET (list));
  }
};

snapshot_panel::snapshot_panel (darkroom &room)
    : data (std::make_shared<state> (room))
{
  data->build ();
}
snapshot_panel::~snapshot_panel () { data->stop (); }
void
snapshot_panel::stop ()
{
  data->stop ();
}
void
snapshot_panel::refresh ()
{
  data->refresh ();
}
void
snapshot_panel::capture ()
{
  data->capture ();
}
bool
snapshot_panel::busy () const
{
  return bool (data->pending);
}
GtkWidget *
snapshot_panel::widget () const
{
  return GTK_WIDGET (data->root.get ());
}

void
snapshot_panel::history_layout (GtkBox *bar)
{
  auto *mode = gtk_toggle_button_new ();
  gtk_button_set_icon_name (GTK_BUTTON (mode), "view-dual-symbolic");
  gtk_widget_set_tooltip_text (
      mode, _ ("switch the shown snapshot between side by side\n"
               "and an overlay with a split line"));
  g_object_bind_property (
      data->mode, "active", mode, "active",
      GBindingFlags (G_BINDING_BIDIRECTIONAL | G_BINDING_SYNC_CREATE));
  auto *turn = gtk_button_new_from_icon_name ("object-rotate-right-symbolic");
  gtk_widget_set_tooltip_text (
      turn, _ ("turn the split between left/right and top/bottom"));
  gtk::on (turn, "clicked",
           [weak = std::weak_ptr (data)]
             {
               if (auto s = weak.lock ())
                 s->rotate ();
             });
  for (auto *button : { mode, turn })
    {
      g_object_bind_property (data->turn, "sensitive", button, "sensitive",
                              G_BINDING_SYNC_CREATE);
      gtk_box_append (bar, button);
    }
}

GtkToggleButton *
snapshot_panel::history_compare (GtkBox *row, const valid_edit &step)
{
  auto *button = gtk_toggle_button_new ();
  gtk_button_set_icon_name (GTK_BUTTON (button), "view-dual-symbolic");
  gtk_widget_add_css_class (button, "flat");
  gtk_widget_set_tooltip_text (
      button,
      _ ("compare the live edit with the image as it was at this step"));
  gtk::on (button, "toggled",
           [weak = std::weak_ptr (data), step] (GtkToggleButton *toggle)
             {
               auto s = weak.lock ();
               if (!s)
                 return;
               if (!gtk_toggle_button_get_active (toggle))
                 {
                   if (s->history_button.get () == toggle)
                     s->stop ();
                   return;
                 }
               const auto photo = s->room.current ();
               if (!photo
                   || !std::ranges::contains (
                       photo->document.editor.revisions (), step))
                 return;
               s->select (s->make (step, {}));
               s->history_button = toggle;
             });
  gtk_box_append (row, button);
  return GTK_TOGGLE_BUTTON (button);
}

GtkWidget *
darkroom::snapshots ()
{
  if (!comparison)
    comparison = std::make_unique<snapshot_panel> (*this);
  return comparison->widget ();
}
void
darkroom::take_snapshot ()
{
  snapshots ();
  comparison->capture ();
}
}
