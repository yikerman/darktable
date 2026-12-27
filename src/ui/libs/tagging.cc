/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "catalog/keywords.h"
#include "ui/gui/desktop/input.h"
#include "ui/gui/metadata_tags.hpp"
#include "ui/gui/preferences_dialogs.hpp"
#include "ui/gui/view_router.hpp"

#include <algorithm>
#include <format>
#include <ranges>

namespace dt::labels
{
namespace
{
const setting<bool> hide_path{ "plugins/lighttable/tagging", "hidehierarchy",
                               N_ ("toggle list with / without hierarchy"),
                               false };
const setting<bool> tree_view{ "plugins/lighttable/tagging", "treeview",
                               N_ ("tree view"), false };
const setting<bool> count_order{ "plugins/lighttable/tagging",
                                 "listsortedbycount", N_ ("sort by count"),
                                 false };

std::string
_join (const std::set<std::string> &words)
{
  std::string text;
  for (const auto &word : words)
    {
      if (!text.empty ())
        text += ", ";
      text += word;
    }
  return text;
}

std::set<std::string>
_words (std::string_view input)
{
  std::set<std::string> words;
  for (auto range : std::views::split (input, ','))
    {
      std::string_view text (range);
      const auto start = text.find_first_not_of (" \t");
      if (start != text.npos)
        words.emplace (
            text.substr (start, text.find_last_not_of (" \t") + 1 - start));
    }
  return words;
}

struct node
{
  std::string name, tip;
  gtk::owned<GListStore> children{};
};

GListModel *
_children (gpointer item, gpointer)
{
  auto &group = gtk::attached<node> (item)->children;
  return group ? G_LIST_MODEL (g_object_ref (group.get ())) : nullptr;
}

std::string
_name (GtkTreeListRow *row)
{
  if (!row)
    return {};
  g_autoptr (GtkStringObject) item
      = GTK_STRING_OBJECT (gtk_tree_list_row_get_item (row));
  return gtk::attached<node> (item)->name;
}

std::string
_selected (GtkSingleSelection *model)
{
  return _name (
      GTK_TREE_LIST_ROW (gtk_single_selection_get_selected_item (model)));
}

struct panel : std::enable_shared_from_this<panel>
{
  desk &d;
  GtkBox *box = GTK_BOX (gtk_box_new (GTK_ORIENTATION_VERTICAL, 4));
  GtkWidget *entry = gtk_entry_new ();
  GtkSingleSelection *attached, *dictionary;
  std::map<std::string, listed_tag> tags;
  std::map<std::string, std::size_t> counts;
  std::vector<version_id> photos;
  bool dirty = true, tree = false, sort = false, omit = false;
  GtkWidget *attach, *detach;
  gtk::connections links;
  edit_events::subscription listener;

  explicit panel (desk &d) : d (d) {}

  void
  change (std::string name, bool add, std::span<const version_id> targets)
  {
    if (targets.empty () || !gtk_widget_get_mapped (GTK_WIDGET (box)))
      return;
    facts_patch patch;
    if (!name.empty ())
      patch.tags.emplace (std::move (name), add);
    else if (add)
      for (const auto &word :
           _words (gtk_editable_get_text (GTK_EDITABLE (entry))))
        patch.tags.emplace (word, true);
    if (patch.tags.empty ())
      return;
    gtk_editable_set_text (GTK_EDITABLE (entry), "");
    d.history ().record (
        change_facts (d.store (), d.events (), targets, patch));
  }

  void
  move (const std::string &from, const std::string &to)
  {
    auto change = move_tag (d.store (), d.events (), from, to);
    if (change)
      d.history ().record (std::move (*change));
    else
      {
        auto message = std::format ("{}\n{} -> {}",
                                    _ ("merge tags into existing names and "
                                       "keep the destination properties?"),
                                    from, to);
        ask (GTK_WIDGET (box), message.c_str (),
             { { _ ("merge"), [weak = weak_from_this (), from, to]
                   {
                     if (auto s = weak.lock ())
                       {
                         auto &host = s->d;
                         host.history ().record (move_tag (host.store (),
                                                           host.events (),
                                                           from, to, true)
                                                     .value ());
                       }
                   } } });
      }
  }

  void
  rename (const std::string &name)
  {
    files::form dialog (d.window (), _ ("change path"));
    auto *path = files::text (dialog.body, _ ("new path"), name);
    gtk_entry_set_activates_default (path, true);
    dialog.accept (_ ("apply"),
                   [weak = weak_from_this (), name, path]
                     {
                       if (auto s = weak.lock ())
                         s->move (name, files::read (path));
                     });
  }

