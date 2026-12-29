/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ops/atrous/settings.h"
#include "ops/toneequal/settings.h"
#include "tests/unit/DESK/steps.h"
#include "tests/unit/INPUT/fixtures.h"
#include "tests/unit/support/profile.h"
#include "ui/gui/shortcuts.hpp"
#include "ui/libs/file_jobs.hpp"

#include <cmath>

using namespace dt;
using namespace dt::cases;
using namespace dt::ops;
using inputs::kind;
using inputs::phase;

namespace
{
using effect = shortcut_effect;
constexpr inputs::control axis{ kind::axis, 0 }, knob{ kind::knob, 7 };
const shortcut_set bindings{
  { { kind::key, GDK_KEY_F5 },
    { "graph/radius", "atrous", effect::up, 0, 5 } },
  { { kind::key, GDK_KEY_F6 },
    { "graph/coarse", "atrous", effect::boost, 0, 10 } },
  { { kind::key, GDK_KEY_F7 },
    { "graph/coarse", "atrous", effect::raise, 0, 5 } },
  { { kind::key, GDK_KEY_F8 },
    { "graph/coarse", "atrous", effect::right, 0, 10 } },
  { { kind::key, GDK_KEY_F9 }, { "noise", "toneequal", effect::up } },
  { { kind::key, GDK_KEY_F10 }, { "speculars", "toneequal", effect::down } },
  { axis, { "graph/finest", "atrous", effect::reduce } },
  { knob, { "graph/coarsest", "atrous", effect::boost } }
};

void
_check_graph (desk &d)
{
  auto &room = *d.editor ();
  check (room.add_operation ("atrous"));
  auto &editor = room.current ()->document.editor;
  const auto id = present (shortcuts::resolve (d, bindings.front ().target));
  const auto read = [&]
    {
      return present (find_instance (*editor.current (), id))
          .params.as<atrous_settings> ();
    };
  auto *panels = room.panels ();
  check (panels->focus (id));
  auto *area = panels->field (id, "graph");
  check (area
         && present (shortcuts::pointed (d, area)).name == "graph/radius");
  check (gtk_widget_grab_focus (room.canvas ()));
  const auto root = editor.current ();
  const auto size = editor.revisions ().size ();
  send ("windowfocus --sync key F5");
  wait ([&] { return shortcut_feedback (d, "radius +0.25"); });
  check (editor.current () == root && !editor.dragging ());
  send ("key F6 key F7 key F8");
  wait ([&] { return read ().luma.x[2] > .43f && !editor.dragging (); });
  const auto p = read ();
  check (editor.revisions ().size () == size + 3);
  check (std::abs (p.luma.x[2] - .4398) < 1e-6 && p.luma.x == p.luma_noise.x);
  for (int i = 0; i < 6; ++i)
    {
      const auto weight = std::exp (-std::pow ((i - 2) * .2 / .25, 2));
      check (std::abs (p.luma.y[i] - (.5 + .1 * weight)) < 1e-6);
      check (std::abs (p.luma_noise.y[i] - .05 * weight) < 1e-6);
    }
  check (d.run ("undo") && read ().luma.x[2] == .4f);
  check (d.run ("undo") && read ().luma_noise.y[2] == 0);
  check (d.run ("undo") && editor.current () == root);

  const auto ctl = shortcuts::service (d);
  check (ctl->dispatch ({ axis, phase::move, 5 }));
  check (ctl->dispatch ({ axis, phase::move, -2 }));
  check (editor.dragging () && editor.accepted () == root);
  check (ctl->dispatch ({ axis, phase::release }));
  check (std::abs (read ().luma.y.back () - .47f) < 1e-6);
  check (d.run ("undo") && editor.current () == root);
  check (ctl->dispatch ({ knob, phase::move, 1 }));
  check (ctl->dispatch ({ knob, phase::move, 2 }));
  wait ([&] { return !editor.dragging (); });
  check (std::abs (read ().luma.y.front () - .53f) < 1e-6);
  check (d.run ("undo") && editor.current () == root);
  check (ctl->dispatch ({ axis, phase::move, 1 }));
  ctl->unplug (kind::pad, 0);
  check (!editor.dragging () && editor.current () == root);

  shortcuts::store (
      d, d.actions ().assign ({ { kind::key, GDK_KEY_F7 },
                                { "graph/fine", "atrous", effect::reset } }));
  const inputs::control shift{ kind::key, GDK_KEY_F7, 0, GDK_SHIFT_MASK };
  check (!ctl->dispatch ({ shift, phase::press }));
  d.settings ().set_text ("accel", "enable_fallbacks", "1");
  check (!ctl->dispatch (
      { { kind::key, GDK_KEY_F6, 0, GDK_SHIFT_MASK }, phase::press }));
  send ("key shift+F7 key ctrl+F7");
  wait ([&] { return read ().luma.x[3] > .603f && !editor.dragging (); });
  check (read ().luma_noise.y[3] == .01f && read ().luma.y[3] == .5f);
  check (d.run ("undo") && d.run ("undo") && editor.current () == root);
  d.settings ().set_text ("accel", "enable_fallbacks", "0");

  auto *tabs = GTK_NOTEBOOK (gtk_widget_get_prev_sibling (area));
  gtk_notebook_set_current_page (tabs, 1);
  const auto adjust = [&] (const char *key, effect action, double steps = 1)
    {
      shortcuts::store (
          d, d.actions ().assign ({ axis, { key, "atrous", action } }));
      check (ctl->dispatch ({ axis, phase::move, steps }));
      check (ctl->dispatch ({ axis, phase::release }));
    };
  adjust ("graph/radius", effect::bottom);
  adjust ("graph/fine", effect::raise, 10);
  check (read ().chroma_noise.y[3] == .1f
         && read ().chroma_noise.y[2] < 1e-8f);
  adjust ("graph/fine", effect::lower, 5);
  check (read ().chroma_noise.y[3] == .05f);
  adjust ("graph/fine", effect::boost);
  adjust ("graph/fine", effect::left, 1000);
  check (read ().chroma.x[3] == .4f + .001f
         && read ().chroma.x == read ().chroma_noise.x);
  adjust ("graph/fine", effect::reset);
  check (read ().chroma.y[3] == .5f && read ().chroma_noise.y[3] == 0
         && read ().chroma.x[3] == .4f + .001f);
  const auto fixed = editor.current ();
  adjust ("graph/finest", effect::left);
  adjust ("graph/coarsest", effect::right);
  adjust ("graph/radius", effect::top);
  check (editor.current () == fixed && shortcut_feedback (d, "radius +1.00"));
  adjust ("graph/radius", effect::reset);
  adjust ("graph/radius", effect::down);
  check (editor.current () == fixed && shortcut_feedback (d, "radius +0.15"));

  gtk_notebook_set_current_page (tabs, 2);
  adjust ("graph/finer", effect::raise, 3);
  check (read ().edges.y[4] == .53f);
  adjust ("graph/coarser", effect::reduce);
  check (read ().edges.y[1] < .5f);
  check (read ().luma == atrous_curve{});
}

void
_check_tone (desk &d)
{
  auto &room = *d.editor ();
  check (room.add_operation ("toneequal"));
  auto &editor = room.current ()->document.editor;
  const auto root = editor.current ();
  const auto id = present (shortcuts::resolve (d, bindings[4].target));
  const auto bands = [&]
    {
      return present (find_instance (*editor.current (), id))
          .params.as<toneequal_settings> ()
          .bands;
    };
  check (room.panels ()->focus (id));
  check (gtk_widget_grab_focus (room.canvas ()));
  send ("key F9 key F10");
  wait ([&] { return bands ().back () == -.01f && !editor.dragging (); });
  check (bands () == std::array<float, 9>{ .01f, 0, 0, 0, 0, 0, 0, 0, -.01f });
  check (d.run ("undo") && bands ().front () == .01f && bands ().back () == 0);
  check (d.run ("undo") && editor.current () == root);
  const auto ctl = shortcuts::service (d);
  for (const auto &target : { bindings[4].target, bindings[5].target })
    {
      shortcuts::store (d, { { axis, target } });
      check (ctl->dispatch ({ axis, phase::move, 2 }));
      check (ctl->dispatch ({ axis, phase::move, 3 }));
      check (editor.accepted () == root);
      check (ctl->dispatch ({ axis, phase::release }));
      check (target.name == "noise" ? bands ().front () == .05f
                                    : bands ().back () == -.05f);
      check (d.run ("undo") && editor.current () == root);
    }
}
}

