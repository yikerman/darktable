/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "catalog/keywords.h"
#include "ui/gui/desktop/input.h"
#include "ui/gui/desktop/transfer.h"
#include "ui/gui/metadata_tags.hpp"
#include "ui/gui/preferences.hpp"
#include "ui/gui/preferences_dialogs.hpp"
#include "ui/gui/view_router.hpp"

#include <algorithm>
#include <cstring>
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

const setting<bool> show_internal{ "plugins/lighttable/tagging", "dttags",
                                   N_ ("toggle show or not darktable tags"),
                                   false };
const setting<bool> suggestions{ "plugins/lighttable/tagging", "nosuggestion",
                                 N_ ("toggle list with / without suggestion"),
                                 false };
const setting<int> confidence{ "plugins/lighttable/tagging",
                               "confidence",
                               N_ ("suggested tags level of confidence"),
                               50,
                               0,
                               100 };
const setting<int> recent_count{ "plugins/lighttable/tagging",
                                 "nb_recent_tags",
                                 N_ ("number of recently attached tags"),
                                 20,
                                 -1,
                                 1000 };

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

std::vector<std::string>
_words (std::string_view input)
{
  std::vector<std::string> words;
  for (auto range : std::views::split (input, ','))
    {
      std::string_view text (range);
      const auto start = text.find_first_not_of (" \t");
      if (start != text.npos)
        words.emplace_back (
            text.substr (start, text.find_last_not_of (" \t") + 1 - start));
    }
  return words;
}

const char *
_keyword (GtkEditable *entry)
{
  const auto *text = gtk_editable_get_text (entry);
  if (const auto *comma = std::strrchr (text, ','))
    text = comma + 1;
  while (*text == ' ')
    ++text;
  return text;
}

void
_extend (GtkEditable *entry, GListModel *matches)
{
  if (!gtk_widget_get_mapped (GTK_WIDGET (entry)))
    return;
  std::string_view typed = gtk_editable_get_text (entry);
  const int start = gtk_editable_get_position (entry);
  if (typed.empty () || typed.contains (',')
      || start != g_utf8_strlen (typed.data (), typed.size ()))
    return;

  std::string prefix;
  for (guint i = 0; i < g_list_model_get_n_items (matches); ++i)
    {
      g_autoptr (GtkStringObject) item
          = GTK_STRING_OBJECT (g_list_model_get_item (matches, i));
      std::string_view name = gtk_string_object_get_string (item);
      if (!name.starts_with (typed))
        continue;
      if (prefix.empty ())
        prefix = name;
      else
        prefix.resize (std::ranges::mismatch (prefix, name).in1
                       - prefix.begin ());
      if (prefix.size () == typed.size ())
        return;
    }
  if (prefix.empty ())
    return;
  // the last common byte can be inside a multibyte character
  const char *end;
  g_utf8_validate (prefix.c_str (), -1, &end);
  const auto *suffix = prefix.c_str () + typed.size ();
  if (end > suffix)
    {
      int position = start;
      gtk_editable_insert_text (entry, suffix, end - suffix, &position);
      gtk_editable_select_region (entry, start, position);
    }
}

std::vector<std::string>
_recent (const settings_store &settings)
{
  std::vector<std::string> result;
  const auto text = settings.text (suggestions.group, "recent_tags");
  g_autoptr (GVariant) data = g_variant_parse (
      G_VARIANT_TYPE_STRING_ARRAY, text.c_str (), nullptr, nullptr, nullptr);
  if (data)
    for (std::size_t i = 0; i < g_variant_n_children (data); ++i)
      {
        const char *name;
        g_variant_get_child (data, i, "&s", &name);
        result.emplace_back (name);
      }
  return result;
}

void
_remember (settings_store &settings, std::span<const std::string> words)
{
  auto recent = _recent (settings);
  for (const auto &word : words)
    {
      std::erase (recent, word);
      recent.insert (recent.begin (), word);
    }
  const int count = settings.get (recent_count);
  const std::size_t capacity = count < 0 ? 0 : std::max (10, 2 * count);
  if (recent.size () > capacity)
    recent.resize (capacity);
  GVariantBuilder builder;
  g_variant_builder_init (&builder, G_VARIANT_TYPE_STRING_ARRAY);
  for (const auto &name : recent)
    g_variant_builder_add (&builder, "s", name.c_str ());
  g_autoptr (GVariant) data
      = g_variant_ref_sink (g_variant_builder_end (&builder));
  g_autofree char *text = g_variant_print (data, false);
  settings.set_text (suggestions.group, "recent_tags", text);
}