  void
  edit (const std::string &name, bool create)
  {
    auto tag = !create && tags.contains (name) ? tags.at (name).tag
                                               : tag_definition{ name };
    files::form dialog (d.window (),
                        create ? _ ("create tag") : _ ("edit tag"));
    auto *input = files::text (dialog.body, _ ("tag"), name);
    gtk_editable_set_editable (GTK_EDITABLE (input), create);
    auto *category = files::toggle (dialog.body, _ ("category"), tag.category);
    auto *hidden = files::toggle (dialog.body, _ ("private"), tag.is_private);
    auto *synonyms
        = files::text (dialog.body, _ ("synonyms"), _join (tag.synonyms));
    gtk_widget_set_tooltip_text (GTK_WIDGET (synonyms),
                                 _ ("separate synonyms with commas"));
    dialog.accept (
        _ ("apply"),
        [weak = weak_from_this (), create, input, category, hidden, synonyms]
          {
            if (auto s = weak.lock ())
              {
                tag_definition next{ files::read (input),
                                     files::read (category),
                                     files::read (hidden),
                                     _words (files::read (synonyms)) };
                if (create && s->tags.contains (next.name))
                  throw std::invalid_argument (_ ("tag already exists"));
                auto &host = s->d;
                host.history ().record (define_tags (
                    host.store (), host.events (), std::array{ next }));
              }
          });
  }

  void
  remove (const std::string &name, bool subtree)
  {
    std::vector<std::string> names;
    const auto prefix = name + "|";
    for (const auto &[path, unused] : tags)
      if (path == name || (subtree && path.starts_with (prefix)))
        names.push_back (path);
    auto erase = [weak = weak_from_this (), names = std::move (names)]
      {
        if (auto s = weak.lock ())
          {
            auto &host = s->d;
            host.history ().record (
                delete_tags (host.store (), host.events (), names));
          }
      };
    if (d.settings ().get (ask_delete))
      confirm (GTK_WIDGET (box),
               subtree ? _ ("delete node and all its tags?")
                       : _ ("delete tag?"),
               name.c_str (), erase);
    else
      erase ();
  }

  void
  menu (GtkWidget *receiver, const std::string &name, bool top)
  {
    std::vector<menu_action> actions;
    auto add = [&] (const char *title, std::function<void (panel &)> run)
      {
        actions.push_back ({ title,
                             [weak = weak_from_this (), run = std::move (run)]
                               {
                                 if (auto s = weak.lock ())
                                   run (*s);
                               } });
      };
    const auto targets = d.targets ().versions;
    if (!top || counts.at (name) < targets.size ())
      add (top ? _ ("attach tag to all") : _ ("attach tag"),
           [name, targets] (panel &p) { p.change (name, true, targets); });
    if (counts.contains (name))
      add (_ ("detach tag"),
           [name, targets] (panel &p) { p.change (name, false, targets); });
    if (!top)
      {
        add (_ ("create tag..."),
             [name] (panel &p) { p.edit (name + "|", true); });
        add (_ ("edit"), [name] (panel &p) { p.edit (name, false); });
        add (_ ("change path..."), [name] (panel &p) { p.rename (name); });
        if (tags.contains (name))
          add (_ ("delete tag"),
               [name] (panel &p) { p.remove (name, false); });
        const auto child = tags.lower_bound (name + "|");
        if (child != tags.end () && child->first.starts_with (name + "|"))
          add (_ ("delete node"),
               [name] (panel &p) { p.remove (name, true); });
      }
    add (top ? _ ("find tag") : _ ("copy to entry"), [name] (panel &p)
           { gtk_editable_set_text (GTK_EDITABLE (p.entry), name.c_str ()); });
    add (_ ("copy to clipboard"),
         [name] (panel &p)
           {
             gdk_clipboard_set_text (gtk_widget_get_clipboard (p.entry),
                                     name.c_str ());
           });
    popup_menu (receiver, std::move (actions));
  }

