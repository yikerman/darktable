/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ui/libs/file_jobs.hpp"
#include "ui/gui/desktop/transfer.h"
#include "ui/gui/import_metadata.hpp"
#include "ui/gui/metadata_tags.hpp"
#include "ui/gui/preferences.hpp"
#include "ui/gui/preferences_dialogs.hpp"
#include "ui/libs/camera.hpp"
#include "ui/libs/collect.hpp"
#include "ui/libs/share_panel.hpp"
#include "ui/views/darkroom.hpp"

#include <algorithm>
#include <glib/gi18n.h>
#include <ranges>

namespace dt
{
namespace
{
struct dropped_files
{
  gtk::weak<GtkWidget> surface;
  std::uint64_t revision;
  std::vector<collection_rule> rules;
};

void
_import_files (desk &owner, std::vector<std::filesystem::path> files,
               const import_options &settings, bool edit_single,
               std::optional<dropped_files> drop = {})
{
  if (files.empty ())
    return;
  const bool open = edit_single && files.size () == 1;
  const bool launch
      = open && settings.selected.empty () && owner.loading_original ();
  struct imported
  {
    std::vector<version_id> ids;
    std::optional<catalog_change> notice;
    import_result batch;
  };
  owner.jobs ().start (
      _ ("import photographs"),
      [files = std::move (files), settings,
       database = owner.store ().file ()] (std::stop_token stop,
                                           job_progress &progress)
        {
          auto catalog = catalog_store::existing (database);
          imported result;
          result.batch = prepare_imports (files, settings, stop,
                                          std::ref (progress), &catalog);
          check_canceled (stop);
          edit_events events;
          auto subscription = events.subscribe (
              [&] (const edit_event &event)
                { result.notice = std::get<catalog_change> (event); });
          result.ids = import_photos (catalog, events, result.batch.photos);
          return result;
        },
      [&owner, open, launch, browser = !settings.selected.empty (),
       drop = std::move (drop)] (std::optional<imported> result,
                                 bool canceled) -> job_report
        {
          if (!owner.window ())
            return {};
          bool edit = open && !canceled && result && result->ids.size () == 1;
          if (launch)
            {
              auto collection = collections::session (owner);
              if (!owner.loading_original () || owner.view () != "lighttable"
                  || collection->loading)
                edit = false;
              else
                {
                  std::optional<desk::opening> accepted;
                  if (edit)
                    accepted = desk::opening{ owner.opened ().initial->roll };
                  collection->restore (accepted);
                  owner.restore_selection ();
                }
            }
          if (!result)
            return { _ ("import canceled - completed copies are kept") };
          const auto &ids = result->ids;
          auto *batch = &result->batch;
          if (result->notice)
            owner.events ().publish (std::move (*result->notice));
          if (drop && !canceled && !ids.empty () && drop->surface
              && gtk_widget_get_mapped (drop->surface.get ()))
            {
              auto collection = collections::session (owner);
              if (collection->navigation_revision == drop->revision
                  && collection->current ().rules == drop->rules)
                collection->follow_rolls (batch->input_rolls,
                                          drop->surface.get (),
                                          batch->imported_directory);
            }
          if (browser && !ids.empty () && !canceled && owner.window ())
            {
              auto q = owner.browse ().filter ();
              collections::reset_filters (q);
              std::set<std::filesystem::path> folders;
              for (const auto &photo : batch->photos)
                folders.insert (photo.location.parent_path ());
              q.rules.clear ();
              for (const auto &path : folders)
                q.rules.push_back (
                    { collection_test{ collection_property::film_roll,
                                       comparison::equal, path.string () },
                      rule_join::unite });
              if (open)
                owner.filter (std::move (q));
              else
                collections::session (owner)->apply (std::move (q));
            }
          job_report report;
          for (const auto &photo : batch->photos)
            report.details.push_back (std::string (_ ("imported")) + " - "
                                      + photo.location.string ());
          for (auto &failure : batch->failures)
            report.details.push_back (std::move (failure));
          if (!batch->failures.empty ())
            {
              report.level = severity::warning;
              report.summary = _ ("some files could not be imported");
            }
          else
            {
              g_autofree char *text = g_strdup_printf (
                  ngettext ("%zu photograph imported",
                            "%zu photographs imported", ids.size ()),
                  ids.size ());
              report.summary
                  = ids.empty () ? _ ("no photographs found") : text;
            }
          if (edit)
            {
              const auto id = ids.front ();
              auto &browse = owner.browse ();
              if (!launch || browse.position (id))
                owner.open (id);
              else
                {
                  // a named original can be outside the restored filter
                  browse.focus_edit (
                      id,
                      batch->photos.front ().location.filename ().string ());
                  if (!owner.show ("darkroom"))
                    browse.leave_editor ();
                }
            }
          return report;
        },
      launch ? job_scope::catalog : job_scope::window, job_kind::import);
}
}

void
import_files (desk &owner, std::vector<std::filesystem::path> files,
              const import_options &settings, bool edit_single)
{
  _import_files (owner, std::move (files), settings, edit_single);
}

void
import_drop (desk &owner, std::vector<std::filesystem::path> files,
             GtkWidget *surface)
{
  const auto collection = collections::session (owner);
  _import_files (owner, std::move (files), import_defaults (owner.settings ()),
                 false,
                 dropped_files{ surface, ++collection->navigation_revision,
                                collection->current ().rules });
}

void
import_files (desk &owner, std::vector<std::filesystem::path> files,
              bool edit_single)
{
  import_files (owner, std::move (files), import_defaults (owner.settings ()),
                edit_single);
}

static std::string
_outcome (const batch_outcome &outcome)
{
  const auto &file = outcome.file;
  std::string text = !file                                    ? _ ("canceled")
                     : file->status == file_status::delivered ? _ ("delivered")
                     : file->status == file_status::skipped   ? _ ("skipped")
                     : file->status == file_status::unknown
                         ? _ ("delivery unknown")
                         : _ ("failed");
  text += " - " + outcome.path.string ();
  if (file && !file->message.empty ())
    text += " - " + file->message;
  return text;
}

namespace
{
constexpr const char *export_group = "plugins/lighttable/export";
const setting<bool> ask_replace{ export_group, "ask_before_export_overwrite",
                                 N_ ("ask before exporting in overwrite mode"),
                                 true };

void
_submit (desk &owner, const browse_targets &targets,
         const std::shared_ptr<bound_image> &live,
         std::vector<export_settings> settings, bool sidecars = false)
{
  const auto filters = preferred_filters (owner.settings ());
  bool ask = false;
  for (auto &s : settings)
    {
      s.delivery.filters = filters;
      labels::filter_metadata (owner.settings (), s);
      if (!s.omit_hierarchy)
        s.omit_hierarchy = owner.settings ().get (labels::omit_hierarchy);
      ask |= s.conflict == export_conflict::replace
             || s.conflict == export_conflict::newer;
      if (!sidecars && settings.size () > 1
          && s.destination != export_destination::disk)
        throw std::invalid_argument (
            _ ("choose disk presets for multi-preset export"));
    }
  std::optional<live_export> active;
  if (live)
    active.emplace (live->document.version ().id,
                    live->document.editor.accepted (),
                    live->document.resources);
  const auto where
      = sidecars ? export_destination::disk : settings.front ().destination;
  struct exported_files
  {
    std::vector<batch_outcome> outcomes{};
    std::vector<bool> clipboard{};
    std::optional<photo_batch> share{};
  };
  auto prepare = [catalog = owner.store ().file (), engine = owner.engine (),
                  active = std::move (active), ids = targets.versions,
                  settings = std::move (settings), where,
                  sidecars] (std::stop_token stop, job_progress &progress)
    {
      check_canceled (stop);
      auto batches = [&]
        {
          auto store = catalog_store::read_only (catalog);
          return capture_exports (store, ids, settings,
                                  active ? &*active : nullptr, sidecars, stop);
        }();
      check_canceled (stop);
      exported_files result;
      for (std::size_t i = 0; i < batches.size (); ++i)
        {
          batches[i].execution = engine;
          result.clipboard.insert (result.clipboard.end (),
                                   batches[i].items.size (),
                                   settings[i].clipboard && !sidecars);
        }
      if (where == export_destination::disk)
        result.outcomes = run_exports (batches, stop, std::ref (progress));
      else
        result.share = std::move (batches.front ());
      return result;
    };
  auto finish
      = [&owner, sidecars, where] (std::optional<exported_files> result,
                                   bool canceled) -> job_report
    {
      if (!result || (canceled && result->share))
        return { _ ("export canceled") };
      if (result->share)
        {
          share::show (owner.window (), owner.workers (),
                       owner.opened ().catalog, std::move (*result->share), {},
                       share::desktop_keyring (), where);
          return { _ ("photographs ready to share") };
        }
      job_report report;
      local_files copy;
      std::vector<version_id> exported;
      for (const auto &[item, clipboard] :
           std::views::zip (result->outcomes, result->clipboard))
        {
          report.details.push_back (_outcome (item));
          if (!item.file)
            continue;
          if (item.file->status == file_status::delivered)
            {
              exported.push_back (item.version);
              if (clipboard)
                copy.push_back (item.path);
            }
          else if (item.file->status != file_status::skipped)
            report.level = severity::warning;
        }
      if (!sidecars && !exported.empty ())
        record_delivery (owner.store (), owner.events (), exported,
                         delivery::exported);
      if (!canceled && !copy.empty () && owner.window ()
          && !copy_export (GTK_WIDGET (owner.window ()), copy))
        report.details.push_back (_ ("could not copy files to clipboard"));
      report.summary = std::to_string (exported.size ()) + " / "
                       + std::to_string (result->outcomes.size ()) + " "
                       + _ ("delivered");
      return report;
    };
  auto start
      = [&owner, prepare = std::move (prepare), finish, sidecars] () mutable
    {
      owner.jobs ().start (sidecars ? _ ("write XMP sidecars")
                                    : _ ("export photographs"),
                           std::move (prepare), finish, job_scope::catalog);
    };
  if (ask && !sidecars && owner.settings ().get (ask_replace))
    confirm (GTK_WIDGET (owner.window ()), _ ("overwrite existing files?"),
             _ ("export will replace existing files"), std::move (start));
  else
    start ();
}
}

static panel_instance
_files_buttons (desk &owner, const char *name, const char *label,
                const char *other, const char *second)
{
  auto *row = GTK_BOX (gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 3));
  auto links = std::make_shared<gtk::connections> ();
  const auto append = [&] (const char *action, const char *text)
    {
      auto *button = gtk_button_new_with_label (text);
      gtk_widget_set_hexpand (button, true);
      gtk_box_append (row, button);
      links->push_back (gtk::connect (button, "clicked", [&owner, action]
                                        { owner.run (action); }));
    };
  append (name, label);
  append (other, second);
  return { .widget = GTK_WIDGET (row),
           .owner = links,
           .update = [&owner, name, row]
             {
               auto action = owner.actions ().find (name);
               gtk_widget_set_sensitive (
                   GTK_WIDGET (row),
                   action
                       && (!action->enabled
                           || action->enabled ({ owner, owner.targets () })));
             } };
}

