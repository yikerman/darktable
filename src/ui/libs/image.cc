/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ui/libs/image.hpp"
#include "catalog/photo_groups.h"
#include "session/jobs/library_jobs.hpp"
#include "ui/bauhaus/controls.h"
#include "ui/gui/import_metadata.hpp"
#include "ui/gui/view_router.hpp"

#include <algorithm>
#include <glib/gi18n.h>
#include <utility>

namespace dt
{
const setting<bool> ask_delete{ "storage", "ask_before_delete",
                                N_ ("ask before deleting images from disk"),
                                true };

namespace
{
namespace fs = std::filesystem;
using op = library_action;

const setting<bool> ask_remove{
  "storage", "ask_before_remove",
  N_ ("ask before removing images from the library"), true
};
const setting<bool> trash{ "storage", "send_to_trash",
                           N_ ("try to use trash when deleting images"),
                           true };
const setting<bool> ask_move{
  "storage", "ask_before_move",
  N_ ("ask before moving images from film roll folder"), true
};
const setting<bool> ask_copy{
  "storage", "ask_before_copy",
  N_ ("ask before copying images to new film roll folder"), true
};
const setting<bool> ask_rmdir{ "storage", "ask_before_rmdir",
                               N_ ("ask before removing empty folders"),
                               false };

void
_remove (desk &d, const std::vector<version_id> &ids)
{
  d.history ().record (remove_versions (d.store (), d.events (), ids));
}

void
_cleanup (desk &d, std::set<fs::path> folders)
{
  if (folders.empty ())
    return;
  const auto clean = [&d, folders]
    {
      d.jobs ().start (
          _ ("remove empty folders"),
          [folders] (std::stop_token stop, job_progress &)
            {
              check_canceled (stop);
              remove_empty_folders (folders);
              return folders.size ();
            },
          [] (std::optional<std::size_t>, bool canceled) -> job_report
            {
              return { canceled ? _ ("canceled")
                                : _ ("empty folders removed") };
            });
    };
  if (!d.settings ().get (ask_rmdir))
    return clean ();
  std::string question = _ ("remove empty folders?");
  for (const auto &folder : folders)
    question += "\n" + folder.string ();
  confirm (GTK_WIDGET (d.window ()), _ ("remove empty folders"),
           question.c_str (), clean);
}

enum class answer
{
  erase,
  remove,
  skip,
  abort
};

struct batch
{
  std::optional<answer> trash_error{}, delete_error{};
  std::vector<version_id> removed{};
  std::set<fs::path> empty_folders{};

  void
  apply_removals (desk &d)
  {
    if (!removed.empty ())
      _remove (d, std::exchange (removed, {}));
  }

