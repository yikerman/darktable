/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "settings.h"
#include "ui/gtk_ffi.hpp"
#include "ui/gui/view_router.hpp"
#include "ui/panels/operation_gui.hpp"

#include <algorithm>
#include <glib/gi18n.h>
#include <set>

namespace dt
{
namespace
{
const setting<std::string> lut_root{ .group = "plugins/darkroom/lut3d",
                                     .key = "def_path",
                                     .label = N_ ("LUT 3D root folder"),
                                     .initial = "$(home)",
                                     .path = file_choice::folder };
}

namespace parts
{
extern const part lut3d{ .settings
                         = { { "lut3d", N_ ("LUT 3D"), { &lut_root } } } };
}

namespace ops
{
namespace
{
namespace fs = std::filesystem;
using paths = std::set<std::string>;

struct selection
{
  std::string relative;
  paths siblings;
  std::optional<lut3d_table> table;
  std::vector<std::string> names{};
};

selection
_read (const fs::path &root, const fs::path &file, bool load,
       std::string_view wanted)
{
  const auto base = fs::canonical (root);
  const auto target = fs::weakly_canonical (file);
  const auto relative = target.lexically_relative (base);
  if (relative.empty () || *relative.begin () == ".."
      || !g_utf8_validate (relative.c_str (), -1, nullptr))
    throw std::invalid_argument (
        _ ("select a file inside the LUT root folder"));
  selection result{ relative.generic_string (), {}, {} };
  if (load
      || (!wanted.empty () && lut3d_gmic () && fs::is_regular_file (target)))
    {
      if (!fs::is_regular_file (target))
        throw std::invalid_argument (_ ("select a LUT file"));
      auto table = read_lut3d (target, wanted);
      for (const auto &entry : table.names)
        if (!g_utf8_validate (entry.c_str (), -1, nullptr))
          throw std::invalid_argument (_ ("invalid LUT name"));
      result.names = std::move (table.names);
      if (load)
        result.table = std::move (table);
    }
  std::error_code error;
  for (const auto &entry :
       fs::directory_iterator (target.parent_path (), error))
    {
      const auto &path = entry.path ();
      if (lut3d_supported (path) && entry.is_regular_file (error)
          && g_utf8_validate (path.c_str (), -1, nullptr))
        result.siblings.insert (
            path.lexically_relative (base).generic_string ());
    }
  return result;
}

struct panel
{
  panel_context context;
  instance_id id;
  GtkWidget *button = gtk_button_new_from_icon_name ("folder-open-symbolic");
  GtkDropDown *files = GTK_DROP_DOWN (gtk_drop_down_new (
      nullptr, gtk_property_expression_new (GTK_TYPE_STRING_OBJECT, nullptr,
                                            "string")));
  GtkWidget *query = gtk_entry_new ();
  GtkListBox *list = GTK_LIST_BOX (gtk_list_box_new ());
  GtkWidget *scroll = gtk_scrolled_window_new ();
  GtkLabel *problem = GTK_LABEL (gtk_label_new (nullptr));
  gtk::connections links{};
  paths choices{};
  std::string current{}, lutname{}, collection{};
  fs::path folder{};
  bool showing = false;
  std::optional<job<selection>> task{};
  std::optional<gtk::wakeup> ready{};

  panel (const panel_context &context, instance_id id)
      : context (context), id (id)
  {
  }

  fs::path
  root () const
  {
    const auto value = context.preferences
                           ? context.preferences->get (lut_root)
                           : lut_root.initial;
    return value == "$(home)" ? g_get_home_dir () : value;
  }

  void
  report (const char *text)
  {
    gtk_label_set_text (problem, text);
    gtk_widget_set_visible (GTK_WIDGET (problem), *text);
  }

  void
  cancel ()
  {
    if (auto previous = std::exchange (task, {}))
      previous->cancel ();
  }