namespace
{
std::string
_stored (desk &d)
{
  return d.settings ().text (export_group, "current");
}

export_settings
_options (desk &d)
{
  const auto saved = _stored (d);
  return saved.empty () ? default_export () : decode_export (saved);
}

struct export_panel
{
  desk &d;
  GtkBox *body, *list;
  export_reader read{};
  std::string saved{};
  std::map<std::string, std::string> presets{};
  std::map<std::string, GtkCheckButton *> rows{};
  GtkWidget *send, *multiple;
  std::vector<std::string> styles{};
  std::weak_ptr<export_panel> weak{};

  void
  apply (const export_settings &value)
  {
    while (auto *child = gtk_widget_get_first_child (GTK_WIDGET (body)))
      gtk_box_remove (body, child);
    read = export_controls (
        body, value, d.settings ().get (files::allow_lab_output), styles,
        d.workers (), files::profiles_for (d.window ()),
        [self = weak]
          {
            if (const auto panel = self.lock ())
              try
                {
                  panel->save ();
                }
              catch (const std::invalid_argument &)
                { /* incomplete entry */
                }
          });
    save ();
  }

  void
  save ()
  {
    saved = encode_export (read ());
    d.settings ().set_text (export_group, "current", saved);
  }

  void
  update ()
  {
    auto names = style_names (d.store ());
    if (!read || saved != _stored (d) || names != styles)
      {
        styles = std::move (names);
        apply (_options (d));
      }
    auto available = saved_settings (d.store (), "export");
    if (available != presets)
      {
        presets = std::move (available);
        rows.clear ();
        while (auto *child = gtk_widget_get_first_child (GTK_WIDGET (list)))
          gtk_box_remove (list, child);
        for (const auto &[name, value] : presets)
          {
            g_autofree char *key
                = g_uri_escape_string (name.c_str (), nullptr, false);
            auto *row = files::toggle (list, name.c_str (),
                                       d.settings ().text ("export/batch", key)
                                           == "1");
            rows.emplace (name, row);
            gtk::on (
                row, "toggled",
                [self = weak, k = std::string (key)] (GtkCheckButton *control)
                  {
                    if (auto panel = self.lock ())
                      {
                        panel->d.settings ().set_text (
                            "export/batch", k,
                            files::read (control) ? "1" : "0");
                        panel->sensitivity ();
                      }
                  });
          }
      }
    sensitivity ();
  }