  void
  finish (desk &d)
  {
    apply_removals (d);
    if (d.window ())
      _cleanup (d, std::move (empty_folders));
  }
};

void _files (desk &d, op action, library_selection files, fs::path to = {},
             batch pending = {});

void
_failure (desk &d, op action, library_selection rest,
          const std::string &reason, batch pending)
{
  const bool bin = action == op::trash && !rest.front ().permanent;
  const auto saved = bin ? pending.trash_error : pending.delete_error;
  // a new question can be revoked without a reply. keep automatic answers
  // together for undo
  if (!saved)
    {
      pending.apply_removals (d);
      // a listener can close the desk during the removal notification
      if (!d.window ())
        return;
    }
  auto resume
      = [&d, action, bin, rest = std::move (rest),
         pending = std::move (pending)] (answer choice, bool all) mutable
    {
      if (all)
        (bin ? pending.trash_error : pending.delete_error) = choice;
      if (choice == answer::abort)
        return pending.finish (d);
      if (choice == answer::remove)
        pending.removed.append_range (rest.front ().versions);
      if (choice == answer::erase)
        rest.front ().permanent = true;
      else
        rest.erase (rest.begin ());
      if (rest.empty ())
        return pending.finish (d);
      _files (d, action, std::move (rest), {}, std::move (pending));
    };
  if (saved)
    return resume (*saved, false);
  std::vector<std::string> labels{ _ ("remove from library"), _ ("skip"),
                                   _ ("abort") };
  if (bin)
    labels.insert (labels.begin (), _ ("delete permanently"));
  const auto message = bin ? reason + "\n\n"
                                 + _ ("do you want to delete the file from "
                                      "disk without using trash?")
                           : reason;
  ask_batch (
      GTK_WIDGET (d.window ()),
      bin ? _ ("trashing error") : _ ("deletion error"), message.c_str (),
      std::move (labels),
      [bin, resume = std::move (resume)] (std::size_t index, bool all) mutable
        { resume (answer (index + (bin ? 0 : 1)), all); });
}

void
_files (desk &d, op action, library_selection files, fs::path to,
        batch pending)
{
  d.jobs ().start (
      _ ("actions on selection"),
      [catalog = d.store ().file (), action, files = std::move (files), to,
       undo = d.history ().retained ()] (std::stop_token stop,
                                         job_progress &progress)
        {
          auto store = catalog_store::existing (catalog);
          edit_events events;
          return operate_files (store, events, action, files, to, stop,
                                std::ref (progress), trash_file, &undo);
        },
      [&d, action,
       pending = std::move (pending)] (std::optional<library_result> result,
                                       bool canceled) mutable -> job_report
        {
          if (!result)
            {
              pending.finish (d);
              return { _ ("canceled") };
            }
          if (!result->retired.empty ())
            d.history ().forget (result->retired);
          pending.removed.append_range (result->removed);
          pending.empty_folders.merge (result->empty_folders);
          if (!result->refreshed.empty ())
            d.history ().record (
                refresh_photos (d.store (), d.events (), result->refreshed));
          else
            d.events ().publish (catalog_change{});
          if (!result->remaining.empty () && !canceled && d.window ())
            _failure (d, action, std::move (result->remaining),
                      result->failures.back (), std::move (pending));
          else
            pending.finish (d);
          if (!result->replaced.empty () && !canceled && d.window ())
            ask (GTK_WIDGET (d.window ()),
                 _ ("the file changed - copy and import as a new original?"),
                 { { _ ("copy & import..."),
                     [&d, paths = std::move (result->replaced)]
                       { show_import (d, true, paths); } } });
          if (!result->failures.empty ())
            return { _ ("some files could not be processed"),
                     severity::warning, std::move (result->failures) };
          return { canceled ? _ ("canceled") : _ ("images updated") };
        },
      job_scope::catalog);
}

void
_delete (const action_call &call)
{
  auto &d = call.host;
  const auto count = call.photos.versions.size ();
  const bool bin = d.settings ().get (trash);
  auto run = [&d, bin, files = freeze_files (d.store (), call.photos.versions)]
    { _files (d, bin ? op::trash : op::erase, files); };
  if (!d.settings ().get (ask_delete))
    return run ();
  g_autofree char *message = g_strdup_printf (
      bin ? ngettext ("do you really want to physically delete %zu "
                      "image\n(using trash if possible)?",
                      "do you really want to physically delete %zu "
                      "images\n(using trash if possible)?",
                      count)
          : ngettext (
                "do you really want to physically delete %zu image from disk?",
                "do you really want to physically delete %zu images from "
                "disk?",
                count),
      count);
  confirm (GTK_WIDGET (d.window ()),
           ngettext ("delete image?", "delete images?", count), message, run);
}

void
_transfer (const action_call &call, op action)
{
  auto &d = call.host;
  const bool rename = action == op::rename, copy = action == op::copy;
  const auto key = copy ? "copy_path" : "move_path";
  const auto files = freeze_files (d.store (), call.photos.versions);
  const auto initial = rename ? files.front ().path
                              : fs::path (d.settings ().text ("ui_last", key));
  choose_files (
      GTK_WIDGET (d.window ()),
      rename ? file_choice::save : file_choice::folder,
      rename ? _ ("rename image") : _ ("select directory"),
      [&d, files, action, copy, key, rename,
       count = call.photos.versions.size ()] (file_reply reply)
        {
          if (!reply.error.empty ())
            d.report (reply.error, severity::error);
          if (reply.paths.empty ())
            return;
          auto to = reply.paths.front ();
          if (!rename)
            d.settings ().set_text ("ui_last", key, to.string ());
          auto run
              = [&d, files, action, to] { _files (d, action, files, to); };
          if (!d.settings ().get (copy ? ask_copy : ask_move))
            return run ();
          g_autofree char *message = g_strdup_printf (
              copy ? ngettext ("do you really want to physically copy %zu "
                               "image to %s?",
                               "do you really want to physically copy %zu "
                               "images to %s?",
                               count)
                   : ngettext (
                         "do you really want to physically move %zu image to "
                         "%s?\n(all duplicates will be moved along)",
                         "do you really want to physically move %zu images to "
                         "%s?\n(all duplicates will be moved along)",
                         count),
              count, to.c_str ());
          confirm (GTK_WIDGET (d.window ()),
                   copy ? ngettext ("copy image?", "copy images?", count)
                        : ngettext ("move image?", "move images?", count),
                   message, run);
        },
      initial);
}

void
_rotate (const action_call &call, ops::orientation turn)
{
  auto &d = call.host;
  d.jobs ().start (
      _ ("rotate images"),
      [catalog = d.store ().file (),
       targets = freeze_style_targets (d.store (), call.photos),
       turn] (std::stop_token stop, job_progress &)
        {
          auto store = catalog_store::existing (catalog);
          edit_events events;
          return rotate_photos (store, events, targets, turn, stop);
        },
      [&d, ids = call.photos.versions] (std::optional<style_change> change,
                                        bool) -> job_report
        {
          if (!change)
            return { _ ("canceled") };
          d.history ().record (std::move (*change));
          d.events ().publish (catalog_change{ ids });
          return { _ ("images updated") };
        });
}

struct clipboard
{
  std::optional<version_id> source;
};
clipboard &
_clipboard (desk &d)
{
  auto *value = gtk::attached<clipboard> (d.window ());
  return value ? *value : gtk::attach<clipboard> (d.window ());
}

constexpr const char *metadata_group = "plugins/lighttable/copy_metadata";
const std::array flags{
  setting<bool>{ metadata_group, "rating", N_ ("ratings") },
  setting<bool>{ metadata_group, "colors", N_ ("colors") },
  setting<bool>{ metadata_group, "tags", N_ ("tags") },
  setting<bool>{ metadata_group, "geotags", N_ ("geo tags") },
  setting<bool>{ metadata_group, "metadata", N_ ("metadata") }
};
const setting<int> mode{ metadata_group, "pastemode", N_ ("mode"), 0, 0, 1 };

void
_metadata (const action_call &call, bool clear)
{
  auto &d = call.host;
  const auto &s = d.settings ();
  const metadata_classes fields{ s.get (flags[0]), s.get (flags[1]),
                                 s.get (flags[2]), s.get (flags[3]),
                                 s.get (flags[4]) };
  const auto source = clear ? std::nullopt : _clipboard (d).source;
  d.history ().record (transfer_metadata (d.store (), d.events (),
                                          call.photos.versions, source, fields,
                                          s.get (mode)));
}

std::vector<action_spec>
_actions ()
{
  const auto ctrl_shift = GdkModifierType (GDK_CONTROL_MASK | GDK_SHIFT_MASK);
  std::vector<action_spec> list;
  const auto add = [&] (const char *name, const char *label,
                        std::function<void (const action_call &)> run,
                        accelerator key = {}) -> action_spec &
    {
      action_spec action{ name, label, std::move (run), { "lighttable" } };
      if (key.key)
        action.keys.push_back (key);
      action.enabled
          = [] (const action_call &c) { return !c.photos.versions.empty (); };
      return list.emplace_back (std::move (action));
    };
  add ("image/remove", N_ ("remove"),
       [] (const action_call &c)
         {
           auto &d = c.host;
           const auto count = c.photos.versions.size ();
           const auto run
               = [&d, ids = c.photos.versions] { _remove (d, ids); };
           if (!d.settings ().get (ask_remove))
             return run ();
           g_autofree char *text = g_strdup_printf (
               ngettext ("do you really want to remove %zu image from "
                         "darktable\n(without deleting file on disk)?",
                         "do you really want to remove %zu images from "
                         "darktable\n(without deleting files on disk)?",
                         count),
               count);
           confirm (GTK_WIDGET (d.window ()),
                    ngettext ("remove image?", "remove images?", count), text,
                    run);
         },
       { GDK_KEY_Delete });
  add ("image/delete", N_ ("delete"), _delete);
  add ("image/move", N_ ("move..."),
       [] (const action_call &c) { _transfer (c, op::move); });
  add ("image/copy", N_ ("copy..."),
       [] (const action_call &c) { _transfer (c, op::copy); });
  auto &rename
      = add ("image/rename", N_ ("rename..."),
             [] (const action_call &c) { _transfer (c, op::rename); });
  rename.place = action_place::menu;
  rename.enabled
      = [] (const action_call &c) { return c.photos.versions.size () == 1; };
  const auto duplicate = [] (bool edited)
    {
      return [edited] (const action_call &c)
        {
          c.host.history ().record (duplicate_versions (
              c.host.store (), c.host.events (), c.photos.versions, edited));
        };
    };
  add ("image/duplicate", N_ ("duplicate"), duplicate (true),
       { GDK_KEY_d, GDK_CONTROL_MASK });
  add ("image/duplicate_virgin", N_ ("duplicate virgin"), duplicate (false),
       { GDK_KEY_d, ctrl_shift });
  add ("image/left", N_ ("rotate selected images 90 degrees CCW"),
       [] (const action_call &c) { _rotate (c, ops::orientation::left); });
  add ("image/right", N_ ("rotate selected images 90 degrees CW"),
       [] (const action_call &c) { _rotate (c, ops::orientation::right); });
  add ("image/reset", N_ ("reset rotation"), [] (const action_call &c)
         { _rotate (c, ops::orientation::automatic); });
  auto file = [] (op action)
    {
      return [action] (const action_call &c)
        {
          _files (c.host, action,
                  freeze_files (c.host.store (), c.photos.versions));
        };
    };
  add ("image/cache", N_ ("copy locally"), file (op::cache));
  add ("image/uncache", N_ ("drop local copy"), file (op::uncache));
  add ("image/refresh", N_ ("refresh EXIF"), file (op::refresh));
  add ("image/group", N_ ("group"),
       [] (const action_call &c)
         {
           auto &d = c.host;
           auto ids = d.browse ().freeze (false, false).versions;
           std::optional<version_id> expanded;
           if (d.browse ().filter ().group_sources)
             for (const auto &row :
                  d.browse ().page (0, d.browse ().size ()).rows)
               if (row.expanded)
                 {
                   expanded = row.id;
                   break;
                 }
           d.history ().record (
               group_selection (d.store (), d.events (), ids, expanded));
           if (d.browse ().filter ().group_sources)
             d.browse ().expand ({ d.browse ().generation (), ids.front () },
                                 true);
         },
       { GDK_KEY_g, GDK_CONTROL_MASK })
      .enabled = [] (const action_call &c)
    { return c.host.browse ().selection ().size () > 1; };
  add ("image/ungroup", N_ ("ungroup"),
       [] (const action_call &c)
         {
           auto &d = c.host;
           d.history ().record (
               ungroup_versions (d.store (), d.events (),
                                 d.browse ().freeze (false, false).versions));
         },
       { GDK_KEY_g, ctrl_shift })
      .enabled = [] (const action_call &c)
    { return !c.host.browse ().selection ().empty (); };
  for (const auto &flag : flags)
    {
      action_spec toggle{ std::string ("image/metadata/flags/") + flag.key,
                          flag.label,
                          [&flag] (const action_call &c)
                            {
                              auto &s = c.host.settings ();
                              s.set (flag, !s.get (flag));
                              c.host.changed ();
                            },
                          { "lighttable" } };
      toggle.active = [&flag] (desk &d) { return d.settings ().get (flag); };
      list.push_back (std::move (toggle));
    }
  list.push_back ({ "image/metadata/mode",
                    N_ ("mode"),
                    [] (const action_call &c)
                      {
                        auto &s = c.host.settings ();
                        s.set (mode, 1 - s.get (mode));
                        c.host.changed ();
                      },
                    { "lighttable" } });
  list.push_back (
      { "image/page",
        N_ ("page"),
        [] (const action_call &c)
          {
            auto &panels = c.host.panels ();
            if (panels.reveal ("image"))
              {
                auto *book = GTK_NOTEBOOK (panels.widget ("image"));
                gtk_notebook_set_current_page (
                    book, 1 - gtk_notebook_get_current_page (book));
              }
          },
        { "lighttable" } });
  add ("image/metadata/copy", N_ ("copy"),
       [] (const action_call &c)
         {
           _clipboard (c.host).source = c.photos.versions.front ();
           c.host.changed ();
         })
      .enabled
      = [] (const action_call &c) { return c.photos.versions.size () == 1; };
  add ("image/metadata/paste", N_ ("paste"),
       [] (const action_call &c) { _metadata (c, false); })
      .enabled = [] (const action_call &c)
    {
      auto source = _clipboard (c.host).source;
      const auto &ids = c.photos.versions;
      return source && !ids.empty ()
             && (ids.size () > 1 || ids.front () != source);
    };
  add ("image/metadata/clear", N_ ("clear"),
       [] (const action_call &c) { _metadata (c, true); });
  const auto monochrome = [] (bool value)
    {
      return [value] (const action_call &c)
        {
          auto &d = c.host;
          d.history ().record (mark_monochrome (d.store (), d.events (),
                                                c.photos.versions, value));
        };
    };
  add ("image/monochrome", N_ ("monochrome"), monochrome (true));
  add ("image/color", N_ ("color"), monochrome (false));
  return list;
}

painter
_rotation_icon (bool clockwise)
{
  return [clockwise] (const paint_context &context)
    {
      auto *cr = context.cr;
      const double size = std::min (context.width, context.height) * .82;
      cairo_translate (cr, context.width * .5, context.height * .5);
      cairo_scale (cr, clockwise ? -size : size, size);
      cairo_set_line_width (cr, .06);
      cairo_move_to (cr, .15, -.4);
      cairo_line_to (cr, 0, -.3);
      cairo_line_to (cr, .15, -.2);
      cairo_stroke (cr);
      cairo_arc (cr, 0, 0, .35, -80 * G_PI / 180, 220 * G_PI / 180);
      cairo_stroke (cr);
    };
}

struct panel
{
  desk &owner;
  std::map<std::string, GtkWidget *> buttons;
  GtkWidget *book = gtk_notebook_new ();
  std::array<GtkCheckButton *, flags.size ()> checks{};
  GtkWidget *choice = nullptr;
  gtk::connections links;
  explicit panel (desk &d) : owner (d) {}

