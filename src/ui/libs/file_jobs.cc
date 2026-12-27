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
#include "ui/libs/camera.hpp"
#include "ui/libs/share_panel.hpp"
#include "ui/views/darkroom.hpp"

#include <format>
#include <glib/gi18n.h>

namespace dt
{
void
import_files (desk &owner, std::vector<std::filesystem::path> files,
              const import_options &settings, bool edit_single)
{
  if (files.empty ())
    return;
  const bool open = edit_single && files.size () == 1;
  owner.jobs ().start (
      _ ("import photographs"),
      [files = std::move (files), settings] (std::stop_token stop,
                                             job_progress &progress)
        {
          return prepare_imports (files, settings, stop, std::ref (progress));
        },
      [&owner, open] (std::optional<import_result> batch,
                      bool canceled) -> job_report
        {
          // until here nothing is in the catalog
          if (canceled || !batch)
            return { _ ("import canceled - completed copies are kept") };
          const auto ids
              = import_photos (owner.store (), owner.events (), batch->photos);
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
          if (open && ids.size () == 1)
            owner.open (ids.front ());
          return report;
        });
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

static batch_outcome
_deliver (photo_export item, const photo_batch &batch, bool beside_original,
          std::stop_token stop)
{
  const auto path = item.output.path;
  for (unsigned number = 0;; ++number)
    {
      if (stop.stop_requested ())
        return { item.version, path };
      if (number)
        item.output.path = path.parent_path ()
                           / std::format ("{}_{:02}{}", path.stem ().string (),
                                          number, path.extension ().string ());
      if (beside_original && std::filesystem::exists (item.output.path))
        continue;
      auto result = run_batch (photo_batch{ { item },
                                            batch.delivery,
                                            batch.execution,
                                            beside_original },
                               stop)
                        .front ();
      // publication can lose the name to a concurrent export
      if (!beside_original || !result.file
          || result.file->status != file_status::skipped)
        return result;
    }
}

static void
_export (desk &owner, const browse_targets &targets,
         const std::shared_ptr<bound_image> &live, export_settings settings,
         export_destination where = export_destination::disk)
{
  labels::filter_metadata (owner.settings (), settings);
  const bool beside_original = settings.output.path.empty ();
  photo_batch batch{ {}, settings.delivery, owner.engine () };
  original_bindings originals;
  std::set<std::filesystem::path> paths;
  auto &store = owner.store ();
  for (const auto id : targets.versions)
    {
      const auto item = read_item (store, id);
      auto output
          = file_destination (settings, item, owner.browse ().filename (id));
      if (beside_original)
        {
          const auto location = version_location (store, id);
          if (!location)
            throw std::invalid_argument (
                _ ("choose an export folder for an original without a primary "
                   "location"));
          output.path
              = location->parent_path () / "darktable_exported" / output.path;
        }
      else if (!paths.emplace (output.path).second)
        throw std::invalid_argument (
            _ ("duplicate filenames - include {version} in the name"));
      if (live && id == live->document.version ().id)
        batch.items.push_back ({ id, live->document.editor.accepted (),
                                 live->document.resources,
                                 std::move (output) });
      else
        {
          if (!item.version.head)
            throw std::invalid_argument (_ ("version has no saved edit"));
          auto document = load_revision (store, *item.version.head, originals);
          batch.items.push_back ({ id, std::move (document.root),
                                   std::move (document.resources),
                                   std::move (output) });
        }
    }
  if (where != export_destination::disk)
    return share::show (owner.window (), owner.workers (),
                        owner.opened ().catalog, std::move (batch), {},
                        share::desktop_keyring (), where);
  std::vector<batch_outcome> planned;
  for (const auto &item : batch.items)
    planned.push_back ({ item.version, item.output.path });
  owner.jobs ().start (
      _ ("export photographs"),
      [batch = std::move (batch), beside_original] (std::stop_token stop,
                                                    job_progress &progress)
        {
          std::vector<batch_outcome> done;
          for (const auto &item : batch.items)
            {
              progress (done.size (), batch.items.size ());
              try
                {
                  done.push_back (
                      _deliver (item, batch, beside_original, stop));
                }
              catch (const std::filesystem::filesystem_error &error)
                {
                  done.push_back ({ item.version, item.output.path,
                                    file_result{ file_status::failed,
                                                 {},
                                                 error.what () } });
                }
            }
          return done;
        },
      [&owner, planned = std::move (planned), clipboard = settings.clipboard] (
          std::optional<std::vector<batch_outcome>> result,
          bool canceled) -> job_report
        {
          job_report report;
          local_files delivered;
          for (const auto &item : result ? *result : planned)
            {
              report.details.push_back (_outcome (item));
              if (!item.file)
                continue;
              if (item.file->status == file_status::delivered)
                delivered.push_back (item.path);
              else if (item.file->status != file_status::skipped)
                report.level = severity::warning;
            }
          if (clipboard && !canceled && !delivered.empty () && owner.window ()
              && !copy_export (GTK_WIDGET (owner.window ()), delivered))
            report.details.push_back (_ ("could not copy files to clipboard"));
          report.summary = std::to_string (delivered.size ()) + " / "
                           + std::to_string (report.details.size ()) + " "
                           + _ ("delivered");
          return report;
        });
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

static panel_instance
_export_panel (desk &d)
{
  return _files_buttons (d, "export/options", _ ("export settings..."),
                         "export", _ ("export"));
}

static action_spec
_import_action (bool copy)
{
  return {
    copy ? "import/copy" : "import",
    copy ? N_ ("copy & import...") : N_ ("add to library..."),
    [copy] (const action_call &c)
      {
        show_import (
            c.host.window (), import_defaults (c.host.settings ()), copy,
            [&d = c.host] (local_files files, const import_options &settings)
              { import_files (d, std::move (files), settings); });
      },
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
            return panel;
          },
        .expanded = false,
        .help = "module-reference/utility-modules/lighttable/import/" } },
  .actions = { _import_action (false), _import_action (true) }
};
}

