/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "views/lighttable.hpp"
#include "gui/preferences_dialogs.hpp"

#include <glib/gi18n.h>
#include <algorithm>
#include <utility>

namespace dt
{
static std::string _file_message(const batch_outcome &outcome)
{
  const auto &file = outcome.file;
  std::string text = !file ? _("canceled") : file->status == file_status::delivered ? _("delivered")
                   : file->status == file_status::skipped ? _("skipped")
                   : file->status == file_status::unknown ? _("delivery unknown") : _("failed");
  text += " - " + outcome.path.string();
  if(file && !file->message.empty()) text += " - " + file->message;
  return text;
}

static void _show_job_results(GtkWindow *parent, const std::vector<std::string> &lines)
{
  files::form dialog(parent, _("file jobs"));
  auto *text = GTK_TEXT_VIEW(gtk_text_view_new());
  gtk_text_view_set_editable(text, false);
  gtk_text_view_set_wrap_mode(text, GTK_WRAP_WORD_CHAR);
  gtk_widget_set_vexpand(GTK_WIDGET(text), true);
  auto *buffer = gtk_text_view_get_buffer(text);
  if(lines.empty()) gtk_text_buffer_set_text(buffer, _("no results yet"), -1);
  for(const auto &line : lines)
  {
    g_autofree auto *safe = g_utf8_make_valid(line.c_str(), line.size());
    gtk_text_buffer_insert_at_cursor(buffer, safe, -1);
    gtk_text_buffer_insert_at_cursor(buffer, "\n", 1);
  }
  gtk_box_append(dialog.body, GTK_WIDGET(text));
  auto *close = gtk_widget_get_first_child(GTK_WIDGET(dialog.buttons));
  gtk_button_set_label(GTK_BUTTON(close), _("close"));
  gtk_window_present(dialog.window);
}

void lighttable::mount_jobs(GtkBox *parent)
{
  files::button(parent, _("export"), [this] { select_export(); });
  files::button(parent, _("job results"), [this] { _show_job_results(host, results); });
  cancel = files::button(parent, _("cancel file jobs"), [this] { cancel_jobs(); });
  gtk_widget_set_visible(cancel, importing || !exporting.empty());
}

void lighttable::select_files()
{
  if(importing) { report(_("an import is already running")); return; }
  show_import(host, preferences.imports, [this](local_files files, const import_options &settings) {
    if(!start_import(std::move(files), settings, false))
      throw std::runtime_error(_("cannot start import"));
  });
}

bool lighttable::start_import(local_files files, const import_options &settings, bool edit_single)
{
  if(importing || files.empty() || room) return false;
  jump = edit_single && files.size() == 1;
  discard_import = false;
  importing = workers.submit([files = std::move(files), settings](std::stop_token stop) {
    return prepare_imports(files, settings, stop);
  });
  if(!importing) return false;
  report(_("importing photographs…"));
  schedule();
  return true;
}

void lighttable::select_export()
{
  auto live = room ? room->current() : nullptr;
  if(room && !live) return;
  const auto targets = live ? browse_targets{browse.generation(), {live->document.version().id}} : browse.freeze();
  if(targets.versions.empty()) { report(_("select a photograph")); return; }
  show_export(host, destination, [this, targets, live](export_settings settings) {
    queue_export(targets, live, std::move(settings));
  });
}

void lighttable::queue_export(browse_targets targets, const std::shared_ptr<bound_image> &live,
                              export_settings settings)
{
  photo_batch batch{{}, settings.delivery, execution};
  std::vector<batch_outcome> items;
  original_bindings originals;
  std::set<std::filesystem::path> paths;
  for(const auto id : targets.versions)
  {
    const auto item = read_item(store, id);
    const auto &version = item.version;
    auto output = file_destination(settings, item, browse.filename(id));
    if(!paths.emplace(output.path).second)
      throw std::invalid_argument(_("duplicate filenames - include {version} in the name"));
    items.push_back({id, output.path});
    if(live)
      batch.items.push_back({id, live->document.editor.current(), live->document.resources, std::move(output)});
    else
    {
      if(!version.head) throw std::invalid_argument(_("version has no saved edit"));
      auto document = load_revision(store, *version.head, originals);
      batch.items.push_back({id, std::move(document.root), std::move(document.resources), std::move(output)});
    }
  }
  auto task = workers.submit([batch = std::move(batch)](std::stop_token stop) { return run_batch(batch, stop); });
  if(!task) throw std::runtime_error(_("cannot start export"));
  exporting.push_back({std::move(*task), std::move(items), settings.clipboard});
  destination = std::move(settings);
  report(_("exporting photographs…"));
  schedule();
}

void lighttable::schedule()
{
  gtk_widget_set_visible(cancel, true);
  if(timer) return;
  timer = g_timeout_add(32, [](gpointer data) -> gboolean {
    auto *s = static_cast<lighttable *>(data);
    if(s->host) s->poll();
    if(s->host && (s->importing || !s->exporting.empty())) return G_SOURCE_CONTINUE;
    if(s->host) gtk_widget_set_visible(s->cancel, false);
    s->timer = 0;
    return G_SOURCE_REMOVE;
  }, this);
}

void lighttable::cancel_jobs()
{
  if(importing)
  {
    // a completed preparation can still be canceled until the catalog write
    discard_import = true;
    importing->cancel();
  }
  for(auto &pending : exporting)
  {
    pending.clipboard = false;
    pending.task.cancel();
  }
  report(_("canceling file jobs…"));
}

static bool _ready(job_status status)
{
  return status != job_status::accepted && status != job_status::running;
}

void lighttable::poll()
{
  if(importing && _ready(importing->status()))
  {
    auto task = std::move(*importing);
    importing.reset();
    try
    {
      if(discard_import) throw job_canceled{};
      auto batch = task.get();
      const auto ids = import_photos(store, events, batch.photos);
      for(const auto &photo : batch.photos)
        results.push_back(std::string(_("imported")) + " - " + photo.location.string());
      for(auto &failure : batch.failures) results.push_back(std::move(failure));
      if(jump && ids.size() == 1) edit_image(ids.front());
      else if(!batch.failures.empty()) report(_("some files could not be imported - see job results"));
      else if(ids.empty()) report(_("no photographs found"));
      else refresh();
    }
    catch(const job_canceled &)
    {
      results.emplace_back(_("import canceled - completed copies are kept"));
      report(results.back());
    }
    catch(const std::exception &error) { results.emplace_back(error.what()); report(results.back()); }
  }

  for(auto it = exporting.begin(); it != exporting.end();)
  {
    if(!_ready(it->task.status())) { ++it; continue; }
    auto pending = std::move(*it);
    it = exporting.erase(it);
    try { pending.items = pending.task.get(); }
    catch(const job_canceled &) {}
    catch(const std::exception &error) { results.emplace_back(error.what()); report(results.back()); continue; }
    local_files delivered;
    for(const auto &item : pending.items)
    {
      results.push_back(_file_message(item));
      if(item.file && item.file->status == file_status::delivered) delivered.push_back(item.path);
    }
    if(pending.clipboard && !delivered.empty() && !copy_export(GTK_WIDGET(host), delivered))
      results.emplace_back(_("could not copy files to clipboard"));
    report(std::to_string(delivered.size()) + " / " + std::to_string(pending.items.size())
           + " " + _("delivered - see job results"));
  }
}
}