int
main ()
{
  profile paths;
  gtk_init ();
  g_set_prgname ("darktable");
  g_set_application_name ("darktable");
  auto *app = gtk_application_new ("org.darktable.test.graph",
                                   G_APPLICATION_NON_UNIQUE);
  check (g_application_register (G_APPLICATION (app), nullptr, nullptr));
  {
    desktop d (app, paths.database);
    check (shortcuts::effects_for ({ "graph/coarse", "atrous" }).size () == 7);
    check (shortcuts::effects_for ({ "graph/missing", "atrous" }).empty ());
    for (const auto &s : d.actions ().bindings ())
      check (s.target.operation != "atrous"
             && s.target.operation != "toneequal");
    shortcuts::store (d, bindings);
    const auto file = paths.home / "a.tif";
    write_chart (file);
    import_files (d, { file });
    wait ([&] { return !d.busy () && d.browse ().size () == 1; }, 10);
    check (d.open (d.browse ().page (0, 1).rows.front ().id));
    wait ([&] { return d.editor () && d.editor ()->current () && !d.busy (); },
          10);
    _check_graph (d);
    _check_tone (d);
    shortcuts::store (d, bindings);
    d.settings ().save ();
  }
  {
    desktop d (app, paths.database);
    check (d.actions ().changes () == bindings);
    shortcuts::show_editor (d, bindings[1].target);
    wait ([] { return window ("shortcuts"); });
    auto *dialog = GTK_WIDGET (window ("shortcuts"));
    check (find (dialog,
                 [] (GtkWidget *w)
                   {
                     return GTK_IS_DROP_DOWN (w)
                            && g_list_model_get_n_items (
                                   gtk_drop_down_get_model (GTK_DROP_DOWN (w)))
                                   == 7
                            && gtk_drop_down_get_selected (GTK_DROP_DOWN (w))
                                   == 1;
                   }));
    click (dialog, "close");
    wait ([] { return !window ("shortcuts"); });
  }
  g_object_unref (app);
}