  void
  sensitivity ()
  {
    const bool photos = !d.targets ().versions.empty ();
    gtk_widget_set_sensitive (send, photos);
    gtk_widget_set_sensitive (
        multiple,
        photos
            && std::ranges::any_of (rows, [] (const auto &entry)
                                      { return files::read (entry.second); }));
  }

  void
  batch ()
  {
    std::vector<export_settings> settings;
    for (const auto &[name, control] : rows)
      if (files::read (control))
        settings.push_back (decode_export (presets.at (name)));
    _submit (d, d.targets (), d.editor () ? d.editor ()->current () : nullptr,
             std::move (settings));
  }
};

export_settings
_current (desk &d)
{
  if (auto *w
      = d.panels ().widget (d.editor () ? "darkroom_export" : "export"))
    if (auto *active = gtk::attached<std::weak_ptr<export_panel>> (w))
      if (auto panel = active->lock (); panel && panel->saved == _stored (d))
        return panel->read ();
  return _options (d);
}

panel_instance
_export_panel (desk &d)
{
  auto *box = GTK_BOX (gtk_box_new (GTK_ORIENTATION_VERTICAL, 3));
  files::compact (box, true);
  auto *body = GTK_BOX (gtk_box_new (GTK_ORIENTATION_VERTICAL, 3));
  gtk_box_append (box, GTK_WIDGET (body));
  auto *send = gtk_button_new_with_label (_ ("export"));
  gtk_box_append (box, send);
  auto *batch = files::group (box, _ ("multi-preset export"));
  auto *list = GTK_BOX (gtk_box_new (GTK_ORIENTATION_VERTICAL, 2));
  gtk_box_append (batch, GTK_WIDGET (list));
  auto state = std::make_shared<export_panel> (d, body, list);
  state->weak = state;
  state->send = send;
  gtk::on (send, "clicked",
           [weak = state->weak]
             {
               if (const auto panel = weak.lock ())
                 panel->d.run ("export");
             });
  state->multiple = files::button (batch, _ ("start batch export"),
                                   [weak = state->weak]
                                     {
                                       if (auto panel = weak.lock ())
                                         panel->batch ();
                                     });
  files::button (box, _ ("write XMP sidecars"),
                 [weak = state->weak]
                   {
                     if (const auto panel = weak.lock ())
                       panel->d.run ("export/xmp");
                   });
  files::button (box, _ ("export settings..."),
                 [weak = state->weak]
                   {
                     if (const auto panel = weak.lock ())
                       panel->d.run ("export/options");
                   });
  gtk::attach<std::weak_ptr<export_panel>> (box, state);
  state->update ();
  return { .widget = GTK_WIDGET (box),
           .owner = state,
           .update = [state] { state->update (); },
           .reset = [state] { state->apply (default_export ()); },
           .presets
           = { "export", [state] { return encode_export (state->read ()); },
               [state] (const std::string &json)
                 { state->apply (decode_export (json)); } } };
}
}