namespace
{
struct exporter
{
  export_settings last{ .output = { .path = {},
                                    .format = export_format::jpeg,
                                    .discard_alpha = true },
                        .delivery = { .depth = precision::u8 },
                        .pattern = "{name}" };
  action_list::handle action, options;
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
                .help = "module-reference/utility-modules/shared/export/" },
              { .name = "darkroom_export",
                .label = N_ ("export"),
                .views = { "darkroom" },
                .side = panel_side::left,
                .position = 100,
                .build = _export_panel,
                .expanded = false,
                .help = "module-reference/utility-modules/shared/export/" } },
  .start = [] (desk &d) -> std::shared_ptr<void>
    {
      auto state = std::make_shared<exporter> ();
      state->action = d.actions ().add (
          { "export",
            N_ ("export"),
            [s = state.get ()] (const action_call &c)
              {
                _export (c.host, c.photos,
                         c.host.editor () ? c.host.editor ()->current ()
                                          : nullptr,
                         s->last);
              },
            { "lighttable", "darkroom" },
            { { GDK_KEY_e, GDK_CONTROL_MASK } },
            {},
            20,
            [] (const action_call &c)
              { return !c.photos.versions.empty (); } });
      state->options = d.actions ().add (
          { "export/options",
            N_ ("export settings"),
            [weak = std::weak_ptr (state)] (const action_call &c)
              {
                const auto current = weak.lock ();
                if (!current)
                  return;
                const auto live = c.host.editor ()
                                      ? c.host.editor ()->current ()
                                      : nullptr;
                show_export (c.host.window (), current->last,
                             c.host.settings ().get (files::allow_lab_output),
                             [weak, live, &d = c.host,
                              targets = c.photos] (export_settings settings,
                                                   export_destination where)
                               {
                                 const auto s = weak.lock ();
                                 if (!s)
                                   return;
                                 _export (d, targets, live, settings, where);
                                 if (where == export_destination::disk)
                                   s->last = std::move (settings);
                               });
              },
            { "lighttable", "darkroom" },
            {},
            action_place::menu,
            20,
            [] (const action_call &c)
              { return !c.photos.versions.empty (); } });
      return state;
    }
};
}
}