  void
  entries (const std::vector<std::string> &names)
  {
    showing = true;
    gtk_list_box_remove_all (list);
    gtk_editable_set_text (GTK_EDITABLE (query), "");
    for (const auto &name : names)
      {
        auto *label = gtk_label_new (name.c_str ());
        gtk_label_set_xalign (GTK_LABEL (label), 0);
        gtk_list_box_append (list, label);
      }
    gtk_widget_set_visible (query, names.size () > 100);
    gtk_widget_set_visible (scroll, names.size () > 1);
    gtk_scrolled_window_set_min_content_height (
        GTK_SCROLLED_WINDOW (scroll),
        20 * int (std::min<std::size_t> (10, names.size ())));
    showing = false;
  }

  void
  filter ()
  {
    g_autofree auto *match
        = g_utf8_casefold (gtk_editable_get_text (GTK_EDITABLE (query)), -1);
    for (int i = 0; auto *row = gtk_list_box_get_row_at_index (list, i); ++i)
      {
        const auto *label = gtk_label_get_text (
            GTK_LABEL (gtk_list_box_row_get_child (row)));
        g_autofree auto *name = g_utf8_casefold (label, -1);
        gtk_widget_set_visible (GTK_WIDGET (row),
                                std::string_view (name).contains (match));
      }
  }

  void
  build_list (GtkBox *box)
  {
    gtk_widget_add_css_class (GTK_WIDGET (list), "collection-list");
    gtk_box_prepend (box, scroll);
    gtk_box_prepend (box, query);
    gtk_scrolled_window_set_child (GTK_SCROLLED_WINDOW (scroll),
                                   GTK_WIDGET (list));
    gtk_widget_set_tooltip_text (query, _ ("enter LUT name"));
    gtk_widget_set_tooltip_text (GTK_WIDGET (list), _ ("select the LUT"));
    gtk_accessible_update_property (GTK_ACCESSIBLE (query),
                                    GTK_ACCESSIBLE_PROPERTY_LABEL,
                                    _ ("LUT name"), -1);
    gtk_accessible_update_property (GTK_ACCESSIBLE (list),
                                    GTK_ACCESSIBLE_PROPERTY_LABEL,
                                    _ ("select the LUT"), -1);
    links.push_back (gtk::connect (query, "changed", [this] { filter (); }));
    links.push_back (gtk::connect (
        list, "row-selected",
        [this] (GtkListBox *, GtkListBoxRow *row)
          {
            if (!showing && row && context.find (id)
                && choices.contains (current))
              {
                const auto *label = gtk_label_get_text (
                    GTK_LABEL (gtk_list_box_row_get_child (row)));
                if (lutname != label)
                  start (folder / current, true, label);
              }
          }));
    bind_input (
        GTK_WIDGET (list),
        { .scroll =
              [this] (pointer_sample, double, double dy)
            {
              auto *row = gtk_list_box_get_selected_row (list);
              if (!row || dy == 0)
                return false;
              const int step = dy > 0 ? 1 : -1;
              int i = gtk_list_box_row_get_index (row) + step;
              while (i >= 0 && (row = gtk_list_box_get_row_at_index (list, i)))
                {
                  if (gtk_widget_get_visible (GTK_WIDGET (row)))
                    {
                      gtk_list_box_select_row (list, row);
                      gtk_widget_grab_focus (GTK_WIDGET (row));
                      break;
                    }
                  i += step;
                }
              return true;
            },
          .capture = true,
          .discrete = true });
    entries ({});
  }

