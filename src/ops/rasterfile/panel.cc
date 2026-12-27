/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "settings.h"
#include "ui/gtk_ffi.hpp"
#include "ui/gui/view_router.hpp"
#include "ui/masks/tree.hpp"
#include "ui/panels/operation_gui.hpp"

#include <glib/gi18n.h>

namespace dt
{
namespace
{
const setting<std::string> root_folder{ .group = "plugins/darkroom/segments",
                                        .key = "def_path",
                                        .label
                                        = N_ ("raster mask files root folder"),
                                        .initial = "$(home)",
                                        .path = file_choice::folder };
const setting<bool> editable{ .group = "plugins/darkroom/segments",
                              .key = "editable",
                              .label
                              = N_ ("keep raster mask channels editable") };
}

namespace parts
{
extern const part rasterfile{ .settings
                              = { { "rasterfile",
                                    N_ ("external raster masks"),
                                    { &root_folder, &editable } } } };
}

namespace ops
{
namespace
{
namespace fs = std::filesystem;
using s = rasterfile_settings;
using result = std::variant<rasterfile_import, std::vector<stroke>>;

rasterfile_import
_read (const fs::path &path, const fs::path &root, bool keep, s::channels mode)
{
  const auto file = fs::canonical (path);
  if (keep)
    {
      const auto relative = file.lexically_relative (fs::canonical (root));
      if (relative.empty () || *relative.begin () == "..")
        throw std::invalid_argument (
            _ ("selected file not within raster masks root folder"));
    }
  if (!fs::is_regular_file (file))
    throw std::invalid_argument (_ ("select a PNG or PFM file"));
  auto bytes = pinned_asset::read (file);
  if (!bytes)
    throw std::runtime_error (_ ("cannot read raster mask"));
  return import_rasterfile (std::move (*bytes), mode,
                            keep ? file.filename ().string () : std::string{});
}

std::string
_description (const s &p)
{
  if (!p.source)
    return _ ("no mask imported");
  if (!p.file.empty ())
    {
      g_autofree auto *name = g_filename_display_name (p.file.c_str ());
      g_autofree auto *text = g_strdup_printf (_ ("folder: %s"), name);
      return text;
    }
  const auto &b = p.source->bytes;
  g_autofree auto *text
      = g_strdup_printf (_ ("mask %02x%02x%02x%02x, %d x %d"), b[0], b[1],
                         b[2], b[3], p.width, p.height);
  return text;
}

struct panel
{
  panel_context context;
  instance_id id;
  GtkWidget *button = gtk_button_new_from_icon_name ("folder-open-symbolic");
  GtkLabel *info = GTK_LABEL (gtk_label_new (nullptr));
  GtkWidget *vectorize = gtk_button_new_with_label (_ ("vectorize"));
  GtkLabel *notice = GTK_LABEL (gtk_label_new (nullptr));
  gtk::connections links{};
  std::optional<job<result>> work{};
  std::optional<valid_edit> requested{};
  std::optional<gtk::wakeup> done{};
  std::shared_ptr<canvas_claim> preview{};
  std::int64_t last = 0;

  bool
  keep () const
  {
    return context.preferences && context.preferences->get (editable);
  }

  void
  report (const char *text)
  {
    gtk_label_set_text (notice, text);
    gtk_widget_set_visible (GTK_WIDGET (notice), *text);
  }

  void
  cancel ()
  {
    cancel_dialog (button);
    requested.reset ();
    if (auto old = std::exchange (work, {}))
      old->cancel ();
    report ("");
  }

  void
  focus ()
  {
    if (!context.take_canvas || preview || !context.find (id))
      return;
    preview = context.take_canvas (
        { .view =
              [this] (render_options &options)
            {
              if (const auto *item = context.find (id); item && item->enabled)
                options.view = view_of<s> (id, rasterfile_view{});
            },
          .ended = [this] { preview.reset (); } });
  }

  void
  refresh (const instance &item)
  {
    cancel ();
    const auto settings = item.params.as<s> ();
    gtk_label_set_text (info, _description (settings).c_str ());
    gtk_widget_set_sensitive (vectorize, settings.source && context.workers
                                             && context.asset
                                             && !item.mask_locked);
    gtk_widget_set_tooltip_text (
        button,
        keep () ? _ ("select a PNG or PFM file from the raster mask root "
                     "folder\nthe original channels are stored with the edit")
                : _ ("import a PNG or PFM file as a raster mask\nthe selected "
                     "channels are stored as gray with the edit"));
  }