  GtkGrid *
  page (const char *label)
  {
    auto *grid = GTK_GRID (gtk_grid_new ());
    gtk_grid_set_column_homogeneous (grid, true);
    gtk_grid_set_column_spacing (grid, 2);
    gtk_grid_set_row_spacing (grid, 2);
    gtk_notebook_append_page (GTK_NOTEBOOK (book), GTK_WIDGET (grid),
                              gtk_label_new (label));
    auto *tab = gtk_notebook_get_page (GTK_NOTEBOOK (book), GTK_WIDGET (grid));
    g_object_set (tab, "tab-expand", true, "tab-fill", true, nullptr);
    return grid;
  }

  void
  add (GtkGrid *grid, const char *name, int x, int y, int width,
       const char *tip, painter icon = {})
  {
    auto action = owner.actions ().find (name);
    const auto *label = action ? _ (action->label.c_str ()) : _ ("create HDR");
    auto *button
        = icon ? icon_button (label, icon) : gtk_button_new_with_label (label);
    if (!icon)
      gtk_label_set_ellipsize (
          GTK_LABEL (gtk_button_get_child (GTK_BUTTON (button))),
          PANGO_ELLIPSIZE_END);
    buttons[name] = button;
    gtk_widget_set_tooltip_text (button, tip ? tip : label);
    links.push_back (
        gtk::connect (button, "clicked", [this, name] { owner.run (name); }));
    gtk_grid_attach (grid, button, x, y, width, 1);
  }