  void
  display ()
  {
    showing = true;
    auto *names = gtk_string_list_new (nullptr);
    guint index = GTK_INVALID_LIST_POSITION;
    for (const auto &s : choices)
      {
        if (current == s)
          index = g_list_model_get_n_items (G_LIST_MODEL (names));
        gtk_string_list_append (names, s.c_str ());
      }
    if (current.empty ())
      {
        index = 0;
        gtk_string_list_append (names, "");
      }
    else if (index == GTK_INVALID_LIST_POSITION)
      {
        index = g_list_model_get_n_items (G_LIST_MODEL (names));
        g_autofree auto *text = g_utf8_make_valid (current.c_str (), -1);
        gtk_string_list_append (
            names, (std::string (_ ("INVALID >> ")) + text).c_str ());
      }
    gtk_list_box_unselect_all (list);
    for (int i = 0; auto *row = gtk_list_box_get_row_at_index (list, i); ++i)
      if (lutname
          == gtk_label_get_text (GTK_LABEL (gtk_list_box_row_get_child (row))))
        gtk_list_box_select_row (list, row);
    gtk_drop_down_set_model (files, G_LIST_MODEL (names));
    g_object_unref (names);
    gtk_drop_down_set_selected (files, index);
    gtk_widget_set_sensitive (GTK_WIDGET (files),
                              !folder.empty () && !current.empty ());
    gtk_widget_set_sensitive (button, !folder.empty () && context.workers
                                          && context.own_asset);
    showing = false;
  }

  void
  start (const fs::path &file, bool load, std::string wanted = {})
  {
    cancel ();
    report ("");
    if (wanted.empty ())
      wanted = lutname;
    task = context.workers->submit (
        [base = folder, file, load, wanted = std::move (wanted)] (
            std::stop_token) { return _read (base, file, load, wanted); },
        ready->remote ());
    if (!task)
      report (_ ("image queue closed"));
  }

  void
  finish ()
  {
    auto done = take_finished (task);
    if (!done)
      return;
    auto settings = context.find<lut3d_settings> (id);
    if (!settings || folder != root ())
      return;
    try
      {
        auto selected = done->get ();
        choices.merge (selected.siblings);
        if (collection != selected.relative || !selected.table)
          {
            collection = selected.relative;
            if (!selected.names.empty () || selected.table)
              entries (selected.names);
          }
        if (selected.table)
          {
            const auto &table = *selected.table;
            settings->lutname = table.name;
            settings->level = table.level;
            settings->cube = context.own_asset (table.cube);
            settings->filepath = selected.relative;
            context.actions.send (context.editor.id (),
                                  replace_settings{ id, *settings });
            if (!ready)
              return;
            if (table.out_of_range)
              report (_ ("warning - cube LUT has values out of range [0,1]"));
          }
        display ();
      }
    catch (const std::exception &e)
      {
        display ();
        report (_ (e.what ()));
      }
  }

  void
  refresh (const lut3d_settings &settings)
  {
    cancel ();
    report ("");
    cancel_dialog (button);
    const auto base = root ();
    if (base != folder || settings.filepath.empty ())
      choices.clear ();
    if (base != folder || collection != settings.filepath)
      {
        collection.clear ();
        if (!settings.lutname.empty ())
          {
            g_autofree auto *label
                = g_utf8_make_valid (settings.lutname.c_str (), -1);
            entries ({ label });
            gtk_widget_set_visible (scroll, true);
          }
        else
          entries ({});
      }
    folder = base;
    current = settings.filepath;
    lutname = settings.lutname;
    display ();
    if (context.workers && !folder.empty () && !current.empty ()
        && (!choices.contains (current)
            || (!lutname.empty () && current != collection)))
      start (folder / current, false);
  }

  void
  choose ()
  {
    if (!context.workers || !context.own_asset || !context.find (id))
      return;
    if (folder != root ())
      refresh (present (context.find<lut3d_settings> (id)));
    if (folder.empty ())
      return;
    cancel ();
    file_filter filter{ _ ("hald CLUT (png) or 3D LUT (cube or 3dl)"),
                        { "png", "cube", "3dl" },
                        folder };
    if (lut3d_gmic ())
      {
        filter.name = _ ("hald CLUT (png), 3D LUT (cube or 3dl) or gmic "
                         "compressed LUT (gmz)");
        filter.suffixes.push_back ("gmz");
      }
    choose_files (
        button, file_choice::open, _ ("select LUT file"),
        [this] (file_reply reply)
          {
            if (!context.find (id))
              return;
            if (!reply.error.empty ())
              report (reply.error.c_str ());
            else if (!reply.paths.empty ())
              start (reply.paths.front (), true);
          },
        choices.contains (current) ? folder / current : fs::path{}, filter);
  }

