/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "views/darkroom.hpp"
#include "develop/imageop_gui.hpp"
#include "gui/workspace.hpp"

#include <glib/gi18n.h>
#include <algorithm>
#include <limits>
#include <utility>

namespace dt
{
static bound_target _profile(dt_colorspaces_color_profile_type_t type)
{
  return bind_target({type, "", DT_INTENT_RELATIVE_COLORIMETRIC, 0, DT_HDR_REFERENCE_WHITE_NITS});
}

darkroom::darkroom(GtkApplication *app, catalog_store &store, edit_events &events, work_queue &workers,
                   GtkWindow *host)
  : store(store), events(events), workers(workers), images(events), owned(!host),
    primary{host ? host : open_window(app, "darktable"), nullptr, {},
            {_profile(DT_COLORSPACE_LIN_REC709), {}}},
    proof{nullptr, nullptr, {}, {primary.targets.monitor, _profile(DT_COLORSPACE_SRGB)}}
{
  g_object_add_weak_pointer(G_OBJECT(primary.window), reinterpret_cast<gpointer *>(&primary.window));
  auto shell = show_workspace(primary.window, gtk_box_new(GTK_ORIENTATION_VERTICAL, 0));
  shell.show_sidebar(shell.left, false);
  layout = gtk_window_get_child(primary.window);
  controls = shell.right;
  center = GTK_BOX(shell.center);
  status = GTK_LABEL(gtk_label_new(nullptr));
  gtk_box_append(shell.bottom, GTK_WIDGET(status));
  const auto button = [&](const char *name, GCallback callback) {
    auto *widget = gtk_button_new_with_label(name);
    g_signal_connect(widget, "clicked", callback, this);
    gtk_box_append(shell.toolbar, widget);
  };
  button(_("undo"), G_CALLBACK(+[](GtkButton *, darkroom *room) { room->history(false); }));
  button(_("redo"), G_CALLBACK(+[](GtkButton *, darkroom *room) { room->history(true); }));
  button(_("save"), G_CALLBACK(+[](GtkButton *, darkroom *room) { (void)room->save(); }));
  button(_("add exposure"), G_CALLBACK(+[](GtkButton *, darkroom *room) { room->add_exposure(); }));
  button(_("fit"), G_CALLBACK(+[](GtkButton *, darkroom *room) {
    if(auto *canvas = room->canvas()) fit_canvas(canvas);
  }));
  button(_("soft proof"), G_CALLBACK(+[](GtkButton *, darkroom *room) {
    room->show_proof(room->proof.targets);
  }));
  bind_input(layout, {.key = [this](guint key, GdkModifierType modifiers) {
    if(key == GDK_KEY_z && (modifiers == GDK_CONTROL_MASK
                            || modifiers == (GDK_CONTROL_MASK | GDK_SHIFT_MASK)))
      history(modifiers & GDK_SHIFT_MASK);
    else if(key == GDK_KEY_s && modifiers == GDK_CONTROL_MASK) (void)save();
    else return false;
    return true;
  }});
  listener = events.subscribe([this](const edit_event &event) {
    const auto *change = std::get_if<live_edit>(&event);
    if(!change || !primary.window || !current() || change->session != current()->document.editor.id())
      return;
    refresh_controls();
    request(primary);
    request(proof);
  });
  g_signal_connect(primary.window, "close-request", G_CALLBACK(+[](GtkWindow *, darkroom *room) -> gboolean {
    if(!room->save()) return true;
    room->disconnect();
    return false;
  }), this);
  gtk_window_present(primary.window);
}

void darkroom::disconnect()
{
  listener.reset();
  if(timer) g_source_remove(std::exchange(timer, 0));
  if(pending) pending->result.cancel();
  pending.reset();
  if(primary.view) primary.view->hide();
  if(proof.view) proof.view->hide();
  if(proof.window)
  {
    g_object_remove_weak_pointer(G_OBJECT(proof.window), reinterpret_cast<gpointer *>(&proof.window));
    gtk_window_destroy(std::exchange(proof.window, nullptr));
  }
  if(primary.window)
  {
    g_signal_handlers_disconnect_by_data(primary.window, this);
    if(gtk_window_get_child(primary.window) == layout)
    {
      unbind_input(layout);
      for(const auto &[id, widget] : sliders) unbind_exposure(widget);
      sliders.clear();
      gtk_window_set_child(primary.window, nullptr);
    }
  }
}

darkroom::~darkroom()
{
  disconnect();
  if(primary.window)
  {
    g_object_remove_weak_pointer(G_OBJECT(primary.window), reinterpret_cast<gpointer *>(&primary.window));
    if(owned) gtk_window_destroy(primary.window);
  }
}

void darkroom::report(std::string text)
{
  message = std::move(text);
  // a save observer can close the window before save returns
  if(primary.window && gtk_window_get_child(primary.window) == layout)
    gtk_label_set_text(status, message.c_str());
}

void darkroom::history(bool forward)
{
  if(auto image = current())
    image->actions.send(image->document.editor.id(), forward ? edit_command{redo{}} : edit_command{undo{}});
}

bool darkroom::save()
{
  const auto image = current();
  if(!image) return true;
  try
  {
    if(auto drag = image->document.editor.dragging())
      image->actions.send(drag->session, end_drag{*drag, true});
    const auto previous = image->document.version().head;
    const bool stored = image->document.save(store, events);
    if(stored) report({});
    else if(image->document.version().head != previous || image->document.editor.dragging())
      report(_("new edits remain unsaved"));
    else report(_("the edit changed elsewhere"));
    return stored;
  }
  catch(const std::exception &error)
  {
    report(error.what());
    return false;
  }
}

bool darkroom::open(version_id version)
{
  if(pending) pending->result.cancel();
  pending.reset();
  try
  {
    report({});
    auto token = images.request(store, version);
    if(!token) throw std::runtime_error(_("cannot leave the current edit"));
    auto next = std::make_shared<bound_image>(store, version, events);
    const auto &document = next->document;
    const auto &file = document.resources.originals.at(document.version().source);
    if(!file) throw std::invalid_argument(_("original is offline"));
    auto load = workers.submit([source = *file, working = document.editor.current()->working]
                               (std::stop_token stop) {
      check_canceled(stop);
      return decode_source(source, decode_quality::full, working);
    });
    if(!load) throw std::runtime_error(_("image queue closed"));
    pending.emplace(*token, std::move(next), std::move(*load));
    schedule();
    return true;
  }
  catch(const std::exception &error)
  {
    if(auto token = images.requested()) images.complete(*token, {});
    report(error.what());
    return false;
  }
}

void darkroom::bind(screen &s)
{
  s.view = std::make_shared<render_view>(current()->document.editor.id(), view_id{&s == &proof ? 2u : 1u});
  if(s.canvas) bind_canvas(s.canvas, s.view);
  else
  {
    s.canvas = image_canvas(&s == &proof ? _("soft proof") : _("photograph"), s.view);
    if(&s == &proof) gtk_window_set_child(s.window, s.canvas);
    else gtk_box_append(center, s.canvas);
  }
  request(s);
}

void darkroom::add_exposure()
{
  const auto image = current();
  if(!image || last_id == std::numeric_limits<std::int64_t>::max()) return;
  const auto e = default_exposure(sliders.empty(), false, false, 0);
  image->actions.send(image->document.editor.id(), add_instance{{instance_id{++last_id}, e}});
}

void darkroom::refresh_controls(bool rebind)
{
  const auto image = current();
  auto &editor = image->document.editor;
  std::vector<instance_id> order;
  for(const auto &item : editor.current()->stack)
  {
    last_id = std::max(last_id, item.id.value);
    if(std::holds_alternative<exposure>(item.params)) order.push_back(item.id);
  }
  if(!rebind && std::ranges::equal(order, sliders, {}, std::identity{}, &decltype(sliders)::value_type::first))
    return;
  for(const auto &[id, widget] : sliders)
  {
    unbind_exposure(widget);
    gtk_box_remove(controls, widget);
  }
  sliders.clear();
  for(auto id : order)
  {
    std::string label = _("exposure");
    if(order.size() > 1) label += " " + std::to_string(sliders.size() + 1);
    auto *slider = bauhaus::slider(label.c_str(), {-18, 18, .1, 0, 3}, 0, {});
    bind_exposure(slider, editor, image->actions, events, id);
    gtk_box_append(controls, slider);
    sliders.emplace_back(id, slider);
  }
}

void darkroom::show_proof(display_targets targets)
{
  proof.targets = std::move(targets);
  if(!proof.window)
  {
    proof.canvas = nullptr;
    proof.window = open_window(gtk_window_get_application(primary.window), _("soft proof"));
    g_object_add_weak_pointer(G_OBJECT(proof.window), reinterpret_cast<gpointer *>(&proof.window));
    gtk_window_set_transient_for(proof.window, primary.window);
    gtk_window_set_destroy_with_parent(proof.window, true);
    gtk_window_set_hide_on_close(proof.window, true);
  }
  gtk_window_present(proof.window);
  if(current())
  {
    if(!proof.canvas) bind(proof);
    else request(proof);
  }
}

void darkroom::set_monitor(bound_target monitor)
{
  primary.targets.monitor = std::move(monitor);
  if(current()) request(primary);
}

void darkroom::request(screen &s)
{
  if(!s.window || !gtk_widget_get_visible(GTK_WIDGET(s.window))) return;
  try
  {
    const auto &doc = current()->document;
    render_options options{source->rgb().bounds()};
    options.display = s.targets;
    options.exposure.emplace(source->source, exposure_facts{source->facts.camera_bias});
    s.view->request(capture_request(doc.editor.current(), doc.resources, options));
    schedule();
  }
  catch(const std::exception &error)
  {
    s.view->hide();
    s.view->show();
    report(error.what());
  }
}

bool darkroom::busy() const
{
  return pending || (primary.view && primary.view->busy()) || (proof.view && proof.view->busy());
}

void darkroom::schedule()
{
  if(timer) return;
  timer = g_timeout_add(8, [](gpointer data) -> gboolean {
    auto &room = *static_cast<darkroom *>(data);
    if(room.primary.window) room.poll();
    if(room.primary.window && room.busy()) return G_SOURCE_CONTINUE;
    room.timer = 0;
    return G_SOURCE_REMOVE;
  }, this);
}

void darkroom::poll()
{
  if(pending && pending->result.status() != job_status::accepted
             && pending->result.status() != job_status::running)
  {
    auto ready = std::move(*pending);
    pending.reset();
    try
    {
      auto decoded = ready.result.get();
      if(!std::holds_alternative<image_buffer>(decoded.pixels))
        throw std::invalid_argument(_("expected a decoded RGB image"));
      // old controls can cancel their gestures while being detached
      auto previous = current();
      ready.image->actions.set_exposure_facts({decoded.facts.camera_bias});
      if(!images.complete(ready.token, ready.image))
        throw std::runtime_error(_("edit changed while opening the image"));
      source = std::move(decoded);
      refresh_controls(true);
      bind(primary);
      if(proof.window) bind(proof);
    }
    catch(const std::exception &error)
    {
      images.complete(ready.token, {});
      report(error.what());
    }
  }

  for(auto *s : {&primary, &proof})
    if(s->view && s->view->busy())
    {
      try
      {
        if(s->view->poll(workers, [input = render_input{source->source, source->rgb()}]
                         (request_ptr request, std::stop_token stop) {
          const auto image = evaluate_cpu(prepare_render(request), input);
          check_canceled(stop);
          return std::make_shared<const render_frame>(make_frame(*request, image));
        }))
          present_canvas(s->canvas);
      }
      catch(const std::exception &error) { report(error.what()); }
    }
}

GtkWindow *darkroom::window(bool secondary) const { return (secondary ? proof : primary).window; }
GtkWidget *darkroom::canvas(bool secondary) const { return (secondary ? proof : primary).canvas; }
std::shared_ptr<render_view> darkroom::view(bool secondary) const { return (secondary ? proof : primary).view; }

GtkWidget *darkroom::exposure_slider(instance_id target) const
{
  const auto it = std::ranges::find(sliders, target, &decltype(sliders)::value_type::first);
  return it == sliders.end() ? nullptr : it->second;
}
}
