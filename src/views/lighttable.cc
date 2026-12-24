/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "views/lighttable.hpp"
#include "gui/desktop/dialogs.h"
#include "gui/desktop/transfer.h"
#include "gui/workspace.hpp"

#include <glib/gi18n.h>
#include <algorithm>

namespace dt
{
static GtkWidget *_button(GtkBox *parent, const char *label, GCallback callback, lighttable *owner)
{
  auto *button = gtk_button_new_with_label(label);
  g_signal_connect(button, "clicked", callback, owner);
  gtk_box_append(parent, button);
  return button;
}

lighttable::lighttable(GtkApplication *app, std::filesystem::path path)
  : database(std::move(path)), store(database), host(open_window(app, "darktable"))
{
  g_object_add_weak_pointer(G_OBJECT(host), reinterpret_cast<gpointer *>(&host));
  gtk_window_set_default_size(host, 1160, 760);
  const auto unresolved = recover_file_ops(store, events);
  browse.refresh(store);
  listener = events.subscribe([this](const edit_event &event) {
    if(!std::holds_alternative<live_edit>(event) && host) refresh();
  });
  bind_input(GTK_WIDGET(host), {.key = [this](guint key, GdkModifierType modifiers) {
    if(room)
    {
      if(key == GDK_KEY_Escape) return return_to_library();
      if(key == GDK_KEY_Page_Down || key == GDK_KEY_Page_Up)
      {
        if(!grid->step(key == GDK_KEY_Page_Down ? 1 : -1)) return false;
        return edit_image(*browse.anchor());
      }
      return false;
    }
    if(key == GDK_KEY_o && modifiers == GDK_CONTROL_MASK) { select_files(); return true; }
    if(modifiers) return false;
    if(key == GDK_KEY_r || (key >= GDK_KEY_0 && key <= GDK_KEY_5))
    {
      rate(browse.freeze(), key == GDK_KEY_r ? -1 : int(key - GDK_KEY_0));
      return true;
    }
    if(key == GDK_KEY_Return && browse.anchor()) return edit_image(*browse.anchor());
    return false;
  }});
  mount();
  if(!unresolved.empty()) report(_("file operations need attention"));
  gtk_window_present(host);
}

lighttable::~lighttable()
{
  listener.reset();
  if(timer) g_source_remove(timer);
  if(importing) importing->cancel();
  grid.reset();
  room.reset();
  if(host)
  {
    unbind_input(GTK_WIDGET(host));
    g_object_remove_weak_pointer(G_OBJECT(host), reinterpret_cast<gpointer *>(&host));
    gtk_window_destroy(host);
  }
}

void lighttable::report(const std::string &message)
{
  if(host && status) gtk_label_set_text(status, message.c_str());
}

void lighttable::mount()
{
  auto load = [path = database, engine = execution](const browse_page &row, int size, std::stop_token stop) {
    auto store = catalog_store::read_only(path);
    auto ticket = capture_thumbnail(store, row, 0, thumbnail_kind::edited, size,
        bind_target({DT_COLORSPACE_LIN_REC709, "", DT_INTENT_RELATIVE_COLORIMETRIC, 0, 203}));
    return render_thumbnail(std::move(ticket), stop, engine);
  };
  grid = std::make_unique<thumb_table>(browse, workers, std::move(load),
                                       [this](version_id id) { edit_image(id); });
  if(room)
  {
    grid->filmstrip(7);
    gtk_box_append(room->footer(), grid->widget());
    auto *back = gtk_button_new_with_label(_("lighttable"));
    g_signal_connect(back, "clicked", G_CALLBACK(+[](GtkButton *, lighttable *self) {
      self->return_to_library();
    }), this);
    gtk_box_prepend(room->toolbar(), back);
    return;
  }

  auto *center = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
  auto shell = show_workspace(host, center);
  shell.show_sidebar(shell.left, false);
  shell.show_sidebar(shell.right, false);
  auto *name = gtk_label_new("darktable");
  gtk_widget_add_css_class(name, "wordmark");
  gtk_box_append(shell.toolbar, name);
  auto *add = _button(shell.toolbar, _("import"), G_CALLBACK(+[](GtkButton *, lighttable *s) {
    s->select_files();
  }), this);
  gtk_widget_add_css_class(add, "suggested-action");
  _button(shell.toolbar, _("darkroom"), G_CALLBACK(+[](GtkButton *, lighttable *s) {
    if(auto id = s->browse.anchor()) s->edit_image(*id);
  }), this);
  auto *rejected = gtk_check_button_new_with_label(_("hide rejected"));
  gtk_check_button_set_active(GTK_CHECK_BUTTON(rejected), browse.filter().hide_rejected);
  g_signal_connect(rejected, "toggled", G_CALLBACK(+[](GtkCheckButton *button, lighttable *s) {
    auto next = s->browse.filter();
    next.hide_rejected = gtk_check_button_get_active(button);
    s->filter(std::move(next));
  }), this);
  gtk_box_append(shell.toolbar, rejected);
  auto *group = gtk_check_button_new_with_label(_("group versions"));
  gtk_check_button_set_active(GTK_CHECK_BUTTON(group), browse.filter().group_sources);
  g_signal_connect(group, "toggled", G_CALLBACK(+[](GtkCheckButton *button, lighttable *s) {
    auto next = s->browse.filter();
    next.group_sources = gtk_check_button_get_active(button);
    s->filter(std::move(next));
  }), this);
  gtk_box_append(shell.toolbar, group);
  auto *expand = _button(shell.toolbar, _("expand group"), G_CALLBACK(+[](GtkButton *, lighttable *s) {
    const auto id = s->browse.anchor();
    if(!id || !s->browse.filter().group_sources) return;
    const auto row = s->browse.page(*s->browse.position(*id), 1);
    if(s->browse.expand(row.cell(0), !row.rows.front().expanded)) s->grid->refresh();
  }), this);
  g_object_bind_property(group, "active", expand, "visible", G_BINDING_SYNC_CREATE);
  auto *cull = gtk_toggle_button_new_with_label(_("culling"));
  g_signal_connect(cull, "toggled", G_CALLBACK(+[](GtkToggleButton *button, lighttable *s) {
    s->grid->cull(gtk_toggle_button_get_active(button) ? 2 : 0);
  }), this);
  gtk_box_append(shell.toolbar, cull);

  empty = gtk_box_new(GTK_ORIENTATION_VERTICAL, 14);
  gtk_widget_set_halign(empty, GTK_ALIGN_CENTER);
  gtk_widget_set_valign(empty, GTK_ALIGN_CENTER);
  gtk_widget_set_vexpand(empty, true);
  auto *icon = gtk_image_new_from_icon_name("folder-pictures-symbolic");
  gtk_image_set_pixel_size(GTK_IMAGE(icon), 52);
  gtk_box_append(GTK_BOX(empty), icon);
  auto *headline = gtk_label_new(_("no photographs in this collection"));
  gtk_widget_add_css_class(headline, "title-2");
  gtk_box_append(GTK_BOX(empty), headline);
  _button(GTK_BOX(empty), _("choose photographs"), G_CALLBACK(+[](GtkButton *, lighttable *s) {
    s->select_files();
  }), this);
  gtk_box_append(GTK_BOX(center), empty);
  gtk_box_append(GTK_BOX(center), grid->widget());
  bind_transfer(center, [this](transfer_payload payload, auto) {
    if(auto *files = std::get_if<local_files>(&payload)) return import_files(std::move(*files));
    return false;
  });
  status = GTK_LABEL(gtk_label_new(nullptr));
  gtk_label_set_ellipsize(status, PANGO_ELLIPSIZE_MIDDLE);
  gtk_label_set_xalign(status, 0);
  gtk_widget_set_hexpand(GTK_WIDGET(status), true);
  gtk_box_append(shell.bottom, GTK_WIDGET(status));
  gtk_box_append(shell.bottom, gtk_label_new(_("0–5 rate    R reject    enter open")));
  refresh();
}

void lighttable::select_files()
{
  choose_files(GTK_WIDGET(host), file_choice::open_many, _("import photographs"), [this](file_reply reply) {
    if(!reply.error.empty()) report(reply.error);
    else if(!reply.paths.empty()) import_files(std::move(reply.paths));
  });
}

bool lighttable::busy() const
{
  return importing || (room && room->busy()) || (grid && grid->busy());
}

bool lighttable::import_files(std::vector<std::filesystem::path> files, bool edit_single)
{
  if(importing || files.empty() || room) return false;
  jump = edit_single && files.size() == 1;
  importing = workers.submit([files = std::move(files)](std::stop_token stop) {
    std::vector<photo_import> batch;
    for(const auto &file : files) batch.push_back(prepare_import(file, stop));
    return batch;
  });
  if(!importing) return false;
  report(_("importing photographs…"));
  timer = g_timeout_add(16, [](gpointer data) -> gboolean {
    auto *s = static_cast<lighttable *>(data);
    if(s->host) s->poll();
    if(s->host && s->importing) return G_SOURCE_CONTINUE;
    s->timer = 0;
    return G_SOURCE_REMOVE;
  }, this);
  return true;
}

void lighttable::poll()
{
  const auto state = importing->status();
  if(state == job_status::accepted || state == job_status::running) return;
  auto job = std::move(*importing);
  importing.reset();
  try
  {
    const auto ids = import_photos(store, events, job.get());
    if(jump) edit_image(ids.front());
    else refresh();
  }
  catch(const std::exception &error) { report(error.what()); }
}

void lighttable::filter(browse_query next)
{
  browse.refresh(store, std::move(next));
  grid->refresh();
  if(!room)
  {
    gtk_widget_set_visible(empty, !browse.size());
    gtk_widget_set_visible(grid->widget(), browse.size() != 0);
    report(std::to_string(browse.size()) + " " + ngettext("photograph", "photographs", browse.size()));
  }
}

void lighttable::refresh()
{
  filter(browse.filter());
}

void lighttable::rate(const browse_targets &targets, int stars)
{
  try
  {
    if(stars < 0) change_facts(store, events, targets.versions, {.rejected=true});
    else change_facts(store, events, targets.versions, {.rating=stars, .rejected=false});
  }
  catch(const std::exception &error) { report(error.what()); }
}

bool lighttable::edit_image(version_id id)
{
  if(importing || !browse.focus({browse.generation(), id})) return false;
  if(!room)
  {
    cancel_dialog(GTK_WIDGET(host));
    grid.reset();
    empty = nullptr;
    status = nullptr;
    room = std::make_unique<darkroom>(gtk_window_get_application(host), store, events, workers, host, execution);
    mount();
  }
  return room->open(id);
}

bool lighttable::return_to_library()
{
  if(!room || !room->save()) return false;
  grid.reset();
  room.reset();
  mount();
  return true;
}
}
