/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "codecs/input.h"
#include "ops/demosaic/settings.h"
#include "ops/exposure/settings.h"
#include "ops/rawprepare/settings.h"
#include "runtime/photo.h"
#include "tests/unit/support/edits.h"
#include "tests/unit/support/profile.h"
#include "tests/unit/support/render.h"
#include "ui/bauhaus/controls.h"
#include "ui/gtk_ffi.hpp"
#include "ui/gui/accelerators.hpp"
#include "ui/panels/operation_gui.hpp"

#include <algorithm>
#include <fstream>
#include <source_location>

using namespace dt;

static void
check (bool ok, std::source_location at = std::source_location::current ())
{
  if (!ok)
    g_error ("failed at line %u", at.line ());
}

static void
_each (GtkWidget *root, const auto &visit)
{
  visit (root);
  for (auto *w = gtk_widget_get_first_child (root); w;)
    {
      auto *next = gtk_widget_get_next_sibling (w);
      _each (w, visit);
      w = next;
    }
}

// a name can belong to an operation without controls as well
static const panel_definition *
_panel (std::string_view name)
{
  const auto all = editor_panels ();
  const auto found = std::ranges::find_if (
      all, [&] (const auto &def) { return def.build && name == def.name; });
  check (found != all.end ());
  return &*found;
}

// use every control as a user would
static int
_operate (GtkWidget *root)
{
  int used = 0;
  _each (
      root,
      [&] (GtkWidget *w)
        {
          if (GTK_IS_SPIN_BUTTON (w))
            {
              auto *range
                  = gtk_spin_button_get_adjustment (GTK_SPIN_BUTTON (w));
              const double low = gtk_adjustment_get_lower (range),
                           value = gtk_adjustment_get_value (range);
              gtk_adjustment_set_value (
                  range,
                  value == low ? gtk_adjustment_get_upper (range) : low);
            }
          else if (GTK_IS_DROP_DOWN (w))
            {
              const auto n = g_list_model_get_n_items (
                  gtk_drop_down_get_model (GTK_DROP_DOWN (w)));
              if (n < 2)
                return;
              gtk_drop_down_set_selected (
                  GTK_DROP_DOWN (w),
                  !gtk_drop_down_get_selected (GTK_DROP_DOWN (w)));
            }
          else if (GTK_IS_TOGGLE_BUTTON (w)
                   && !GTK_IS_DROP_DOWN (gtk_widget_get_parent (w)))
            gtk_toggle_button_set_active (
                GTK_TOGGLE_BUTTON (w),
                !gtk_toggle_button_get_active (GTK_TOGGLE_BUTTON (w)));
          else if (GTK_IS_BUTTON (w) && gtk_widget_get_sensitive (w)
                   && !gtk_widget_get_ancestor (w, GTK_TYPE_DROP_DOWN)
                   && !GTK_IS_COLOR_DIALOG_BUTTON (gtk_widget_get_parent (w)))
            g_signal_emit_by_name (w, "clicked");
          else
            return;
          ++used;
        });
  return used;
}

struct photograph
{
  cases::profile paths;
  catalog_store store{ paths.database };
  edit_events events;
  version_id version;
  photograph ()
  {
    const auto path = paths.output / "photo";
    std::ofstream (path) << "photo";
    version = import_source (store, events, path);
  }
};

