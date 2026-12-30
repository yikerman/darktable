/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ops/ashift/settings.h"
#include "ops/channelmixerrgb/panel.hpp"
#include "ops/crop/settings.h"
#include "ops/exposure/settings.h"
#include "ops/flip/settings.h"
#include "ops/graduatednd/settings.h"
#include "ops/vignette/settings.h"
#include "tests/unit/FRAME_PROJECTION/frame.h"
#include "tests/unit/OP_crop/labels.h"
#include "tests/unit/support/profile.h"
#include "ui/gtk_ffi.hpp"
#include "ui/panels/operation_gui.hpp"

#include <print>

using namespace dt;
using namespace dt::ops;
using cases::check;

namespace
{
GtkWidget *
_button (GtkWidget *root, const char *tip)
{
  if (GTK_IS_BUTTON (root)
      && !g_strcmp0 (gtk_widget_get_tooltip_text (root), tip))
    return root;
  for (auto *w = gtk_widget_get_first_child (root); w;
       w = gtk_widget_get_next_sibling (w))
    if (auto *button = _button (w, tip))
      return button;
  return nullptr;
}

bool
_guide (const canvas_tool &tool, const canvas_frame &frame, int x)
{
  auto *snapshot = gtk_snapshot_new ();
  tool.overlay (snapshot, frame);
  g_autoptr (GskRenderNode) node = gtk_snapshot_free_to_node (snapshot);
  check (node);
  auto *surface = cairo_image_surface_create (CAIRO_FORMAT_A8, 1, 1);
  auto *cr = cairo_create (surface);
  cairo_translate (cr, -x, -48);
  gsk_render_node_draw (node, cr);
  cairo_surface_flush (surface);
  const int alpha = *cairo_image_surface_get_data (surface);
  cairo_destroy (cr);
  cairo_surface_destroy (surface);
  return alpha > 100;
}

void
_exercise (operation_values settings, pointer_sample down, pointer_sample to)
{
  std::println (stderr, "{}", settings.name);
  const cases::labels photo (128, 96);
  const auto original = std::make_shared<const decoded_image> (photo.image);
  constexpr instance_id light{ 1 }, flip{ 2 }, id{ 3 };
  auto scene
      = photo.photo ({ { light, exposure_settings{} },
                       { flip, flip_settings{ orientation::horizontal } },
                       { id, settings } });
  edit_events events;
  edit_session editor (cases::valid (scene));
  edit_actions actions (editor, events);
  const auto canvas = gtk::hold (image_canvas (
      "test", std::make_shared<render_view> (editor.id (), view_id{ 1 }),
      original));
  canvas_tool tool;
  const panel_context context{ .editor = editor,
                               .actions = actions,
                               .events = events,
                               .facts = {},
                               .original = original,
                               .take_canvas = [&] (canvas_tool t)
                                 {
                                   tool = t;
                                   return claim_canvas (canvas.get (),
                                                        std::move (t));
                                 } };
  const auto def = std::ranges::find (editor_panels (), settings.name,
                                      &panel_definition::name);
  auto panel = def->build (context, id);
  const auto widget = gtk::hold (panel.widget);
  const bool checker = settings.name == channelmixerrgb_settings::name;
  const bool guides = settings.name == ashift_settings::name;
  if (checker)
    {
      gtk::attached<calibration::checker_host> (panel.widget)->request
          = [] (const auto &, auto) {};
      auto *box = GTK_EXPANDER (gtk_widget_get_last_child (panel.widget));
      gtk_expander_set_expanded (box, true);
    }
  else
    panel.focus (true);
  const auto click = [&] (const char *tip)
    {
      auto *button = _button (panel.widget, tip);
      check (button);
      g_signal_emit_by_name (button, "clicked");
    };
  if (guides)
    click ("manually draw structure lines");
  const auto validate = [&]
    {
      if (checker)
        click ("check the output delta E");
    };
  const auto &drag
      = down.button == GDK_BUTTON_SECONDARY ? tool.secondary_drag : tool.drag;
  const auto frame = [&] (render_options options = {})
    {
      const auto request = photo.request (scene, options);
      return canvas_frame{ { request->options.region, {}, {}, 1 },
                           cases::preview_view (request, *original),
                           original };
    };
  const auto shown = frame ();
  const auto hidden = frame ({ .region = {}, .unframed = { flip } });
  const auto prior = editor.accepted ();
  check (!drag (drag_phase::begin, down, hidden));
  check (!drag (drag_phase::begin, down,
                frame ({ .region = {}, .through = flip })));
  for (const auto phase :
       { drag_phase::end, drag_phase::update, drag_phase::cancel })
    {
      check (drag (drag_phase::begin, down, shown));
      drag (drag_phase::update, to, shown);
      drag (phase, to, hidden);
      check (!editor.dragging () && editor.current () == prior);
      if (phase == drag_phase::update)
        drag (drag_phase::end, to, shown);
      validate ();
      check (editor.current () == prior && editor.untouched ());
    }

  const auto apply = [&]
    {
      check (editor.apply (cases::valid (scene)) == edit_result::changed);
      panel.refresh (*editor.control (id));
    };
  // the guide and chart tools keep local drafts outside an editor gesture
  if (guides || checker)
    {
      check (drag (drag_phase::begin, down, shown));
      drag (drag_phase::update, to, shown);
      scene.stack[1].enabled = false;
      apply ();
      const auto changed = editor.accepted ();
      drag (drag_phase::end, to, frame ());
      validate ();
      check (editor.current () == changed);
      scene.stack[1].enabled = true;
      apply ();
    }

  scene.stack[0].params = exposure_settings{ 1 };
  apply ();
  const auto count = editor.revisions ().size ();
  const auto before = editor.accepted ();
  check (drag (drag_phase::begin, down, shown));
  drag (drag_phase::end, to, frame ());
  validate ();
  check (!editor.dragging () && editor.revisions ().size () == count + 1);
  const auto &saved = editor.control (id)->params;
  if (guides)
    {
      const auto lines = saved.as<ashift_settings> ().lines;
      check (lines.size () == 1
             && lines.front ().coordinates == control_space::original);
      check (128 * lines.front ().x1 == 32.5
             && 128 * lines.front ().x2 == 32.5);
      panel.refresh (*editor.control (id));
      check (_guide (tool, shown, 95) && !_guide (tool, shown, 32));
      check (_guide (tool, hidden, 32) && !_guide (tool, hidden, 95));
    }
  else if (checker)
    check (saved.as<channelmixerrgb_settings> ().checker_box[0] * 128 == 80);
  else if (settings.name == crop_settings::name)
    check (saved.as<crop_settings> ().area ({ 0, 0, 128, 96 })
           == pixel_rect{ 0, 0, 112, 96 });
  else if (settings.name == vignette_settings::name)
    check ((1 + saved.as<vignette_settings> ().center_x) * 64 == 95);
  else
    {
      const auto p = saved.as<graduatednd_settings> ();
      check (p.rotation == 90 && p.offset == 100 * (1 - 95. / 128));
    }
  check (actions.send (editor.id (), undo{}) == action_result::changed
         && editor.current () == before);
  panel.unbind ();
}
}

int
main ()
{
  cases::profile files;
  gtk_init ();
  _exercise (crop_settings{}, { 126.5, 48.5 }, { 110.5, 48.5 });
  _exercise (ashift_settings{}, { 95.5, 32.5 }, { 95.5, 64.5 });
  _exercise (graduatednd_settings{},
             { .x = 95.5, .y = 32.5, .button = GDK_BUTTON_SECONDARY },
             { .x = 95.5, .y = 64.5, .button = GDK_BUTTON_SECONDARY });
  _exercise (vignette_settings{}, { 64.5, 48.5 }, { 95.5, 64.5 });
  _exercise (
      channelmixerrgb_settings{
          .checker_box = { .5f, .25f, .875f, .25f, .875f, .75f, .5f, .75f } },
      { 64, 24 }, { 80, 24 });
}
