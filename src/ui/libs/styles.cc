/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ui/gui/presets.hpp"
#include "ui/gui/view_router.hpp"
#include "ui/views/darkroom.hpp"

#include <algorithm>
#include <glib/gi18n.h>

namespace dt
{
namespace
{
const setting<int> mode{
  "plugins/lighttable/style", "applymode", N_ ("mode"), 0, 0, 1
};
const setting<bool> hide_preview{ "ui_last", "styles_hide_preview",
                                  N_ ("hide preview") };
const setting<bool> duplicate{ "ui_last", "styles_create_duplicate",
                               N_ ("create duplicate") };

struct style_panel
{
  desk &d;
  GtkBox *box = GTK_BOX (gtk_box_new (GTK_ORIENTATION_VERTICAL, 4));
  GtkListBox *list = GTK_LIST_BOX (gtk_list_box_new ());
  GtkPicture *preview = GTK_PICTURE (gtk_picture_new ());
  GtkCheckButton *hide, *copy;
  GtkWidget *apply, *create, *change, *remove, *send;
  gtk::connections links;
  std::vector<std::string> names;
  gtk::source next_dialog;
  std::optional<job<thumbnail_result>> task;
  gtk::wakeup complete{
    [this]
      {
        if (auto ready = take_finished (task))
          {
            const auto reply = ready->get ();
            g_autoptr (GdkTexture) image = frame_texture (reply.frame);
            gtk_picture_set_paintable (preview, GDK_PAINTABLE (image));
          }
      }
  };

  explicit style_panel (desk &owner) : d (owner) {}
  ~style_panel ()
  {
    if (task)
      task->cancel ();
  }

  std::string
  selected () const
  {
    auto *row = gtk_list_box_get_selected_row (list);
    if (!row)
      return {};
    return names.at (gtk_list_box_row_get_index (row));
  }

  void
  refresh ()
  {
    const auto name = selected ();
    auto next = style_names (d.store ());
    if (next != names)
      {
        gtk_list_box_remove_all (list);
        names = std::move (next);
        for (const auto &entry : names)
          {
            auto *label = gtk_label_new (entry.c_str ());
            gtk_label_set_ellipsize (GTK_LABEL (label), PANGO_ELLIPSIZE_END);
            gtk_label_set_xalign (GTK_LABEL (label), 0);
            gtk_list_box_append (list, label);
            if (name == entry)
              gtk_list_box_select_row (
                  list, GTK_LIST_BOX_ROW (gtk_widget_get_parent (label)));
          }
      }
    show ();
  }

  void
  show ()
  {
    const auto name = selected ();
    const auto targets = d.targets (false);
    gtk_widget_set_sensitive (apply,
                              !name.empty () && !targets.versions.empty ());
    gtk_widget_set_sensitive (create, !targets.versions.empty ());
    for (auto *w : { remove, send, change })
      gtk_widget_set_sensitive (w, !name.empty ());
    if (task)
      task->cancel ();
    task.reset ();
    gtk_picture_set_paintable (preview, nullptr);
    const bool visible = !gtk_check_button_get_active (hide);
    gtk_widget_set_visible (GTK_WIDGET (preview), visible);
    if (!visible || name.empty () || targets.versions.empty ())
      return;
    const auto version = find_version (d.store (), targets.versions.front ());
    if (!version || !version->head)
      return;
    const auto style = load_style (d.store (), name);
    const auto how = paste_mode (d.settings ().get (mode));
    const auto extent = 220 * gtk_widget_get_scale_factor (GTK_WIDGET (box));
    std::optional<document_data> live;
    if (auto *room = d.editor (); room && room->current ())
      {
        const auto &doc = room->current ()->document;
        live.emplace (doc.version (), doc.editor.current (), doc.resources);
      }
    task = d.workers ().submit (
        [version = *version, path = d.store ().file (), live,
         monitor = d.monitor (), engine = d.engine (), style, how,
         extent] (std::stop_token stop)
          {
            auto store = catalog_store::read_only (path);
            auto document = live ? *live : read_document (store, version.id);
            const auto result
                = checked (preview_style (document.root, style.fragment, how));
            auto &resources = document.resources;
            resources.assets.insert_range (style.resources.assets);
            resources.revisions.insert_range (style.resources.revisions);
            for (const auto &[id, binding] : style.resources.originals)
              if (!resources.originals.contains (id))
                {
                  auto file = resolve_source (store, id);
                  if (auto *source = std::get_if<resolved_source> (&file))
                    resources.originals.emplace (id, source->source);
                }
            if (!resources.originals.at (document.version.source))
              throw unavailable_original ();
            return render_thumbnail (
                std::make_shared<const thumbnail_request> (
                    browse_cell{}, document.version, thumbnail_kind::edited,
                    extent, monitor, result, std::move (resources)),
                stop, engine);
          },
        complete.remote ());
  }

  void
  use ()
  {
    const auto targets = freeze_style_targets (d.store (), d.targets (false));
    apply_parts (d, targets, load_style (d.store (), selected ()),
                 paste_mode (d.settings ().get (mode)),
                 !d.editor () && gtk_check_button_get_active (copy));
  }