  GtkSingleSelection *
  list (bool top)
  {
    auto *model = gtk_single_selection_new (nullptr);
    gtk_single_selection_set_autoselect (model, false);
    gtk_single_selection_set_can_unselect (model, true);
    auto *factory = gtk_signal_list_item_factory_new ();
    const auto weak = weak_from_this ();
    gtk::on (
        factory, "bind",
        [weak, top] (GtkListItemFactory *, GtkListItem *item)
          {
            auto *row = GTK_TREE_LIST_ROW (gtk_list_item_get_item (item));
            g_autoptr (GtkStringObject) text
                = GTK_STRING_OBJECT (gtk_tree_list_row_get_item (row));
            const auto &tag = *gtk::attached<node> (text);
            auto *label = gtk_label_new (gtk_string_object_get_string (text));
            gtk_label_set_xalign (GTK_LABEL (label), 0);
            gtk_label_set_ellipsize (GTK_LABEL (label),
                                     PANGO_ELLIPSIZE_MIDDLE);
            gtk_widget_set_hexpand (label, true);
            gtk_widget_set_tooltip_text (label, tag.tip.c_str ());
            bind_input (label, { .secondary = [weak, label, name = tag.name,
                                               top] (pointer_sample)
                                   {
                                     if (auto s = weak.lock ())
                                       s->menu (label, name, top);
                                   } });
            auto *expander = GTK_TREE_EXPANDER (gtk_tree_expander_new ());
            gtk_tree_expander_set_list_row (expander, row);
            gtk_tree_expander_set_indent_for_icon (expander, false);
            gtk_tree_expander_set_child (expander, label);
            gtk_list_item_set_child (item, GTK_WIDGET (expander));
          });
    auto *view = gtk_list_view_new (GTK_SELECTION_MODEL (model), factory);
    gtk_widget_set_name (view, top ? "attached" : "dictionary");
    gtk_accessible_update_property (
        GTK_ACCESSIBLE (view), GTK_ACCESSIBLE_PROPERTY_LABEL,
        top ? _ ("attached tags") : _ ("tag dictionary"), -1);
    auto *scroll = GTK_SCROLLED_WINDOW (gtk_scrolled_window_new ());
    gtk_scrolled_window_set_min_content_height (scroll, top ? 100 : 200);
    gtk_scrolled_window_set_child (scroll, view);
    gtk_box_append (box, GTK_WIDGET (scroll));
    gtk::on (view, "activate",
             [weak, top, model] (GtkListView *, guint pos)
               {
                 if (auto s = weak.lock ())
                   {
                     g_autoptr (GtkTreeListRow) row = GTK_TREE_LIST_ROW (
                         g_list_model_get_item (G_LIST_MODEL (model), pos));
                     s->change (_name (row), !top, s->d.targets ().versions);
                   }
               });
    bind_input (
        view, { .key = [weak, top, model] (guint key, GdkModifierType)
                  {
                    if (key != GDK_KEY_Delete)
                      return false;
                    if (auto s = weak.lock ())
                      if (auto name = _selected (model); !name.empty ())
                        {
                          if (top)
                            s->change (name, false, s->d.targets ().versions);
                          else
                            s->remove (name, !s->tags.contains (name));
                        }
                    return true;
                  } });
    return model;
  }

  void
  fill (GtkSingleSelection *model, bool top)
  {
    auto *root = g_list_store_new (GTK_TYPE_STRING_OBJECT);
    const bool nested = tree && !top;
    const auto *query
        = top ? "" : gtk_editable_get_text (GTK_EDITABLE (entry));
    g_autofree char *needle = g_utf8_strdown (query, -1);
    auto matches = [needle] (const std::string &name)
      {
        g_autofree char *lower = g_utf8_strdown (name.c_str (), name.size ());
        return std::string_view (lower).contains (needle);
      };
    std::vector<const listed_tag *> visible;
    for (const auto &[name, item] : tags)
      {
        if (top && !counts.contains (name))
          continue;
        if (*needle && !matches (name)
            && !std::ranges::any_of (item.tag.synonyms, matches))
          continue;
        visible.push_back (&item);
      }
    if (sort && !nested)
      std::ranges::stable_sort (visible, std::greater{},
                                &listed_tag::photographs);

    std::map<std::string, node *> nodes;
    auto append =
        [&] (GListStore *parent, const std::string &name, std::string caption)
      {
        auto tip = name;
        if (const auto found = tags.find (name); found != tags.end ())
          {
            const auto &tag = found->second;
            if (tag.tag.category)
              caption = "[" + caption + "]";
            if (!tag.tag.synonyms.empty ())
              tip += "\n" + _join (tag.tag.synonyms);
            if (tag.tag.is_private)
              tip += std::string ("\n") + _ ("private");
            if (!top)
              caption += std::format (" ({})", tag.photographs);
            if (auto count = counts.find (name); count != counts.end ())
              caption
                  = (count->second == photos.size () ? "✓ " : "- ") + caption;
          }
        g_autoptr (GtkStringObject) item
            = gtk_string_object_new (caption.c_str ());
        auto &data = gtk::attach<node> (item, node{ name, tip });
        g_list_store_append (parent, item);
        return &data;
      };
    for (const auto *item : visible)
      {
        const auto &name = item->tag.name;
        if (!nested)
          {
            append (root, name,
                    omit ? name.substr (name.rfind ('|') + 1) : name);
            continue;
          }
        auto *parent = root;
        std::size_t start = 0;
        for (;;)
          {
            const auto end = name.find ('|', start);
            const auto path = name.substr (0, end);
            auto &child = nodes[path];
            if (!child)
              child = append (parent, path, name.substr (start, end - start));
            if (end == name.npos)
              break;
            if (!child->children)
              child->children.reset (
                  g_list_store_new (GTK_TYPE_STRING_OBJECT));
            parent = child->children.get ();
            start = end + 1;
          }
      }
    g_autoptr (GtkTreeListModel) rows
        = gtk_tree_list_model_new (G_LIST_MODEL (root), false, *query != 0,
                                   gtk::entry<_children>, nullptr, nullptr);
    gtk_single_selection_set_model (model, G_LIST_MODEL (rows));
  }

