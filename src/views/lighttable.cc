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
#include <cmath>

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
  std::string warning;
  try
  {
    preferences = load_preferences();
    execution = std::make_shared<render_dispatch>(preferences.execution);
    warning = apply_theme(gtk_widget_get_display(GTK_WIDGET(host)), preferences.theme);
  }
  catch(const std::exception &error)
  {
    preferences = {};
    execution = std::make_shared<render_dispatch>();
    warning = error.what();
  }
  const auto unresolved = recover_file_ops(store, events);
  browse.refresh(store);
  listener = events.subscribe([this](const edit_event &event) {
    if(!std::holds_alternative<live_edit>(event) && host) refresh();
  });
  bind_input(GTK_WIDGET(host), {.key = [this](guint key, GdkModifierType modifiers) {
    if(key == GDK_KEY_e && modifiers == GDK_CONTROL_MASK) { select_export(); return true; }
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
  screen = std::make_unique<window_display>(host, preferences.monitor, [this](const display_output &previous) {
    const auto &next = screen->output();
    if(grid && (next.device != previous.device || next.scale != previous.scale)) grid->set_loader(thumbnails());
  });
  mount();
  if(!warning.empty()) report(warning);
  if(!unresolved.empty()) report(_("file operations need attention"));
  gtk_window_present(host);
}

lighttable::~lighttable()
{
  listener.reset();
  if(timer) g_source_remove(timer);
  if(importing) importing->cancel();
  screen.reset();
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
  if(!host || !status) return;
  g_autofree char *text = g_utf8_make_valid(message.c_str(), message.size());
  gtk_label_set_text(status, text);
}

thumb_table::loader lighttable::thumbnails() const
{
  return [path = database, engine = execution, output = screen->output()]
         (const browse_page &row, int size, std::stop_token stop) {
    auto store = catalog_store::read_only(path);
    auto ticket = capture_thumbnail(store, row, 0, thumbnail_kind::edited, std::ceil(size * output.scale),
                                    output.device);
    return render_thumbnail(std::move(ticket), stop, engine);
  };
}

void lighttable::mount()
{
  grid = std::make_unique<thumb_table>(browse, workers, thumbnails(),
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
    room->set_monitor(preferences.monitor);
    mount_jobs(room->footer());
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
  _button(shell.toolbar, _("preferences"), G_CALLBACK(+[](GtkButton *, lighttable *s) {
    s->configure();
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
  mount_jobs(shell.bottom);
  refresh();
}

void lighttable::configure()
{
  show_preferences(host, preferences, [this](desktop_preferences next) {
    auto engine = std::make_shared<render_dispatch>(next.execution);
    auto *display = gtk_widget_get_display(GTK_WIDGET(host));
    const auto error = apply_theme(display, next.theme);
    if(!error.empty()) throw std::invalid_argument(error);
    try { save_preferences(next); }
    catch(...)
    {
      (void)apply_theme(display, preferences.theme);
      throw;
    }
    preferences = std::move(next);
    execution = std::move(engine);
    grid.reset();
    screen->prefer(preferences.monitor);
    mount();
  });
}

bool lighttable::busy() const
{
  return importing || !exporting.empty() || (room && room->busy()) || (grid && grid->busy());
}

bool lighttable::import_files(std::vector<std::filesystem::path> files, bool edit_single)
{
  return start_import(std::move(files), preferences.imports, edit_single);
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