  void
  create_from (browse_targets targets)
  {
    const auto id = targets.versions.back ();
    targets.versions.pop_back ();
    auto source = source_parts (d, { targets.generation, { id } });
    edit_style_dialog (
        d, GTK_WIDGET (box), std::move (source), {},
        [this, remaining = std::move (targets)] () mutable
          {
            if (!remaining.versions.empty ())
              next_dialog = gtk::idle (
                  [this, targets = std::move (remaining)] () mutable
                    { create_from (std::move (targets)); });
          });
  }

  void
  build ()
  {
    auto *root = GTK_WIDGET (box);
    auto *search = gtk_search_entry_new ();
    gtk_search_entry_set_placeholder_text (GTK_SEARCH_ENTRY (search),
                                           _ ("filter style names"));
    gtk_box_append (box, search);
    auto *scroll = gtk_scrolled_window_new ();
    gtk_widget_set_size_request (scroll, -1, 110);
    gtk_scrolled_window_set_child (GTK_SCROLLED_WINDOW (scroll),
                                   GTK_WIDGET (list));
    gtk_box_append (box, scroll);
    gtk_list_box_set_activate_on_single_click (list, false);
    hide = recipe_check (box, _ (hide_preview.label),
                         d.settings ().get (hide_preview));
    gtk_widget_set_size_request (GTK_WIDGET (preview), -1, 125);
    gtk_box_append (box, GTK_WIDGET (preview));
    copy = recipe_check (box, _ (duplicate.label),
                         d.settings ().get (duplicate));
    gtk_widget_set_visible (GTK_WIDGET (copy), !d.editor ());
    links.push_back (gtk::connect (
        copy, "toggled",
        [this]
          {
            d.settings ().set (duplicate,
                               bool (gtk_check_button_get_active (copy)));
          }));
    auto *chooser = bauhaus::chooser (
        _ ("mode"), { { 0, _ ("append") }, { 1, _ ("overwrite") } },
        d.settings ().get (mode),
        [this] (int value)
          {
            d.settings ().set (mode, value);
            show ();
          });
    gtk_box_append (box, chooser);
    const auto line = [&]
      {
        auto *row = GTK_BOX (gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 3));
        gtk_box_set_homogeneous (row, true);
        gtk_box_append (box, GTK_WIDGET (row));
        return row;
      };
    auto *row = line ();
    const auto button = [&] (const char *title, std::function<void ()> run)
      {
        auto *w = gtk_button_new_with_label (title);
        gtk_label_set_ellipsize (
            GTK_LABEL (gtk_button_get_child (GTK_BUTTON (w))),
            PANGO_ELLIPSIZE_END);
        gtk_box_append (row, w);
        links.push_back (gtk::connect (w, "clicked", std::move (run)));
        return w;
      };
    create = button (_ ("create..."),
                     [this]
                       {
                         auto targets = d.targets (false);
                         std::ranges::reverse (targets.versions);
                         create_from (std::move (targets));
                       });
    change = button (_ ("edit..."),
                     [this, root]
                       {
                         edit_style_dialog (
                             d, root, load_style (d.store (), selected ()),
                             selected ());
                       });
    remove = button (_ ("remove"),
                     [this, root]
                       {
                         auto name = selected ();
                         confirm (root, _ ("delete style?"), name.c_str (),
                                  [this, name]
                                    {
                                      remove_style (d.store (), name);
                                      d.events ().publish (catalog_change{});
                                    });
                       });
    row = line ();
    button (_ ("import..."),
            [this, root]
              {
                import_recipe_dialog (
                    root, d.store (), {},
                    [this] { d.events ().publish (catalog_change{}); });
              });
    send = button (
        _ ("export..."), [this, root]
          { export_recipe_dialog (root, d.store (), { {}, selected () }); });
    row = line ();
    apply = button (_ ("apply"), [this] { use (); });
    links.push_back (gtk::connect (list, "row-activated", [this] { use (); }));
    links.push_back (gtk::connect (list, "row-selected", [this] { show (); }));
    links.push_back (gtk::connect (
        hide, "toggled",
        [this]
          {
            d.settings ().set (hide_preview,
                               bool (gtk_check_button_get_active (hide)));
            show ();
          }));
    links.push_back (gtk::connect (
        search, "activate",
        [this, search]
          {
            const auto name = gtk_editable_get_text (GTK_EDITABLE (search));
            const auto it = std::ranges::find (names, name);
            if (it != names.end ())
              {
                gtk_list_box_select_row (list, gtk_list_box_get_row_at_index (
                                                   list, it - names.begin ()));
                use ();
              }
          }));
    links.push_back (gtk::connect (
        search, "search-changed",
        [this, search]
          {
            const auto *query = gtk_editable_get_text (GTK_EDITABLE (search));
            for (int i = 0;
                 auto *item = gtk_list_box_get_row_at_index (list, i); ++i)
              gtk_widget_set_visible (
                  GTK_WIDGET (item),
                  g_str_match_string (query, names.at (i).c_str (), true));
          }));
  }
};

panel_instance
_styles (desk &d)
{
  auto s = std::make_shared<style_panel> (d);
  s->build ();
  return { GTK_WIDGET (s->box), s, [s] { s->refresh (); } };
}
}

namespace parts
{
extern const part recipes{
  .panels
  = { { .name = "styles",
        .label = N_ ("styles"),
        .views = { "lighttable", "darkroom" },
        .side = panel_side::right,
        .position = 25,
        .build = _styles,
        .expanded = false,
        .help = "module-reference/utility-modules/shared/styles/" } }
};
}
}