// the instance leaves the edit, and the panel has not heard of it. another one
// stays, so that a lookup that misses would read past the end of a real stack
static void
_controls (photograph &photo)
{
  const pixel_rect frame{ 0, 0, 60, 40 };
  auto original = cases::rgb_original (
      {}, image_buffer::allocate (frame,
                                  { color_model::rgb, channel_role::alpha }));
  original.facts.decoder = image_decoder::bayer;
  const auto source
      = std::make_shared<const decoded_image> (std::move (original));
  for (const auto *name :
       { "splittoning", "monochrome", "colorchecker", "crop", "retouch",
         "velvia", "demosaic", "exposure" })
    {
      auto document = document_session::open (photo.store, photo.version);
      auto &editor = document.editor;
      edit_actions actions (editor, photo.events);
      const instance_id id{ 8 };
      const instance other{ instance_id{ 7 }, exposure_settings{} };
      const auto original = editor.current ();
      if (operation (name).reads != picture::rgb)
        {
          auto raw = *original;
          raw.input.kind = input_kind::bayer;
          raw.stack = { { instance_id{ 1 }, rawprepare_settings{} },
                        { instance_id{ 2 }, demosaic_settings{} },
                        other };
          raw.stack[1].id = id;
          editor.apply (cases::valid (raw));
          const panel_context context{ .editor = editor,
                                       .actions = actions,
                                       .events = photo.events,
                                       .facts = {},
                                       .original = source };
          const auto *def = _panel (name);
          auto panel = def->build (context, id);
          g_object_ref_sink (panel.widget);
          editor.apply (original);
          const auto before = editor.current ();
          check (_operate (panel.widget) > 1 && editor.current () == before);
          panel.unbind ();
          g_object_unref (panel.widget);
          continue;
        }
      check (actions.send (editor.id (), add_instance{ other })
             == action_result::changed);
      check (
          actions.send (editor.id (), add_instance{ { id, defaults (name) } })
          == action_result::changed);
      std::function<void (std::array<float, 3>)> color;
      sample_receiver area;
      const panel_context context{ .editor = editor,
                                   .actions = actions,
                                   .events = photo.events,
                                   .facts = {},
                                   .pick = [&] (instance_id, auto receive)
                                     { color = std::move (receive); },
                                   .pick_area
                                   = [&] (instance_id, measurement_space,
                                          sample_receiver receive)
                                     { area = std::move (receive); },
                                   .original = source };
      const auto *def = _panel (name);
      auto panel = def->build (context, id);
      g_object_ref_sink (panel.widget);

      check (!context.find (instance_id{ 9 })
             && context.find (id) == &editor.current ()->stack.back ()
             && !context.find (instance_id{ 9 }));
      check (actions.send (editor.id (), undo{}) == action_result::changed
             && !context.find (id));
      const auto before = editor.current ();
      const int used = _operate (panel.widget);
      check (used > 0);
      if (color)
        color ({ .2f, .4f, .1f });
      if (area)
        area ({});
      check (editor.current () == before);
      panel.unbind ();
      g_object_unref (panel.widget);
    }
}

// a receiver of another event can change the edit. the stack of panels hears
// of it only after every receiver has seen that event
static void
_stack (photograph &photo)
{
  auto image = std::make_shared<bound_image> (photo.store, photo.version,
                                              photo.events);
  auto &editor = image->document.editor;
  const instance_id id{ 8 };
  image->actions.send (
      editor.id (), add_instance{ { instance_id{ 7 }, exposure_settings{} } });
  image->actions.send (editor.id (),
                       add_instance{ { id, exposure_settings{} } });
  auto *window = GTK_WINDOW (gtk_window_new ());
  auto *box = GTK_BOX (gtk_box_new (GTK_ORIENTATION_VERTICAL, 0));
  gtk_window_set_child (window, GTK_WIDGET (box));
  {
    panel_stack panels (box, photo.store, image, photo.events, {}, 0,
                        editor_panels (), {});
    gtk_window_present (window);
    check (panels.focus (id));
    GtkCheckButton *enabled = nullptr;
    _each (GTK_WIDGET (box),
           [&] (GtkWidget *w)
             {
               const auto *field = gtk::attached<field_address> (w);
               if (field && field->id == id && field->key.empty ()
                   && GTK_IS_CHECK_BUTTON (w))
                 enabled = GTK_CHECK_BUTTON (w);
             });
    check (enabled);

    bool seen = false;
    const auto first = photo.events.subscribe (
        [&] (const edit_event &event)
          {
            if (std::holds_alternative<catalog_change> (event))
              image->actions.send (editor.id (), undo{});
          });
    const auto second = photo.events.subscribe (
        [&] (const edit_event &event)
          {
            if (!std::holds_alternative<catalog_change> (event))
              return;
            seen = true;
            const auto before = editor.current ();
            check (before->stack.size () == 1);
            check (!panels.menu (id) && !panels.reset (id));
            gtk_check_button_set_active (
                enabled, !gtk_check_button_get_active (enabled));
            check (editor.current () == before);
          });
    photo.events.publish (catalog_change{});
    check (seen && !panels.focus (id));
  }
  gtk_window_destroy (window);
}

int
main ()
{
  photograph photo;
  gtk_init ();
  _controls (photo);
  _stack (photo);
}
