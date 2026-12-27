/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "codecs/input.h"
#include "runtime/photo.h"
#include "ui/gui/presets.hpp"
#include "ui/gui/view_router.hpp"

#include <glib/gi18n.h>

namespace dt
{
namespace
{
struct clipboard
{
  version_id origin{};
  std::optional<edit_style> copy{};
};

clipboard &
_copied (desk &d)
{
  auto *existing = gtk::attached<clipboard> (d.window ());
  return existing ? *existing : gtk::attach<clipboard> (d.window ());
}

const setting<int> paste{
  "plugins/lighttable/copy_history", "pastemode", N_ ("mode"), 0, 0, 1
};

void
_copy (const action_call &call, bool selective)
{
  auto &d = call.host;
  auto source = source_parts (d, call.photos);
  auto done = [&d, id = call.photos.versions.front ()] (edit_style style)
    {
      _copied (d) = { id, std::move (style) };
      d.changed ();
    };
  if (selective)
    return select_parts (GTK_WIDGET (d.window ()), _ ("selective copy"),
                         std::move (source), true, done);
  std::set<instance_id> chosen;
  for (const auto &item : source.fragment->stack)
    if (!operation (item.params.name).unsafe_copy)
      chosen.insert (item.id);
  done (choose_parts (source, chosen));
}

void
_paste (const action_call &call, bool selective)
{
  auto &d = call.host;
  auto photos = call.photos;
  std::erase (photos.versions, _copied (d).origin);
  const auto targets = freeze_style_targets (d.store (), photos);
  const auto mode = paste_mode (d.settings ().get (paste));
  const auto &copy = _copied (d).copy.value ();
  if (selective)
    select_parts (GTK_WIDGET (d.window ()), _ ("selective paste"), copy, false,
                  [&d, targets, mode] (edit_style style)
                    { apply_parts (d, targets, style, mode); });
  else
    apply_parts (d, targets, copy, mode);
}

void
_reset (const action_call &call)
{
  auto &d = call.host;
  const auto targets = freeze_style_targets (d.store (), call.photos);
  confirm (
      GTK_WIDGET (d.window ()), _ ("discard history"),
      _ ("discard the history of the selected images?"),
      [&d, targets]
        {
          d.jobs ().start (
              _ ("discard history"),
              [file = d.store ().file (), targets] (std::stop_token stop,
                                                    job_progress &progress)
                {
                  auto store = catalog_store::read_only (file);
                  std::vector<reset_target> work;
                  for (const auto &version : targets)
                    {
                      check_canceled (stop);
                      auto input = resolve_source (store, version.source);
                      auto *source = std::get_if<resolved_source> (&input);
                      if (!source)
                        throw unavailable_original ();
                      work.push_back ({ version, initial_edit (decode_source (
                                                     source->source)) });
                      progress (work.size (), targets.size ());
                    }
                  return work;
                },
              [&d] (std::optional<std::vector<reset_target>> targets,
                    bool canceled) -> job_report
                {
                  if (canceled || !targets)
                    return { _ ("canceled") };
                  auto changed
                      = reset_edits (d.store (), d.events (), *targets);
                  if (!changed)
                    return { _ ("a photograph changed before reset"),
                             severity::error };
                  d.history ().record (std::move (*changed));
                  return { _ ("history discarded") };
                });
        });
}

std::vector<action_spec>
_actions ()
{
  std::vector<action_spec> actions;
  for (const auto copy : { true, false })
    for (const auto selective : { true, false })
      {
        const auto name = copy ? (selective ? "selective copy..." : "copy")
                               : (selective ? "selective paste..." : "paste");
        const auto label
            = copy ? (selective ? N_ ("selective copy...") : N_ ("copy"))
                   : (selective ? N_ ("selective paste...") : N_ ("paste"));
        const accelerator key{ guint (copy ? GDK_KEY_c : GDK_KEY_v),
                               selective ? GdkModifierType (GDK_CONTROL_MASK
                                                            | GDK_SHIFT_MASK)
                                         : GDK_CONTROL_MASK };
        actions.push_back ({ std::string ("copy_history/") + name,
                             label,
                             [=] (const action_call &call)
                               { (copy ? _copy : _paste) (call, selective); },
                             { "lighttable" },
                             { key },
                             {},
                             0,
                             [copy] (const action_call &call)
                               {
                                 const auto &ids = call.photos.versions;
                                 if (copy)
                                   return ids.size () == 1;
                                 const auto &source = _copied (call.host);
                                 return source.copy && !ids.empty ()
                                        && (ids.size () > 1
                                            || ids.front () != source.origin);
                               } });
      }
  actions.push_back ({ "copy_history/discard",
                       N_ ("discard history"),
                       _reset,
                       { "lighttable" },
                       {},
                       {},
                       0,
                       [] (const action_call &call)
                         { return !call.photos.versions.empty (); } });
  return actions;
}

panel_instance
_build (desk &d)
{
  auto *box = GTK_BOX (gtk_box_new (GTK_ORIENTATION_VERTICAL, 2));
  auto *grid = GTK_GRID (gtk_grid_new ());
  gtk_grid_set_column_homogeneous (grid, true);
  gtk_grid_set_column_spacing (grid, 2);
  gtk_grid_set_row_spacing (grid, 2);
  gtk_box_append (box, GTK_WIDGET (grid));
  auto links = std::make_shared<gtk::connections> ();
  std::vector<std::pair<GtkWidget *, action_list::handle>> buttons;
  for (const auto &spec : _actions ())
    {
      auto *button = gtk_button_new_with_label (_ (spec.label.c_str ()));
      links->push_back (gtk::connect (button, "clicked", [&d, name = spec.name]
                                        { d.run (name); }));
      gtk_grid_attach (grid, button, buttons.size () % 2, buttons.size () / 2,
                       buttons.size () == 4 ? 2 : 1, 1);
      buttons.emplace_back (button, d.actions ().find (spec.name));
    }
  auto *mode = bauhaus::chooser (
      _ ("mode"), { { 0, _ ("append") }, { 1, _ ("overwrite") } },
      d.settings ().get (paste),
      [&d] (int value) { d.settings ().set (paste, value); });
  gtk_box_append (box, mode);
  return { GTK_WIDGET (box), links,
           [&d, buttons]
             {
               const action_call call{ d, d.targets () };
               for (const auto &[button, action] : buttons)
                 gtk_widget_set_sensitive (button, action->enabled (call));
             },
           [&d]
             {
               _copied (d).copy.reset ();
               d.changed ();
             } };
}
}
namespace parts
{
extern const part copy_history{
  .panels
  = { { .name = "copy_history",
        .label = N_ ("history stack"),
        .views = { "lighttable" },
        .side = panel_side::right,
        .position = 20,
        .build = _build,
        .expanded = false,
        .help
        = "module-reference/utility-modules/lighttable/history-stack/" } },
  .actions = _actions ()
};
}
}