struct last_tags
{
  std::vector<std::string> words;
};

void
_apply (desk &d, std::span<const version_id> targets,
        const std::vector<std::string> &words, bool add)
{
  if (targets.empty () || words.empty ())
    return;
  facts_patch patch;
  for (const auto &word : words)
    {
      if (internal_tag (word))
        throw std::invalid_argument (_ ("reserved tag name"));
      patch.tags.emplace (word, add);
    }
  d.history ().record (change_facts (d.store (), d.events (), targets, patch));
  if (add)
    {
      _remember (d.settings (), words);
      gtk::attach<last_tags> (d.window (), words);
    }
}

std::set<std::string>
_suggest (desk &d, std::span<const version_id> photos)
{
  return suggested_tags (d.store (), photos, d.settings ().get (confidence),
                         _recent (d.settings ()),
                         d.settings ().get (recent_count));
}

std::string
_capture (desk &d)
{
  const auto &selected = d.browse ().selection ();
  const auto attached
      = selected_tags (d.store (), std::vector<version_id> (selected.begin (),
                                                            selected.end ()));
  GVariantBuilder b;
  g_variant_builder_init (&b, G_VARIANT_TYPE ("ax"));
  for (const auto &[id, tag, count] : list_tags (d.store ()))
    if (attached.contains (tag.name) && !internal_tag (tag.name))
      g_variant_builder_add (&b, "x", id);
  g_autoptr (GVariant) data = g_variant_ref_sink (g_variant_builder_end (&b));
  g_autofree char *text = g_variant_print (data, false);
  return text;
}