  void
  update ()
  {
    if (!gtk_widget_get_mapped (GTK_WIDGET (box)))
      return;
    auto next = d.targets ().versions;
    if (dirty)
      {
        tags.clear ();
        for (auto &item : list_tags (d.store ()))
          tags.emplace (item.tag.name, std::move (item));
      }
    else if (next == photos)
      return;
    photos = std::move (next);
    counts = selected_tags (d.store (), photos);
    dirty = false;
    fill (attached, true);
    fill (dictionary, false);
    sensitive ();
  }

  void
  sensitive ()
  {
    gtk_widget_set_sensitive (attach, !photos.empty ()
                                          && !_selected (dictionary).empty ());
    gtk_widget_set_sensitive (detach, !_selected (attached).empty ());
  }

  void
  exchange (bool importing)
  {
    const auto title = importing ? _ ("select a keyword file")
                                 : _ ("select file to export to");
    const std::filesystem::path folder = d.settings ().text (
        "plugins/lighttable/tagging", "last_import_export_location",
        g_get_home_dir ());
    std::filesystem::path initial;
    if (!importing)
      {
        g_autoptr (GDateTime) now = g_date_time_new_now_local ();
        g_autofree char *filename
            = g_date_time_format (now, "darktable_tags_%F_%H-%M.txt");
        initial = folder / filename;
      }
    choose_files (
        GTK_WIDGET (box), importing ? file_choice::open : file_choice::save,
        title,
        [weak = weak_from_this (), importing, title] (file_reply reply)
          {
            if (!reply.error.empty ())
              throw std::runtime_error (reply.error);
            auto s = weak.lock ();
            if (!s || reply.paths.empty ())
              return;
            auto &host = s->d;
            host.settings ().set_text (
                "plugins/lighttable/tagging", "last_import_export_location",
                reply.paths.front ().parent_path ().string ());
            host.jobs ().start (
                title,
                [path = reply.paths.front (), importing,
                 catalog = host.store ().file ()] (std::stop_token,
                                                   job_progress &)
                  {
                    if (importing)
                      return read_keywords (path);
                    auto reader = catalog_store::read_only (catalog);
                    write_keywords (path, list_tags (reader));
                    return std::vector<tag_definition>{};
                  },
                [&host,
                 importing] (std::optional<std::vector<tag_definition>> words,
                             bool canceled) -> job_report
                  {
                    if (canceled || !words)
                      return {};
                    if (!importing)
                      return { _ ("tags exported") };
                    const auto current = list_tags (host.store ());
                    for (auto &tag : *words)
                      {
                        const auto existing = std::ranges::lower_bound (
                            current, tag.name, {},
                            [] (const listed_tag &item) -> const std::string &
                              { return item.tag.name; });
                        if (existing != current.end ()
                            && existing->tag.name == tag.name)
                          tag.is_private = existing->tag.is_private;
                      }
                    host.history ().record (
                        define_tags (host.store (), host.events (), *words));
                    return { _ ("tags imported") };
                  });
          },
        initial, { .folder = folder });
  }