static action_spec
_import_action (bool copy)
{
  return {
    copy ? "import/copy" : "import",
    copy ? N_ ("copy & import...") : N_ ("add to library..."),
    [copy] (const action_call &c) { show_import (c.host, copy); },
    { "lighttable" },
    copy ? std::vector<accelerator>{ { GDK_KEY_i,
                                       GdkModifierType (GDK_CONTROL_MASK
                                                        | GDK_SHIFT_MASK) } }
         : std::vector<accelerator>{}
  };
}

namespace parts
{
extern const part import{
  .panels
  = { { .name = "import",
        .label = N_ ("import"),
        .views = { "lighttable" },
        .side = panel_side::left,
        .position = 0,
        .build =
            [] (desk &d)
          {
            auto panel
                = _files_buttons (d, "import", _ ("add to library..."),
                                  "import/copy", _ ("copy & import..."));
            auto *box = GTK_BOX (gtk_box_new (GTK_ORIENTATION_VERTICAL, 6));
            gtk_box_append (box, panel.widget);
            panel.widget = GTK_WIDGET (box);
            attach_cameras (d, box);
            import_parameters (d, panel);
            return panel;
          },
        .expanded = false,
        .resettable = true,
        .help = "module-reference/utility-modules/lighttable/import/" } },
  .actions = { _import_action (false), _import_action (true) }
};
}