std::vector<std::string>
_resolve (const std::vector<listed_tag> &tags, const std::string &text)
{
  g_autoptr (GVariant) data = g_variant_parse (
      G_VARIANT_TYPE ("ax"), text.c_str (), nullptr, nullptr, nullptr);
  if (!data)
    throw std::invalid_argument (_ ("invalid tag preset"));
  std::set<std::int64_t> ids;
  GVariantIter it;
  g_variant_iter_init (&it, data);
  gint64 id;
  while (g_variant_iter_next (&it, "x", &id))
    ids.insert (id);
  std::vector<std::string> result;
  for (const auto &item : tags)
    if (ids.contains (item.id) && !internal_tag (item.tag.name))
      result.push_back (item.tag.name);
  return result;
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
  GtkWidget *suggest_button, *dictionary_view, *attached_view;
  std::set<std::string> suggested;
  std::string reveal;
  bool suggest = false, internal = false;
  int level = 0, limit = 0;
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
    if (!name.empty ())
      _apply (d, targets, { name }, add);
    else if (add)
      _apply (d, targets,
              _words (gtk_editable_get_text (GTK_EDITABLE (entry))), true);
    gtk_editable_set_text (GTK_EDITABLE (entry), "");
  }

  void
  move (const std::string &from, const std::string &to)
  {
    if (internal_tag (to))
      throw std::invalid_argument (_ ("reserved tag name"));
    auto change = move_tag (d.store (), d.events (), from, to);
    if (change)
      {
        d.history ().record (std::move (*change));
        reveal = to;
      }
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
                         s->reveal = to;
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
                                     std::ranges::to<std::set<std::string>> (
                                         _words (files::read (synonyms))) };
                if (internal_tag (next.name))
                  throw std::invalid_argument (_ ("reserved tag name"));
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

  void
  drop (GtkWidget *widget, GtkTreeListRow *row, const std::string &name)
  {
    auto weak = weak_from_this ();
    if (tags.contains (name))
      bind_transfer (
          widget,
          [weak, name] (transfer_payload payload, std::optional<drop_point>)
            {
              auto s = weak.lock ();
              const auto *photos = std::get_if<version_transfer> (&payload);
              if (!s || !photos
                  || photos->session.value != s->d.browse ().generation ())
                return false;
              s->change (name, true, photos->versions);
              return true;
            });
    if (!tree)
      return;
    auto *motion = gtk_drop_controller_motion_new ();
    auto &timer = gtk::attach<gtk::source> (motion);
    gtk::on (motion, "enter",
             [&timer, target = gtk::weak<GtkTreeListRow> (row)]
               {
                 timer = gtk::after (200,
                                     [target]
                                       {
                                         if (target)
                                           gtk_tree_list_row_set_expanded (
                                               target.get (), true);
                                       });
               });
    auto *label
        = GTK_LABEL (gtk_tree_expander_get_child (GTK_TREE_EXPANDER (widget)));
    const std::string caption = gtk_label_get_text (label);
    gtk::on (motion, "motion",
             [row, label, caption] (GtkDropControllerMotion *motion, double,
                                    double y)
               {
                 if (gtk_tree_list_row_get_position (row) == 0
                     && (gdk_drop_get_actions (
                             gtk_drop_controller_motion_get_drop (motion))
                         & GDK_ACTION_MOVE))
                   gtk_label_set_text (label, y < 5 ? _ ("drop to root")
                                                    : caption.c_str ());
               });
    gtk::on (motion, "leave",
             [&timer, label, caption]
               {
                 timer = {};
                 gtk_label_set_text (label, caption.c_str ());
               });
    gtk_widget_add_controller (widget, motion);
    bind_row_move (widget, dictionary_view,
                   [weak, name, row] (GtkWidget *source, double y)
                     {
                       auto s = weak.lock ();
                       if (!s || !GTK_IS_TREE_EXPANDER (source))
                         return false;
                       auto from = _name (gtk_tree_expander_get_list_row (
                           GTK_TREE_EXPANDER (source)));
                       const bool root
                           = gtk_tree_list_row_get_position (row) == 0
                             && y < 5;
                       if (!root && name == from)
                         return false;
                       auto to = (root ? "" : name + "|")
                                 + from.substr (from.rfind ('|') + 1);
                       if (from == to)
                         return false;
                       s->move (from, to);
                       return true;
                     });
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
            if (!internal_tag (tag.name))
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
            if (!top)
              if (auto s = weak.lock ())
                s->drop (GTK_WIDGET (expander), row, tag.name);
            gtk_list_item_set_child (item, GTK_WIDGET (expander));
          });
    auto *view = gtk_list_view_new (GTK_SELECTION_MODEL (model), factory);
    (top ? attached_view : dictionary_view) = view;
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
                     if (auto name = _name (row); !internal_tag (name))
                       s->change (name, !top, s->d.targets ().versions);
                   }
               });
    bind_input (
        view, { .key = [weak, top, model, view] (guint key, GdkModifierType)
                  {
                    if (key == GDK_KEY_Escape)
                      if (auto *source
                          = gtk::attached<gtk::weak<GtkDragSource>> (view);
                          source && *source)
                        {
                          // X11 may still dispatch a queued drop after
                          // cancellation
                          auto pending
                              = gtk::detach<gtk::weak<GtkDragSource>> (view);
                          gtk_drag_source_drag_cancel (pending->get ());
                          return true;
                        }
                    if (key != GDK_KEY_Delete)
                      return false;
                    if (auto s = weak.lock ())
                      if (auto name = _selected (model);
                          !name.empty () && !internal_tag (name))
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
    const std::string_view query = top ? "" : _keyword (GTK_EDITABLE (entry));
    g_autofree char *needle = g_utf8_strdown (query.data (), query.size ());
    auto matches = [needle] (const std::string &name)
      {
        g_autofree char *lower = g_utf8_strdown (name.c_str (), name.size ());
        return std::string_view (lower).contains (needle);
      };
    std::vector<const listed_tag *> visible;
    for (const auto &[name, item] : tags)
      {
        if (internal_tag (name) && !(top && internal))
          continue;
        if (!top && !tree && suggest && !suggested.contains (name))
          continue;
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
            if (auto count = counts.find (name);
                !internal_tag (name) && count != counts.end ())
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
    if (top && internal)
      for (const auto &[name, count] : internal_tags (d.store (), photos))
        if (!counts.contains (name))
          append (root, name,
                  omit ? name.substr (name.rfind ('|') + 1) : name);
    g_autoptr (GtkTreeListModel) rows
        = gtk_tree_list_model_new (G_LIST_MODEL (root), false, !query.empty (),
                                   gtk::entry<_children>, nullptr, nullptr);
    if (nested && query.empty ())
      {
        std::set<std::string> expanded;
        for (guint i = 0; i < g_list_model_get_n_items (G_LIST_MODEL (model));
             ++i)
          {
            g_autoptr (GtkTreeListRow) row = GTK_TREE_LIST_ROW (
                g_list_model_get_item (G_LIST_MODEL (model), i));
            if (gtk_tree_list_row_get_expanded (row))
              expanded.insert (_name (row));
          }
        for (guint i = 0; i < g_list_model_get_n_items (G_LIST_MODEL (rows));
             ++i)
          {
            g_autoptr (GtkTreeListRow) row
                = gtk_tree_list_model_get_row (rows, i);
            const auto name = _name (row);
            if (expanded.contains (name) || name == reveal
                || reveal.starts_with (name + "|"))
              gtk_tree_list_row_set_expanded (row, true);
          }
        reveal.clear ();
      }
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
    else if (next == photos && level == d.settings ().get (confidence)
             && limit == d.settings ().get (recent_count))
      return;
    level = d.settings ().get (confidence);
    limit = d.settings ().get (recent_count);
    photos = std::move (next);
    counts = selected_tags (d.store (), photos);
    gtk_widget_set_sensitive (suggest_button, !tree);
    if (suggest && !tree)
      suggested = _suggest (d, photos);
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
    const auto name = _selected (attached);
    gtk_widget_set_sensitive (detach, !name.empty () && !internal_tag (name));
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
                              dirty = true;
                              update ();
                            }));
        return GTK_WIDGET (control);
      };
    attached = list (true);
    auto *top = line ();
    attach = button (
        top, _ ("attach"), [this]
          { change (_selected (dictionary), true, d.targets ().versions); });
    detach = button (
        top, _ ("detach"), [this]
          { change (_selected (attached), false, d.targets ().versions); });
    toggle (top, show_internal, "object-select-symbolic", internal);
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
    bind_input (entry,
                { .key =
                      [weak] (guint key, GdkModifierType)
                    {
                      auto s = weak.lock ();
                      if (!s)
                        return false;
                      if (key == GDK_KEY_Escape)
                        gtk_window_set_focus (s->d.window (), nullptr);
                      else if (key == GDK_KEY_Down || key == GDK_KEY_KP_Down
                               || key == GDK_KEY_Tab
                               || key == GDK_KEY_ISO_Left_Tab)
                        {
                          const bool top = key == GDK_KEY_ISO_Left_Tab;
                          auto *model = top ? s->attached : s->dictionary;
                          if (!top)
                            {
                              gtk_single_selection_set_selected (
                                  s->attached, GTK_INVALID_LIST_POSITION);
                              gtk_widget_grab_focus (s->dictionary_view);
                            }
                          if (g_list_model_get_n_items (G_LIST_MODEL (model)))
                            gtk_list_view_scroll_to (
                                GTK_LIST_VIEW (top ? s->attached_view
                                                   : s->dictionary_view),
                                0,
                                GtkListScrollFlags (GTK_LIST_SCROLL_FOCUS
                                                    | GTK_LIST_SCROLL_SELECT),
                                nullptr);
                        }
                      else
                        return key == GDK_KEY_Up || key == GDK_KEY_KP_Up;
                      return true;
                    },
                  .capture = true });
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
    suggest_button
        = toggle (bottom, suggestions, "list-add-symbolic", suggest);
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