  void
  build ()
  {
    const auto weak = weak_from_this ();
    gtk_widget_set_margin_start (GTK_WIDGET (box), 10);
    gtk_widget_set_margin_end (GTK_WIDGET (box), 10);
    gtk_widget_set_margin_top (GTK_WIDGET (box), 4);
    auto line = [&]
      {
        auto *row = GTK_BOX (gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 2));
        gtk_box_append (box, GTK_WIDGET (row));
        return row;
      };
    auto button
        = [&] (GtkBox *row, const char *label, std::function<void ()> run)
      {
        auto *w = gtk_button_new_with_label (label);
        gtk_label_set_ellipsize (
            GTK_LABEL (gtk_button_get_child (GTK_BUTTON (w))),
            PANGO_ELLIPSIZE_END);
        gtk_widget_set_hexpand (w, true);
        gtk_box_append (row, w);
        links.push_back (gtk::connect (w, "clicked", std::move (run)));
        return w;
      };
    auto toggle = [&] (GtkBox *row, const setting<bool> &option,
                       const char *icon, bool &flag)
      {
        auto *control = GTK_TOGGLE_BUTTON (gtk_toggle_button_new ());
        gtk_button_set_icon_name (GTK_BUTTON (control), icon);
        gtk_widget_set_tooltip_text (GTK_WIDGET (control), _ (option.label));
        gtk_box_append (row, GTK_WIDGET (control));
        flag = d.settings ().get (option);
        gtk_toggle_button_set_active (control, flag);
        links.push_back (
            gtk::connect (control, "toggled",
                          [this, control, &flag, &option]
                            {
                              flag = gtk_toggle_button_get_active (control);
                              d.settings ().set (option, flag);
                              fill (attached, true);
                              fill (dictionary, false);
                            }));
      };
    attached = list (true);
    auto *top = line ();
    attach = button (
        top, _ ("attach"), [this]
          { change (_selected (dictionary), true, d.targets ().versions); });
    detach = button (
        top, _ ("detach"), [this]
          { change (_selected (attached), false, d.targets ().versions); });
    toggle (top, count_order, "view-sort-descending-symbolic", sort);
    toggle (top, hide_path, "list-remove-symbolic", omit);
    gtk_box_append (box, entry);
    gtk_entry_set_icon_from_icon_name (
        GTK_ENTRY (entry), GTK_ENTRY_ICON_SECONDARY, "edit-clear-symbolic");
    gtk_accessible_update_property (
        GTK_ACCESSIBLE (entry), GTK_ACCESSIBLE_PROPERTY_LABEL, _ ("tag"), -1);
    gtk_widget_set_tooltip_text (
        entry, _ ("filter tags or enter comma-separated tags to attach"));
    dictionary = list (false);
    bind_input (entry, { .key = [weak] (guint key, GdkModifierType)
                           {
                             if (key != GDK_KEY_Escape)
                               return false;
                             if (auto s = weak.lock ())
                               gtk_window_set_focus (s->d.window (), nullptr);
                             return true;
                           } });
    for (auto *model : { attached, dictionary })
      links.push_back (
          gtk::connect (model, "notify::selected",
                        [this, model]
                          {
                            if (gtk_single_selection_get_selected (model)
                                != GTK_INVALID_LIST_POSITION)
                              gtk_single_selection_set_selected (
                                  model == attached ? dictionary : attached,
                                  GTK_INVALID_LIST_POSITION);
                            sensitive ();
                          }));
    links.push_back (gtk::connect (entry, "changed",
                                   [this]
                                     {
                                       fill (dictionary, false);
                                       sensitive ();
                                     }));
    links.push_back (
        gtk::connect (entry, "activate",
                      [this] { change ({}, true, d.targets ().versions); }));
    links.push_back (gtk::connect (
        entry, "icon-press",
        [this] { gtk_editable_set_text (GTK_EDITABLE (entry), ""); }));
    auto *bottom = line ();
    button (bottom, _ ("new"),
            [this]
              {
                auto targets = d.targets ();
                if (targets.versions.empty ()
                    || !*gtk_editable_get_text (GTK_EDITABLE (entry)))
                  edit (gtk_editable_get_text (GTK_EDITABLE (entry)), true);
                else
                  change ({}, true, targets.versions);
              });
    button (bottom, _ ("import..."), [this] { exchange (true); });
    button (bottom, _ ("export..."), [this] { exchange (false); });
    toggle (bottom, tree_view, "view-list-symbolic", tree);
    links.push_back (gtk::connect (box, "map", [this] { update (); }));
    listener = d.events ().subscribe (
        [weak] (const edit_event &event)
          {
            if (std::holds_alternative<catalog_change> (event))
              if (auto s = weak.lock ())
                s->dirty = true;
          });
  }
};
}

panel_instance
tagging (desk &d)
{
  auto s = std::make_shared<panel> (d);
  s->build ();
  return { GTK_WIDGET (s->box), s, [s] { s->update (); } };
}
}