namespace parts
{
extern const part file_export{
  .panels = { { .name = "export",
                .label = N_ ("export"),
                .views = { "lighttable" },
                .side = panel_side::right,
                .position = 100,
                .build = _export_panel,
                .expanded = false,
                .resettable = true,
                .help = "module-reference/utility-modules/shared/export/" },
              { .name = "darkroom_export",
                .label = N_ ("export"),
                .views = { "darkroom" },
                .side = panel_side::left,
                .position = 300,
                .build = _export_panel,
                .expanded = false,
                .resettable = true,
                .help = "module-reference/utility-modules/shared/export/" } },
  .actions
  = { { "export",
        N_ ("export"),
        [] (const action_call &c)
          {
            _submit (c.host, c.photos,
                     c.host.editor () ? c.host.editor ()->current () : nullptr,
                     { _current (c.host) });
          },
        { "lighttable", "darkroom" },
        { { GDK_KEY_e, GDK_CONTROL_MASK } },
        {},
        20,
        [] (const action_call &c) { return !c.photos.versions.empty (); } },
      { "export/xmp",
        N_ ("write XMP sidecars"),
        [] (const action_call &c)
          {
            _submit (c.host, c.photos, nullptr, { _current (c.host) }, true);
          },
        { "lighttable", "darkroom" },
        {},
        action_place::menu,
        21,
        [] (const action_call &c) { return !c.photos.versions.empty (); } },
      { "export/options",
        N_ ("export settings"),
        [] (const action_call &c)
          {
            auto &d = c.host;
            files::form dialog (d.window (), _ ("export photographs"));
            auto read
                = export_controls (dialog.body, _current (d),
                                   d.settings ().get (files::allow_lab_output),
                                   style_names (d.store ()), d.workers (),
                                   files::profiles_for (d.window ()));
            dialog.accept (
                _ ("export"),
                [&d, read,
                 live = d.editor () ? d.editor ()->current () : nullptr,
                 targets = c.photos]
                  {
                    auto options = read ();
                    _submit (d, targets, live, { options });
                    if (options.destination == export_destination::disk)
                      {
                        d.settings ().set_text (export_group, "current",
                                                encode_export (options));
                        d.changed ();
                      }
                  });
          },
        { "lighttable", "darkroom" },
        {},
        action_place::menu,
        20,
        [] (const action_call &c) { return !c.photos.versions.empty (); } } },
  .settings = { { "export", N_ ("export"), { &ask_replace } } }
};
}
}