std::map<std::string, std::vector<std::string>>
tag_presets (catalog_store &store)
{
  const auto tags = list_tags (store);
  std::map<std::string, std::vector<std::string>> presets;
  for (const auto &[name, text] : saved_settings (store, "tagging"))
    if (auto words = _resolve (tags, text); !words.empty ())
      presets.emplace (name, std::move (words));
  return presets;
}

panel_instance
tagging (desk &d)
{
  auto s = std::make_shared<panel> (d);
  s->build ();
  return { GTK_WIDGET (s->box),
           s,
           [s] { s->update (); },
           [s] { gtk_editable_set_text (GTK_EDITABLE (s->entry), ""); },
           { "tagging", [&d] { return _capture (d); },
             [&d] (const std::string &text)
               {
                 facts_patch patch;
                 for (const auto &word :
                      _resolve (list_tags (d.store ()), text))
                   patch.tags.emplace (word, true);
                 if (!patch.tags.empty ())
                   d.history ().record (change_facts (
                       d.store (), d.events (), d.targets ().versions, patch));
               } } };
}

void
tag_preferences (desk &d)
{
  files::form form (d.window (), _ ("tagging settings"));
  auto save = edit_settings (form.body, { &confidence, &recent_count },
                             d.settings ());
  form.accept (_ ("save"),
               [&d, save]
                 {
                   d.change_settings (
                       [&] (settings_store &settings)
                         {
                           save (settings);
                           _remember (settings, {});
                         });
                 });
}