  void
  build (GtkBox *box)
  {
    build_list (box);
    auto *row = gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 4);
    gtk_widget_set_tooltip_text (
        button,
        lut3d_gmic ()
            ? _ ("select a png (haldclut), a cube, a 3dl or a gmz (compressed "
                 "LUT) file from the LUT root folder set in preferences")
            : _ ("select a png (haldclut), a cube or a 3dl file from the "
                 "LUT root folder set in preferences"));
    gtk_accessible_update_property (GTK_ACCESSIBLE (button),
                                    GTK_ACCESSIBLE_PROPERTY_LABEL,
                                    _ ("select LUT file"), -1);
    gtk_accessible_update_property (GTK_ACCESSIBLE (files),
                                    GTK_ACCESSIBLE_PROPERTY_LABEL,
                                    _ ("LUT file"), -1);
    gtk_widget_set_tooltip_text (
        GTK_WIDGET (files),
        _ ("the relative path and LUT data are saved with the image"));
    gtk_widget_add_css_class (GTK_WIDGET (files), "bauhaus-chooser");
    gtk::owned<GtkListItemFactory> labels (
        gtk_signal_list_item_factory_new ());
    gtk::on (labels.get (), "bind",
             [] (GtkListItemFactory *, GtkListItem *item)
               {
                 const auto *text = gtk_string_object_get_string (
                     GTK_STRING_OBJECT (gtk_list_item_get_item (item)));
                 auto *label = gtk_label_new (text);
                 gtk_label_set_ellipsize (GTK_LABEL (label),
                                          PANGO_ELLIPSIZE_MIDDLE);
                 gtk_label_set_xalign (GTK_LABEL (label), 1);
                 gtk_widget_set_hexpand (label, true);
                 gtk_list_item_set_child (item, label);
               });
    gtk_drop_down_set_factory (files, labels.get ());
    gtk_drop_down_set_enable_search (files, true);
    gtk_drop_down_set_search_match_mode (
        files, GTK_STRING_FILTER_MATCH_MODE_SUBSTRING);
    gtk_widget_set_hexpand (GTK_WIDGET (files), true);
    gtk_label_set_wrap (problem, true);
    gtk_label_set_wrap_mode (problem, PANGO_WRAP_WORD_CHAR);
    gtk_widget_add_css_class (GTK_WIDGET (problem), "error");
    gtk_box_append (GTK_BOX (row), button);
    gtk_box_append (GTK_BOX (row), GTK_WIDGET (files));
    gtk_box_prepend (box, GTK_WIDGET (problem));
    gtk_box_prepend (box, row);
    links.push_back (gtk::connect (button, "clicked", [this] { choose (); }));
    links.push_back (gtk::connect (
        files, "notify::selected",
        [this]
          {
            if (showing || !context.workers || !context.own_asset
                || !context.find (id))
              return;
            auto *item
                = GTK_STRING_OBJECT (gtk_drop_down_get_selected_item (files));
            if (item)
              {
                const std::string name = gtk_string_object_get_string (item);
                if (choices.contains (name))
                  start (folder / name, true);
              }
          }));
    refresh (present (context.find<lut3d_settings> (id)));
  }
};
}

panel_content
lut3d_panel (const panel_context &context, instance_id id)
{
  auto fields = field_panel (context, id);
  auto state = std::make_shared<panel> (context, id);
  state->ready.emplace (
      [weak = std::weak_ptr (state)]
        {
          if (auto self = weak.lock ())
            self->finish ();
        });
  state->build (GTK_BOX (fields.widget));
  fields.unbind = [state, unbind = std::move (fields.unbind)]
    {
      unbind_input (GTK_WIDGET (state->list));
      state->links.clear ();
      state->cancel ();
      state->ready.reset ();
      cancel_dialog (state->button);
      unbind ();
    };
  fields.refresh
      = [state, refresh = std::move (fields.refresh)] (const instance &item)
    {
      refresh (item);
      state->refresh (item.params.as<lut3d_settings> ());
    };
  fields.primary = state->button;
  return fields;
}
}
}
