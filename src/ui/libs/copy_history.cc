/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "catalog/portable.h"
#include "codecs/input.h"
#include "runtime/photo.h"
#include "session/prepare_import.h"
#include "ui/gui/presets.hpp"
#include "ui/gui/view_router.hpp"
#include "ui/libs/history.hpp"

#include <format>
#include <glib/gi18n.h>
#include <optional>

namespace dt
{
namespace
{
struct clipboard
{
  version_id origin;
  edit_style source;
  std::optional<part_selection> selection{};

  part_selection
  parts (bool selective) const
  {
    if (selection)
      return *selection;
    part_selection chosen{ .order = true };
    for (const auto &item : source.fragment->stack)
      if (selective || !operation (item.params.name).unsafe_copy)
        chosen.include.insert (item.id);
    return chosen;
  }
};

void
_clear (desk &d)
{
  gtk::detach<clipboard> (d.window ());
  d.changed ();
}

void
_copy (const action_call &call, bool selective)
{
  auto &d = call.host;
  try
    {
      auto source = source_parts (d, call.photos);
      if (source.fragment->stack.empty ())
        throw std::invalid_argument (_ ("no edits to copy"));
      const auto id = call.photos.versions.front ();
      if (selective)
        return select_parts (
            GTK_WIDGET (d.window ()), source, { .order = true }, false,
            [&d, id, source] (const part_selection &chosen, paste_mode)
              {
                select_style (source, chosen);
                gtk::attach<clipboard> (d.window (), id, source, chosen);
                d.changed ();
              });
      gtk::attach<clipboard> (d.window (), id, std::move (source));
      d.changed ();
    }
  catch (...)
    {
      _clear (d);
      throw;
    }
}

void
_paste (const action_call &call, bool selective)
{
  auto &d = call.host;
  const auto &copy = present (gtk::attached<clipboard> (d.window ()));
  const auto selection = copy.parts (selective);
  if (selection.include.empty ())
    return;
  auto photos = call.photos;
  std::erase (photos.versions, copy.origin);
  const auto targets = freeze_style_targets (d.store (), photos);
  if (selective)
    select_parts (GTK_WIDGET (d.window ()), copy.source, selection, true,
                  [&d, targets, copy] (const auto &chosen, paste_mode mode)
                    {
                      apply_parts (
                          d, targets,
                          std::array{ select_style (copy.source, chosen) },
                          mode);
                      gtk::attach<clipboard> (d.window (), copy.origin,
                                              copy.source, chosen);
                    });
  else
    apply_parts (d, targets,
                 std::array{ select_style (copy.source, selection) },
                 paste_mode::append);
}

void
_compress (const action_call &call)
{
  auto &d = call.host;
  auto change = compress_history (
      d.store (), d.events (), freeze_style_targets (d.store (), call.photos));
  if (!change)
    throw std::invalid_argument (
        _ ("a photograph changed before compression"));
  d.history ().record (std::move (*change));
}

void
_load (const action_call &call)
{
  auto &d = call.host;
  choose_files (
      GTK_WIDGET (d.window ()), file_choice::open,
      _ ("import snapshot as a new version"),
      [&d] (file_reply reply)
        {
          if (!reply.error.empty ())
            throw std::invalid_argument (reply.error);
          if (reply.paths.empty ())
            return;
          d.jobs ().start (
              _ ("import snapshot"),
              [file = d.store ().file (), path = reply.paths.front ()] (
                  std::stop_token stop, job_progress &)
                {
                  auto store = catalog_store::existing (file);
                  edit_events events;
                  check_canceled (stop);
                  return import_portable (store, events, path);
                },
              [&d] (std::optional<portable_import> imported,
                    bool) -> job_report
                {
                  if (!imported)
                    return { _ ("canceled") };
                  d.events ().publish (
                      catalog_change{ { imported->version } });
                  if (!imported->missing.empty ())
                    return { _ ("snapshot imported with offline originals"),
                             severity::warning };
                  return { _ ("snapshot imported as a new version") };
                });
        });
}

void
_write (const action_call &call)
{
  auto &d = call.host;
  const auto targets = freeze_style_targets (d.store (), call.photos);
  choose_files (
      GTK_WIDGET (d.window ()), file_choice::folder, _ ("write snapshots"),
      [&d, targets] (file_reply reply)
        {
          if (!reply.error.empty ())
            throw std::invalid_argument (reply.error);
          if (reply.paths.empty ())
            return;
          d.jobs ().start (
              _ ("write snapshots"),
              [file = d.store ().file (), folder = reply.paths.front (),
               targets] (std::stop_token stop, job_progress &progress)
                {
                  auto store = catalog_store::read_only (file);
                  std::size_t count = 0;
                  for (const auto &target : targets)
                    {
                      check_canceled (stop);
                      const auto source = version_location (store, target.id);
                      const auto name = std::format (
                          "{}-{}.dtsnapshot",
                          source ? source->filename ().string () : "photo",
                          target.id.value);
                      export_portable (folder / name, store, target,
                                       portable_originals::reference);
                      progress (++count, targets.size ());
                    }
                  return count;
                },
              [] (std::optional<std::size_t> count, bool) -> job_report
                {
                  return { count ? _ ("snapshots written") : _ ("canceled") };
                });
        });
}

void
_reset (const action_call &call)
{
  auto &d = call.host;
  const auto targets = freeze_style_targets (d.store (), call.photos);
  auto discard = [&d, targets]
    {
      d.jobs ()
          .start (
              _ ("discard history"),
              [file = d.store ().file (), targets] (std::stop_token stop,
                                                    job_progress &progress)
                {
                  auto store = catalog_store::read_only (file);
                  import_assets assets{ &store };
                  std::vector<reset_target> work;
                  for (const auto &version : targets)
                    {
                      check_canceled (stop);
                      auto input = resolve_source (store, version.source);
                      auto *source = std::get_if<resolved_source> (&input);
                      if (!source)
                        throw unavailable_original ();
                      auto decoded = decode_source (source->source);
                      auto &target = work.emplace_back (
                          version, initial_edit (decoded));
                      target.original = geometry_of (original_frame (decoded));
                      target.prepared
                          = defaults_for (std::move (decoded.facts));
                      assets.prepare (target.prepared, target.defaults,
                                      read_metadata (store, version.source),
                                      target.original);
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
    };
  if (!d.settings ().get (ask_discard))
    return discard ();
  confirm (GTK_WIDGET (d.window ()), _ ("discard history"),
           _ ("discard the history of the selected images?"), discard);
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
                                 const auto *source
                                     = gtk::attached<clipboard> (
                                         call.host.window ());
                                 return source && !ids.empty ()
                                        && (ids.size () > 1
                                            || ids.front () != source->origin);
                               } });
      }
  const auto selected = [] (const action_call &call)
    { return !call.photos.versions.empty (); };
  actions.push_back ({ "copy_history/compress",
                       N_ ("compress history"),
                       _compress,
                       { "lighttable" },
                       {},
                       {},
                       0,
                       selected });
  actions.push_back ({ "copy_history/discard",
                       N_ ("discard history"),
                       _reset,
                       { "lighttable" },
                       {},
                       {},
                       0,
                       selected });
  actions.push_back ({ "copy_history/load",
                       N_ ("load snapshot..."),
                       _load,
                       { "lighttable" },
                       {},
                       {},
                       0,
                       selected });
  actions.push_back ({ "copy_history/write",
                       N_ ("write snapshots"),
                       _write,
                       { "lighttable" },
                       {},
                       {},
                       0,
                       selected });
  return actions;
}

panel_instance
_build (desk &d)
{
  auto *grid = GTK_GRID (gtk_grid_new ());
  gtk_grid_set_column_homogeneous (grid, true);
  gtk_grid_set_column_spacing (grid, 2);
  gtk_grid_set_row_spacing (grid, 2);
  auto links = std::make_shared<gtk::connections> ();
  std::vector<std::pair<GtkWidget *, action_list::handle>> buttons;
  constexpr std::array<std::pair<const char *, const char *>, 8> controls{
    { { "selective copy...",
        N_ ("choose which modules to copy from the source image") },
      { "copy", N_ ("copy history stack of\nfirst selected image") },
      { "selective paste...",
        N_ ("choose which modules to paste to the target image(s)") },
      { "paste", N_ ("paste history stack to\nall selected images") },
      { "compress", N_ ("compress history stack of\nall selected images") },
      { "discard", N_ ("discard history stack of\nall selected images") },
      { "load", N_ ("import a portable snapshot as a new version") },
      { "write",
        N_ ("write edits and metadata without embedding the originals") } }
  };
  for (const auto &[key, tip] : controls)
    {
      const auto action
          = d.actions ().find (std::string ("copy_history/") + key);
      auto *button = gtk_button_new_with_label (_ (action->label.c_str ()));
      gtk_label_set_ellipsize (
          GTK_LABEL (gtk_button_get_child (GTK_BUTTON (button))),
          PANGO_ELLIPSIZE_END);
      gtk_widget_set_tooltip_text (button, _ (tip));
      links->push_back (gtk::connect (
          button, "clicked", [&d, name = action->name] { d.run (name); }));
      gtk_grid_attach (grid, button, buttons.size () % 2, buttons.size () / 2,
                       1, 1);
      buttons.emplace_back (button, action);
    }
  return { GTK_WIDGET (grid), links,
           [&d, buttons]
             {
               const action_call call{ d, d.targets () };
               for (const auto &[button, action] : buttons)
                 gtk_widget_set_sensitive (button, action->enabled (call));
             },
           [&d] { _clear (d); } };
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
        .resettable = true,
        .help
        = "module-reference/utility-modules/lighttable/history-stack/" } },
  .actions = _actions (),
  .settings = { { "copy_history", N_ ("history stack"), { &ask_discard } } }
};
}
}