  void
  finish ()
  {
    auto ready = take_finished (work);
    const auto *item = context.find (id);
    if (!ready || !item || requested != context.editor.current ())
      return;
    requested.reset ();
    try
      {
        auto output = ready->get ();
        if (auto *imported = std::get_if<rasterfile_import> (&output))
          {
            context.own_asset (std::move (imported->data));
            const auto changed = context.actions.send (
                context.editor.id (),
                replace_settings{ id,
                                  std::move (imported->settings),
                                  {},
                                  activation::always });
            if (done && changed == action_result::rejected)
              report (_ ("cannot replace the raster mask"));
            return;
          }
        auto &paths = std::get<std::vector<stroke>> (output);
        if (paths.empty ())
          {
            report (_ ("no mask extracted from the raster file\nmake sure the "
                       "masks have proper contrast"));
            return;
          }
        masks::tree tree (*context.editor.current (), *item, last);
        tree.change.blend_enabled = item->blend_enabled;
        for (auto &path : paths)
          {
            const auto key = tree.create (mask{ id, std::move (path) });
            tree.write (key).name = std::string (_ ("path raster")) + " "
                                    + std::to_string (key.value);
          }
        const auto action = context.actions.send (context.editor.id (),
                                                  std::move (tree.change));
        if (!done)
          return;
        if (action == action_result::rejected)
          report (_ ("cannot add paths at this stage"));
        else
          {
            g_autofree auto *message = g_strdup_printf (
                ngettext ("%d mask extracted from the raster file",
                          "%d masks extracted from the raster file",
                          paths.size ()),
                int (paths.size ()));
            report (message);
          }
      }
    catch (const std::exception &e)
      {
        report (_ (e.what ()));
      }
  }

  void
  start (std::function<result (std::stop_token)> task)
  {
    cancel ();
    requested = context.editor.current ();
    work = context.workers->submit (std::move (task), done->remote ());
    if (!work)
      report (_ ("image queue closed"));
  }

  void
  choose ()
  {
    if (!context.find (id) || !context.workers || !context.own_asset)
      return;
    cancel ();
    const auto value = context.preferences
                           ? context.preferences->get (root_folder)
                           : root_folder.initial;
    const fs::path root = value == "$(home)" ? g_get_home_dir () : value;
    if (keep () && root.empty ())
      {
        report (_ ("raster mask files root folder not defined"));
        return;
      }
    choose_files (button, file_choice::open, _ ("select raster mask file"),
                  [this, root, retain = keep ()] (file_reply reply)
                    {
                      const auto p = context.find<s> (id);
                      if (!p)
                        return;
                      if (!reply.error.empty ())
                        report (reply.error.c_str ());
                      else if (!reply.paths.empty ())
                        start ([root, retain, path = reply.paths.front (),
                                mode = p->mode] (std::stop_token)
                                 { return _read (path, root, retain, mode); });
                    },
                  {}, { _ ("raster mask"), { "png", "pfm" }, root });
  }

  void
  trace ()
  {
    const auto p = context.find<s> (id);
    if (!p || !p->source || !context.asset || !context.workers)
      return;
    start ([params = *p, data = context.asset (*p->source)] (std::stop_token)
             { return rasterfile_paths (params, data); });
  }
};

}

panel_content
rasterfile_panel (const panel_context &context, instance_id id)
{
  auto fields = field_panel (context, id);
  auto state = std::make_shared<panel> (context, id);
  auto &p = *state;
  auto *box = GTK_BOX (fields.widget);
  auto *row = gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 4);
  gtk_box_append (GTK_BOX (row), p.button);
  gtk_box_append (GTK_BOX (row), GTK_WIDGET (p.info));
  gtk_box_append (box, row);
  gtk_box_append (box, p.vectorize);
  gtk_box_append (box, GTK_WIDGET (p.notice));
  gtk_label_set_xalign (p.info, 0);
  gtk_label_set_ellipsize (p.info, PANGO_ELLIPSIZE_MIDDLE);
  gtk_widget_set_hexpand (GTK_WIDGET (p.info), true);
  gtk_label_set_wrap (p.notice, true);
  gtk_widget_set_sensitive (p.button, context.workers && context.own_asset);
  gtk_accessible_update_property (GTK_ACCESSIBLE (p.button),
                                  GTK_ACCESSIBLE_PROPERTY_LABEL,
                                  _ ("select raster mask file"), -1);
  gtk_widget_set_tooltip_text (GTK_WIDGET (p.info),
                               _ ("the raster mask this instance "
                                  "uses\nimporting another file replaces it"));
  gtk_widget_set_tooltip_text (
      p.vectorize, _ ("vectorize the current bitmap and create corresponding "
                      "path masks in the mask manager"));
  p.done.emplace (
      [weak = std::weak_ptr (state)]
        {
          if (auto self = weak.lock ())
            self->finish ();
        });
  p.links.push_back (
      gtk::connect (p.button, "clicked", [&p] { p.choose (); }));
  p.links.push_back (
      gtk::connect (p.vectorize, "clicked", [&p] { p.trace (); }));
  auto *focus = gtk_event_controller_focus_new ();
  p.links.push_back (gtk::connect (focus, "enter", [&p] { p.focus (); }));
  p.links.push_back (
      gtk::connect (focus, "leave", [&p] { p.preview.reset (); }));
  gtk_widget_add_controller (fields.widget, focus);
  p.refresh (present (context.find (id)));
  fields.unbind = [state, unbind = std::move (fields.unbind)]
    {
      state->links.clear ();
      state->preview.reset ();
      state->cancel ();
      state->done.reset ();
      unbind ();
    };
  fields.refresh
      = [state, refresh = std::move (fields.refresh)] (const instance &item)
    {
      if (!state->done)
        return;
      refresh (item);
      state->refresh (item);
    };
  fields.reset = [state]
    {
      if (state->done)
        state->cancel ();
    };
  return fields;
}
}
}