void
repeat_tag (const action_call &call)
{
  auto &d = call.host;
  if (const auto *last = gtk::attached<last_tags> (d.window ()))
    _apply (d, call.photos.versions, last->words, true);
}

void
tag (const action_call &call)
{
  auto &d = call.host;
  if (d.settings ().get (tree_view))
    {
      d.report (_ ("tag shortcut is not active with tag tree view. please "
                   "switch to list view"));
      return;
    }
  if (call.photos.versions.empty ())
    return;

  auto *names = gtk_string_list_new (nullptr);
  const bool suggest = d.settings ().get (suggestions);
  const auto eligible
      = suggest ? _suggest (d, call.photos.versions) : std::set<std::string>{};
  for (const auto &item : list_tags (d.store ()))
    if (!internal_tag (item.tag.name)
        && (!suggest || eligible.contains (item.tag.name)))
      gtk_string_list_append (names, item.tag.name.c_str ());
  auto *filter = gtk_string_filter_new (
      gtk_property_expression_new (GTK_TYPE_STRING_OBJECT, nullptr, "string"));
  auto *matches
      = gtk_filter_list_model_new (G_LIST_MODEL (names), GTK_FILTER (filter));
  auto *selection = gtk_single_selection_new (nullptr);
  gtk_single_selection_set_autoselect (selection, false);
  gtk_single_selection_set_can_unselect (selection, true);
  gtk_single_selection_set_model (selection, G_LIST_MODEL (matches));
  g_object_unref (matches);
  auto *factory = gtk_signal_list_item_factory_new ();
  gtk::on (factory, "bind",
           [] (GtkListItemFactory *, GtkListItem *item)
             {
               auto *name = GTK_STRING_OBJECT (gtk_list_item_get_item (item));
               auto *label = GTK_LABEL (
                   gtk_label_new (gtk_string_object_get_string (name)));
               gtk_label_set_xalign (label, 0);
               gtk_label_set_ellipsize (label, PANGO_ELLIPSIZE_MIDDLE);
               gtk_list_item_set_child (item, GTK_WIDGET (label));
             });
  auto *list = GTK_LIST_VIEW (
      gtk_list_view_new (GTK_SELECTION_MODEL (selection), factory));
  gtk_list_view_set_single_click_activate (list, true);
  auto *scroll = GTK_SCROLLED_WINDOW (gtk_scrolled_window_new ());
  gtk_scrolled_window_set_child (scroll, GTK_WIDGET (list));
  gtk_scrolled_window_set_policy (scroll, GTK_POLICY_NEVER,
                                  GTK_POLICY_AUTOMATIC);
  gtk_scrolled_window_set_propagate_natural_height (scroll, true);
  gtk_scrolled_window_set_max_content_height (scroll, 220);
  gtk_widget_set_visible (GTK_WIDGET (scroll), false);

  auto *popup = GTK_POPOVER (gtk_popover_new ());
  auto *box = GTK_BOX (gtk_box_new (GTK_ORIENTATION_VERTICAL, 2));
  auto *entry = GTK_EDITABLE (gtk_entry_new ());
  gtk_widget_set_name (GTK_WIDGET (entry), "tag-completion");
  gtk_accessible_update_property (
      GTK_ACCESSIBLE (entry), GTK_ACCESSIBLE_PROPERTY_LABEL, _ ("tag"), -1);
  gtk_widget_set_size_request (GTK_WIDGET (entry), 250, -1);
  gtk_box_append (box, GTK_WIDGET (entry));
  gtk_box_append (box, GTK_WIDGET (scroll));
  gtk_popover_set_child (popup, GTK_WIDGET (box));
  gtk_popover_set_has_arrow (popup, false);
  gtk_popover_set_position (popup, GTK_POS_BOTTOM);
  auto *parent = gtk_window_get_child (d.window ());
  GdkRectangle bottom{ gtk_widget_get_width (parent) / 2,
                       gtk_widget_get_height (parent) - 65, 1, 1 };
  graphene_rect_t area;
  if (d.view () == "lighttable" && d.table ()
      && gtk_widget_compute_bounds (d.table ()->widget (), parent, &area))
    {
      bottom.x = area.origin.x + area.size.width / 2;
      bottom.y = area.origin.y + area.size.height - 60;
    }
  gtk_popover_set_pointing_to (popup, &bottom);
  gtk_widget_set_parent (GTK_WIDGET (popup), parent);
  gtk::on (popup, "closed",
           [] (GtkPopover *self) { gtk_widget_unparent (GTK_WIDGET (self)); });
  gtk::on (entry, "changed",
           [=]
             {
               const auto keyword = _keyword (entry);
               gtk_string_filter_set_search (filter, keyword);
               gtk_single_selection_set_selected (selection,
                                                  GTK_INVALID_LIST_POSITION);
               gtk_widget_set_visible (
                   GTK_WIDGET (scroll),
                   *keyword
                       && g_list_model_get_n_items (G_LIST_MODEL (matches)));
               gtk_popover_present (popup);
             });
  auto &extend = gtk::attach<gtk::source> (entry);
  gtk::on (gtk_editable_get_delegate (entry), "insert-text",
           [entry, matches, &extend]
             {
               extend = gtk::idle (
                   [entry, matches]
                     { _extend (entry, G_LIST_MODEL (matches)); });
             });
  const auto complete = [=] (guint index)
    {
      g_autoptr (GtkStringObject) name = GTK_STRING_OBJECT (
          g_list_model_get_item (G_LIST_MODEL (matches), index));
      auto *text = gtk_editable_get_text (entry);
      std::string replacement (text, _keyword (entry));
      replacement += gtk_string_object_get_string (name);
      gtk_editable_set_text (entry, replacement.c_str ());
      gtk_editable_set_position (entry, -1);
      gtk_widget_set_visible (GTK_WIDGET (scroll), false);
      gtk_widget_grab_focus (GTK_WIDGET (entry));
    };
  gtk::on (list, "activate",
           [complete] (GtkListView *, guint index) { complete (index); });
  gtk::on (entry, "activate",
           [&d, popup, entry, photos = call.photos.versions]
             {
               if (gtk_widget_get_mapped (GTK_WIDGET (entry)))
                 {
                   _apply (d, photos, _words (gtk_editable_get_text (entry)),
                           true);
                   gtk_popover_popdown (popup);
                 }
             });
  bind_input (
      GTK_WIDGET (entry),
      { .key =
            [=] (guint key, GdkModifierType)
          {
            if (key == GDK_KEY_Escape)
              {
                gtk_popover_popdown (popup);
                return true;
              }
            if (!gtk_widget_get_visible (GTK_WIDGET (scroll)))
              return key == GDK_KEY_Tab;
            const guint count
                = g_list_model_get_n_items (G_LIST_MODEL (matches));
            const guint selected
                = gtk_single_selection_get_selected (selection);
            if (key == GDK_KEY_Up || key == GDK_KEY_Down)
              {
                const guint next = key == GDK_KEY_Up
                                       ? std::min (count - 1, selected - 1)
                                       : (selected + 1) % count;
                gtk_list_view_scroll_to (list, next, GTK_LIST_SCROLL_SELECT,
                                         nullptr);
              }
            else if (key == GDK_KEY_Tab
                     || ((key == GDK_KEY_Return || key == GDK_KEY_KP_Enter)
                         && selected < count))
              complete (selected < count ? selected : 0);
            else
              return false;
            return true;
          },
        .capture = true });
  gtk_popover_popup (popup);
  gtk_widget_grab_focus (GTK_WIDGET (entry));
}
}