  void
  build ()
  {
    gtk_widget_add_css_class (book, "selection-actions");
    auto *images = page (_ ("images"));
    add (images, "image/remove", 0, 0, 2,
         _ ("remove images from the image library, without deleting"));
    add (images, "image/delete", 2, 0, 2, nullptr);
    add (images, "image/move", 0, 1, 2, _ ("move to other folder"));
    add (images, "image/copy", 2, 1, 2, _ ("copy to other folder"));
    add (images, "image/hdr", 0, 2, 2,
         _ ("create a high dynamic range image from selected shots"));
    add (images, "image/duplicate", 2, 2, 2,
         _ ("add a duplicate to the image library, including its history "
            "stack"));
    add (images, "image/left", 0, 3, 1, nullptr, _rotation_icon (false));
    add (images, "image/right", 1, 3, 1, nullptr, _rotation_icon (true));
    add (images, "image/reset", 2, 3, 2, _ ("reset rotation to EXIF data"));
    add (images, "image/cache", 0, 4, 2, _ ("copy the image locally"));
    add (images, "image/uncache", 2, 4, 2,
         _ ("remove the local copy and keep all edits in the catalog"));
    add (images, "image/group", 0, 5, 2,
         _ ("add selected images to expanded group or create a new one"));
    add (images, "image/ungroup", 2, 5, 2,
         _ ("remove selected images from the group"));
    auto *metadata = page (_ ("metadata"));
    for (std::size_t i = 0; i < flags.size (); ++i)
      {
        auto *flag = gtk_check_button_new_with_label (_ (flags[i].label));
        checks[i] = GTK_CHECK_BUTTON (flag);
        gtk_check_button_set_active (checks[i],
                                     owner.settings ().get (flags[i]));
        links.push_back (gtk::connect (
            flag, "toggled",
            [this, i] (GtkCheckButton *w)
              {
                owner.settings ().set (flags[i],
                                       bool (gtk_check_button_get_active (w)));
              }));
        gtk_grid_attach (metadata, flag, 3 * (i % 2), i / 2, 3, 1);
      }
    add (metadata, "image/metadata/copy", 0, 3, 2,
         _ ("set the selected image as source of metadata"));
    add (metadata, "image/metadata/paste", 2, 3, 2,
         _ ("paste selected metadata on selected images"));
    add (metadata, "image/metadata/clear", 4, 3, 2,
         _ ("clear selected metadata on selected images"));
    choice = bauhaus::chooser (
        _ ("mode"), { { 0, _ ("merge") }, { 1, _ ("overwrite") } },
        owner.settings ().get (mode), [&d = owner] (int selected)
          { d.settings ().set (mode, selected); }, 0);
    gtk_grid_attach (metadata, choice, 0, 4, 6, 1);
    add (metadata, "image/refresh", 0, 5, 6,
         _ ("refresh camera data and keep corrections"));
    add (metadata, "image/monochrome", 0, 6, 3,
         _ ("set selection as monochrome images and activate monochrome "
            "workflow"));
    add (metadata, "image/color", 3, 6, 3,
         _ ("set selection as color images"));
  }

  void
  update ()
  {
    for (std::size_t i = 0; i < checks.size (); ++i)
      gtk_check_button_set_active (checks[i],
                                   owner.settings ().get (flags[i]));
    bauhaus::set_choice (choice, owner.settings ().get (mode));
    const action_call call{ owner, owner.targets () };
    for (auto &[name, button] : buttons)
      {
        auto action = owner.actions ().find (name);
        gtk_widget_set_sensitive (
            button, action && (!action->enabled || action->enabled (call)));
      }
    const auto &ids = call.photos.versions;
    if (ids.size () == 1 && find_version (owner.store (), ids.front ()))
      {
        const auto data = effective_metadata (owner.store (), ids.front ());
        const auto i = data.find ("monochrome");
        const bool mono = i != data.end () && i->second == "1";
        gtk_widget_set_sensitive (buttons.at ("image/monochrome"), !mono);
        gtk_widget_set_sensitive (buttons.at ("image/color"), mono);
        gtk_widget_set_sensitive (buttons.at ("image/ungroup"),
                                  grouped (owner.store (), ids.front ()));
      }
    const bool bin = owner.settings ().get (trash);
    auto *remove = buttons.at ("image/delete");
    gtk_label_set_text (GTK_LABEL (gtk_button_get_child (GTK_BUTTON (remove))),
                        bin ? _ ("delete (trash)") : _ ("delete"));
    gtk_widget_set_tooltip_text (
        remove,
        bin ? _ ("physically delete from disk (using trash if possible)")
            : _ ("physically delete from disk immediately"));
  }
};

panel_instance
_build (desk &d)
{
  auto state = std::make_shared<panel> (d);
  state->build ();
  return { state->book, state, [p = state.get ()] { p->update (); },
           [&d]
             {
               _clipboard (d).source.reset ();
               d.changed ();
             } };
}
}

namespace parts
{
extern const part image{ .panels
                         = { { .name = "image",
                               .label = N_ ("actions on selection"),
                               .views = { "lighttable" },
                               .side = panel_side::right,
                               .position = 10,
                               .build = _build,
                               .expanded = false,
                               .resettable = true,
                               .help = "module-reference/utility-modules/"
                                       "lighttable/actions-on-selection/" } },
                         .actions = _actions (),
                         .settings
                         = { { "files",
                               N_ ("file operations"),
                               { &ask_remove, &ask_delete, &trash, &ask_move,
                                 &ask_copy, &ask_rmdir } } } };
}
}
