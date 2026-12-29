/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ui/gui/preferences_dialogs.hpp"
#include "ui/gui/shortcuts.hpp"
#include "ui/gui/view_router.hpp"
#include "ui/views/darkroom.hpp"

#include <algorithm>
#include <array>
#include <format>
#include <fstream>
#include <utility>

namespace dt::shortcuts
{
namespace
{
std::string
_description (desk &d, const shortcut_target &target)
{
  if (!target.operation.empty ())
    return name (target);
  const auto action = d.actions ().find (target.name);
  if (!action)
    return target.name;
  const auto group = action->views.empty ()
                         ? _ ("global")
                         : _ (action->views.front ().c_str ());
  return std::format ("{} / {}", group, _ (action->label.c_str ()));
}

constexpr std::array effects{ N_ ("activate"), N_ ("edit"),   N_ ("up"),
                              N_ ("down"),     N_ ("reset"),  N_ ("top"),
                              N_ ("bottom"),   N_ ("set"),    N_ ("toggle"),
                              N_ ("on"),       N_ ("off"),    N_ ("focus"),
                              N_ ("boost"),    N_ ("reduce"), N_ ("raise"),
                              N_ ("lower"),    N_ ("right"),  N_ ("left") };

std::string
_title (desk &d, const shortcut &s)
{
  return label (s.input) + " - " + _description (d, s.target);
}

void
_append (GtkBox *row, const std::string &name, int width)
{
  auto *text = gtk_label_new (name.c_str ());
  gtk_label_set_xalign (GTK_LABEL (text), 0);
  gtk_label_set_ellipsize (GTK_LABEL (text), PANGO_ELLIPSIZE_END);
  gtk_widget_set_size_request (text, width, -1);
  gtk_widget_set_hexpand (text, width < 0);
  gtk_box_append (row, text);
}

GtkBox *
_box (GtkBox *parent)
{
  auto *row = GTK_BOX (gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 6));
  gtk_box_append (parent, GTK_WIDGET (row));
  return row;
}

struct choice
{
  shortcut_target target;
  std::string type;
};
using group = gtk::owned<GListStore>;
using row_value = std::variant<group, choice, shortcut>;

GListModel *
_children (gpointer item, gpointer)
{
  auto *sub = std::get_if<group> (gtk::attached<row_value> (item));
  return sub ? G_LIST_MODEL (g_object_ref (sub->get ())) : nullptr;
}

GtkStringObject *
_item (GtkTreeListRow *row)
{
  return GTK_STRING_OBJECT (gtk_tree_list_row_get_item (row));
}

void
_bind (GtkListItemFactory *, GtkListItem *item)
{
  auto *row = GTK_TREE_LIST_ROW (gtk_list_item_get_item (item));
  g_autoptr (GtkStringObject) label_item = _item (row);
  const auto text = gtk_string_object_get_string (label_item);
  const auto &v = *gtk::attached<row_value> (label_item);
  auto *box = GTK_BOX (gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 6));
  if (const auto *s = std::get_if<shortcut> (&v))
    {
      _append (box, label (s->input), 128);
      _append (box, text, -1);
      _append (box, _ (effects[unsigned (s->target.effect)]), 96);
      _append (box, std::format ("{}", s->target.speed), 86);
      _append (box,
               s->target.instance ? std::to_string (s->target.instance)
                                  : _ ("preferred"),
               108);
    }
  else
    {
      _append (box, text, -1);
      if (const auto *action = std::get_if<choice> (&v))
        _append (box, action->type, 138);
    }
  auto *expand = GTK_TREE_EXPANDER (gtk_tree_expander_new ());
  gtk_tree_expander_set_list_row (expand, row);
  gtk_tree_expander_set_child (expand, GTK_WIDGET (box));
  gtk_list_item_set_child (item, GTK_WIDGET (expand));
}

GtkListView *
_list (GtkBox *parent)
{
  auto *scrolled = gtk_scrolled_window_new ();
  gtk_widget_set_vexpand (scrolled, true);
  gtk_box_append (parent, scrolled);
  auto *selection = gtk_single_selection_new (nullptr);
  gtk_single_selection_set_autoselect (selection, false);
  gtk_single_selection_set_can_unselect (selection, true);
  auto *factory = gtk_signal_list_item_factory_new ();
  gtk::on (factory, "bind", _bind);
  auto *list = gtk_list_view_new (GTK_SELECTION_MODEL (selection), factory);
  gtk_scrolled_window_set_child (GTK_SCROLLED_WINDOW (scrolled), list);
  return GTK_LIST_VIEW (list);
}

GtkSingleSelection *
_model (GtkListView *view)
{
  return GTK_SINGLE_SELECTION (gtk_list_view_get_model (view));
}

void
_append (GListStore *items, const std::string &text, row_value value)
{
  g_autoptr (GtkStringObject) item = gtk_string_object_new (text.c_str ());
  gtk::attach<row_value> (item, std::move (value));
  g_list_store_append (items, item);
}

GListStore *
_group (GListStore *root, const char *title)
{
  auto *items = g_list_store_new (GTK_TYPE_STRING_OBJECT);
  _append (root, title, group (items));
  return items;
}

void
_fill (GtkListView *list, GListStore *root, bool expanded)
{
  g_autoptr (GtkTreeListModel) model
      = gtk_tree_list_model_new (G_LIST_MODEL (root), false, expanded,
                                 gtk::entry<_children>, nullptr, nullptr);
  gtk_single_selection_set_model (_model (list), G_LIST_MODEL (model));
}

struct editor : std::enable_shared_from_this<editor>
{
  desk &d;
  std::weak_ptr<controller> inputs = service (d);
  GtkWindow *window;
  GtkBox *body = GTK_BOX (gtk_box_new (GTK_ORIENTATION_VERTICAL, 6));
  GtkListView *actions, *bindings;
  GtkWidget *action_search = gtk_search_entry_new (),
            *key_search = gtk_search_entry_new ();
  GtkDropDown *effect = GTK_DROP_DOWN (gtk_drop_down_new (
      G_LIST_MODEL (gtk_string_list_new (nullptr)), nullptr));
  GtkSpinButton *speed = GTK_SPIN_BUTTON (
      gtk_spin_button_new_with_range (-1000000, 1000000, .1));
  GtkSpinButton *instance
      = GTK_SPIN_BUTTON (gtk_spin_button_new_with_range (-999, 999, 1));
  GtkLabel *status = GTK_LABEL (gtk_label_new (nullptr));
  shortcut_target target;
  std::optional<shortcut> selected;
  std::vector<shortcut_effect> options;
  bool listening = false;
  GtkWidget *record_button = nullptr, *apply_button = nullptr,
            *remove_button = nullptr;
  gtk::connections links;
  explicit editor (desk &d, GtkWindow *window) : d (d), window (window) {}

  GtkWidget *
  receiver () const
  {
    return GTK_WIDGET (window);
  }

  GtkWidget *
  button (GtkBox *parent, const char *label, std::function<void ()> run)
  {
    auto *widget = gtk_button_new_with_label (label);
    links.push_back (
        gtk::connect (widget, "clicked", [run = std::move (run)] { run (); }));
    gtk_box_append (parent, widget);
    return widget;
  }

  void
  sensitivity ()
  {
    gtk_widget_set_sensitive (record_button, !options.empty ());
    gtk_widget_set_sensitive (apply_button, selected && !options.empty ());
    gtk_widget_set_sensitive (remove_button, selected.has_value ());
    gtk_widget_set_sensitive (GTK_WIDGET (effect), options.size () > 1);
    gtk_widget_set_sensitive (GTK_WIDGET (instance),
                              !target.operation.empty () && !options.empty ());
    gtk_widget_set_sensitive (
        GTK_WIDGET (speed), !target.name.empty () && !target.operation.empty ()
                                && options.size () > 3);
  }

  void
  choose (shortcut_target next)
  {
    stop ();
    target = std::move (next);
    options = effects_for (target);
    auto *model = gtk_string_list_new (nullptr);
    for (const auto value : options)
      gtk_string_list_append (model, _ (effects[unsigned (value)]));
    gtk_drop_down_set_model (effect, G_LIST_MODEL (model));
    g_object_unref (model);
    const auto pos = std::ranges::find (options, target.effect);
    gtk_drop_down_set_selected (
        effect, pos == options.end () ? 0 : pos - options.begin ());
    gtk_spin_button_set_value (speed, target.speed);
    gtk_spin_button_set_value (instance, target.instance);
    sensitivity ();
    gtk_label_set_text (status, _description (d, target).c_str ());
  }

  void
  stop ()
  {
    if (listening)
      {
        listening = false;
        if (auto ctl = inputs.lock ())
          ctl->learn = {};
        gtk_label_set_text (status, _ ("shortcut recording canceled"));
      }
  }

  shortcut_target
  destination () const
  {
    auto next = target;
    next.effect = options.at (gtk_drop_down_get_selected (effect));
    next.speed = gtk_spin_button_get_value (speed);
    next.instance = gtk_spin_button_get_value_as_int (instance);
    return next;
  }

  void
  assign (control input)
  {
    if (options.empty ())
      return;
    stop ();
    if (input.type == kind::button && input.code == GDK_BUTTON_PRIMARY
        && !input.modifiers)
      {
        gtk_label_set_text (status,
                            _ ("choose a modifier for the primary button"));
        return;
      }
    propose (d, receiver (), { input, destination () },
             [weak = weak_from_this ()]
               {
                 if (auto self = weak.lock ())
                   self->list_bindings ();
               });
  }

  void
  record ()
  {
    if (options.empty ())
      return;
    gtk_widget_grab_focus (GTK_WIDGET (selected ? bindings : actions));
    listening = true;
    gtk_label_set_text (status, _ ("press a key or button, scroll or move a "
                                   "controller - escape to cancel"));
    service (d)->learn = [weak = weak_from_this ()] (control input)
      {
        if (auto self = weak.lock ())
          self->assign (input);
      };
  }

  void
  list_actions (std::optional<shortcut_target> requested = {})
  {
    const char *search = gtk_editable_get_text (GTK_EDITABLE (action_search));
    stop ();
    selected.reset ();
    options.clear ();
    sensitivity ();
    auto *root = g_list_store_new (GTK_TYPE_STRING_OBJECT);
    const bool flat = *search || requested;
    auto *global = flat ? root : _group (root, _ ("global"));
    auto *views = flat ? root : _group (root, _ ("views"));
    auto *utilities = flat ? root : _group (root, _ ("utility modules"));
    auto *operations_group
        = flat ? root : _group (root, _ ("processing modules"));
    unsigned found = GTK_INVALID_LIST_POSITION;
    auto add = [&] (GListStore *list, shortcut_target t, const char *type)
      {
        const auto title = _description (d, t);
        if (*search && !g_str_match_string (search, title.c_str (), true))
          return;
        if (requested && requested->name == t.name
            && requested->operation == t.operation)
          found = g_list_model_get_n_items (G_LIST_MODEL (list));
        _append (list, title, choice{ t, type });
      };
    for (const auto &spec : d.actions ().all ())
      add (spec->name.starts_with ("view/") || !spec->views.empty () ? views
           : spec->name.contains ('/') ? utilities
                                       : global,
           { spec->name }, _ ("action"));
    for (const auto *op : operations ())
      {
        auto *items = flat ? root : _group (operations_group, _ (op->label));
        add (items, { "", op->name, shortcut_effect::focus },
             _ ("processing module"));
        for (const auto &element : panel_element::list (op->name))
          {
            shortcut_target t{ element.key, op->name };
            t.effect = effects_for (t).front ();
            add (items, t, element.type_name ());
          }
        for (const auto &spec : op->fields)
          {
            shortcut_target t{ spec.key, op->name, shortcut_effect::edit };
            if (!parameter (t) || panel_element::find (t))
              continue;
            if (spec.hidden
                && (!requested || requested->operation != t.operation
                    || requested->name != t.name))
              {
                const auto id = resolve (d, t);
                if (!id
                    || !d.editor ()->panels ()->field (*id, t.name,
                                                       field_lookup::active))
                  continue;
              }
            if (std::holds_alternative<bool> (spec.initial))
              t.effect = shortcut_effect::toggle;
            add (items, t,
                 t.effect == shortcut_effect::toggle ? _ ("toggle")
                 : spec.choices.empty ()             ? _ ("slider")
                                                     : _ ("dropdown"));
          }
      }
    _fill (actions, root, false);
    if (found != GTK_INVALID_LIST_POSITION)
      {
        gtk_single_selection_set_selected (_model (actions), found);
        choose (*requested);
        gtk_list_view_scroll_to (actions, found, GTK_LIST_SCROLL_FOCUS,
                                 nullptr);
      }
    else if (*search
             && g_list_model_get_n_items (G_LIST_MODEL (_model (actions))))
      gtk_single_selection_set_selected (_model (actions), 0);
  }

  void
  list_bindings ()
  {
    selected.reset ();
    const auto *search = gtk_editable_get_text (GTK_EDITABLE (key_search));
    auto *root = g_list_store_new (GTK_TYPE_STRING_OBJECT);
    auto *active = *search ? root : _group (root, _ ("in active view"));
    auto *others = *search ? root : _group (root, _ ("other views"));
    auto available = d.actions ().bindings ();
    std::ranges::sort (available, {}, &shortcut::input);
    for (const auto &s : available)
      {
        if (*search
            && !g_str_match_string (search, _title (d, s).c_str (), true))
          continue;
        _append (d.actions ().lookup (s.input, d.view ()) == s ? active
                                                               : others,
                 _description (d, s.target), s);
      }
    _fill (bindings, root, true);
    sensitivity ();
    if (options.empty ())
      gtk_label_set_text (status,
                          _ ("select an action, then record a shortcut"));
  }

  void
  transfer (bool importing)
  {
    choose_files (
        receiver (), importing ? file_choice::open : file_choice::save,
        importing ? _ ("import shortcuts") : _ ("export shortcuts"),
        [weak = weak_from_this (), importing] (file_reply reply)
          {
            const auto self = weak.lock ();
            if (!self)
              return;
            if (!reply.error.empty ())
              return gtk_label_set_text (self->status, reply.error.c_str ());
            if (reply.paths.empty ())
              return;
            const auto file = reply.paths.front ();
            const auto before = self->d.actions ().changes ();
            const auto text = write_shortcuts (before);
            self->d.jobs ().start (
                importing ? _ ("import shortcuts") : _ ("export shortcuts"),
                [file, importing, text] (std::stop_token stop, job_progress &)
                  {
                    check_canceled (stop);
                    if (importing)
                      {
                        if (!std::filesystem::is_regular_file (file)
                            || std::filesystem::file_size (file) > 1024 * 1024)
                          throw std::invalid_argument (
                              _ ("invalid shortcut list"));
                        std::ifstream stream (file, std::ios::binary);
                        std::string contents (1024 * 1024 + 1, char{});
                        stream.read (contents.data (), contents.size ());
                        if (!stream.eof () || stream.bad ())
                          throw std::runtime_error (
                              _ ("could not read shortcuts"));
                        contents.resize (stream.gcount ());
                        return contents;
                      }
                    g_autoptr (GError) error = nullptr;
                    if (!g_file_set_contents_full (
                            file.c_str (), text.c_str (), text.size (),
                            G_FILE_SET_CONTENTS_CONSISTENT, 0600, &error))
                      throw std::runtime_error (error->message);
                    return std::string{};
                  },
                [weak, importing, before] (std::optional<std::string> contents,
                                           bool canceled) -> job_report
                  {
                    auto self = weak.lock ();
                    if (!self || canceled || !contents)
                      return {};
                    if (!importing)
                      return { _ ("shortcuts exported") };
                    if (self->d.actions ().changes () != before)
                      return { _ ("shortcuts changed, import again"),
                               severity::warning };
                    import_bindings (self->d, self->receiver (), *contents,
                                     [weak]
                                       {
                                         if (auto s = weak.lock ())
                                           s->list_bindings ();
                                       });
                    return {};
                  });
          });
  }

  void build (std::optional<shortcut_target> requested);
};
}

void
import_bindings (desk &d, GtkWidget *receiver, const std::string &text,
                 std::function<void ()> saved)
{
  const auto changes = read_shortcuts (text);
  d.actions ().validate (changes, true);
  confirm (receiver, _ ("import shortcuts"),
           _ ("replace current shortcuts with the imported set?"),
           [&d, changes, before = d.actions ().changes (), saved]
             {
               if (before != d.actions ().changes ())
                 return d.report (_ ("shortcuts changed, import again"),
                                  severity::warning);
               d.actions ().validate (changes, true);
               store (d, changes);
               if (saved)
                 saved ();
             });
}

static std::string
_details (desk &d, const shortcut &s)
{
  const auto &t = s.target;
  return std::format (
      "{} - {}, {} {}, {} {}", _title (d, s), _ (effects[unsigned (t.effect)]),
      _ ("speed"), t.speed, _ ("instance"),
      t.instance ? std::to_string (t.instance) : _ ("preferred"));
}

void
propose (desk &d, GtkWidget *receiver, shortcut next,
         std::function<void ()> saved)
{
  const auto conflicts = d.actions ().conflicts (next);
  auto apply = [&d, next, conflicts, saved]
    {
      if (conflicts != d.actions ().conflicts (next))
        return d.report (_ ("shortcuts changed, try again"),
                         severity::warning);
      store (d, d.actions ().assign (next));
      if (saved)
        saved ();
      else
        d.report (_title (d, next));
    };
  if (conflicts.empty ())
    return apply ();
  std::string message;
  for (const auto &s : conflicts)
    message += _details (d, s) + "\n";
  message += std::string (_ ("replace with")) + " " + _details (d, next) + "?";
  confirm (receiver, _ ("shortcut conflict"), message.c_str (), apply);
}

void
editor::build (std::optional<shortcut_target> requested)
{
  gtk_window_set_title (window, _ ("shortcuts"));
  gtk_window_set_modal (window, true);

  gtk_window_set_destroy_with_parent (window, true);
  gtk_window_set_default_size (window, 1012, 700);
  for (auto margin :
       { gtk_widget_set_margin_start, gtk_widget_set_margin_end,
         gtk_widget_set_margin_top, gtk_widget_set_margin_bottom })
    margin (GTK_WIDGET (body), 12);
  gtk_window_set_child (window, GTK_WIDGET (body));
  auto *guide
      = gtk_label_new (_ ("turn on visual shortcut mapping in the top panel, "
                          "point at a control and press a key to assign it"));
  gtk_label_set_wrap (GTK_LABEL (guide), true);
  gtk_label_set_xalign (GTK_LABEL (guide), 0);
  gtk_box_append (body, guide);
  auto *top = _box (body);
  _append (top, _ ("action"), -1);
  _append (top, _ ("type"), 138);
  actions = _list (body);
  auto *head = _box (body);
  _append (head, _ ("shortcut"), 160);
  _append (head, _ ("action"), -1);
  _append (head, _ ("effect"), 96);
  _append (head, _ ("speed"), 86);
  _append (head, _ ("instance"), 108);
  bindings = _list (body);
  auto *row = _box (body);
  gtk_label_set_xalign (status, 0);
  gtk_label_set_ellipsize (status, PANGO_ELLIPSIZE_END);
  gtk_widget_set_hexpand (GTK_WIDGET (status), true);
  gtk_box_append (row, GTK_WIDGET (status));
  gtk_string_list_append (GTK_STRING_LIST (gtk_drop_down_get_model (effect)),
                          _ ("effect"));
  gtk_box_append (row, GTK_WIDGET (effect));
  gtk_box_append (row, GTK_WIDGET (speed));
  gtk_spin_button_set_digits (speed, 3);
  gtk_spin_button_set_value (speed, 1);
  gtk_spin_button_set_value (instance, 0);
  gtk_box_append (row, GTK_WIDGET (instance));
  gtk_accessible_update_property (GTK_ACCESSIBLE (instance),
                                  GTK_ACCESSIBLE_PROPERTY_LABEL,
                                  _ ("instance"), -1);
  gtk_accessible_update_property (
      GTK_ACCESSIBLE (speed), GTK_ACCESSIBLE_PROPERTY_LABEL, _ ("speed"), -1);
  gtk_accessible_update_property (GTK_ACCESSIBLE (effect),
                                  GTK_ACCESSIBLE_PROPERTY_LABEL, _ ("effect"),
                                  -1);
  gtk_widget_set_tooltip_text (GTK_WIDGET (instance),
                               _ ("zero follows preferences, positive counts "
                                  "from first, negative from last"));
  record_button = button (row, _ ("record"), [this] { record (); });
  apply_button = button (row, _ ("apply"),
                         [this]
                           {
                             if (selected)
                               assign (selected->input);
                           });
  remove_button = button (row, _ ("remove"),
                          [this]
                            {
                              if (selected)
                                {
                                  store (d, d.actions ().remove (*selected));
                                  list_bindings ();
                                }
                            });
  auto *bottom = _box (body);
  gtk_search_entry_set_placeholder_text (GTK_SEARCH_ENTRY (action_search),
                                         _ ("search actions list"));
  gtk_search_entry_set_placeholder_text (GTK_SEARCH_ENTRY (key_search),
                                         _ ("search shortcuts list"));
  for (auto *w : { action_search, key_search })
    {
      gtk_widget_set_hexpand (w, true);
      gtk_box_append (bottom, w);
    }
  auto *fallback = gtk_check_button_new_with_label (_ ("enable fallbacks"));
  gtk_check_button_set_active (GTK_CHECK_BUTTON (fallback),
                               d.settings ().text ("accel", "enable_fallbacks")
                                   == "1");
  gtk_box_append (bottom, fallback);
  links.push_back (
      gtk::connect (fallback, "toggled",
                    [this] (GtkCheckButton *widget)
                      {
                        d.settings ().set_text (
                            "accel", "enable_fallbacks",
                            gtk_check_button_get_active (widget) ? "1" : "0");
                      }));
  button (bottom, _ ("export..."), [this] { transfer (false); });
  button (bottom, _ ("import..."), [this] { transfer (true); });
  button (bottom, _ ("restore..."),
          [this]
            {
              const auto restore = [this] (const char *key)
                {
                  store (d, read_shortcuts (
                                d.settings ().text ("accel", key, "[]")));
                  list_bindings ();
                };
              ask (receiver (), _ ("restore shortcuts?"),
                   { { _ ("defaults"),
                       [this]
                         {
                           store (d, {});
                           list_bindings ();
                         } },
                     { _ ("previous state"),
                       [restore] { restore ("previous"); } } });
            });
  button (bottom, _ ("close"), [this] { gtk_window_destroy (window); });
  for (auto *view : { actions, bindings })
    links.push_back (gtk::connect (
        _model (view), "notify::selected-item",
        [this, view] (GtkSingleSelection *model)
          {
            auto *row = GTK_TREE_LIST_ROW (
                gtk_single_selection_get_selected_item (model));
            if (!row)
              return;
            g_autoptr (GtkStringObject) item = _item (row);
            const auto &value = *gtk::attached<row_value> (item);
            selected.reset ();
            gtk_single_selection_set_selected (
                _model (view == actions ? bindings : actions),
                GTK_INVALID_LIST_POSITION);
            if (const auto *s = std::get_if<shortcut> (&value))
              {
                selected = *s;
                choose (s->target);
              }
            else if (const auto *option = std::get_if<choice> (&value))
              choose (option->target);
            else
              {
                stop ();
                options.clear ();
                sensitivity ();
              }
          }));
  links.push_back (gtk::connect (
      actions, "activate",
      [this] (GtkListView *, guint pos)
        {
          g_autoptr (GtkTreeListRow) row = GTK_TREE_LIST_ROW (
              g_list_model_get_item (G_LIST_MODEL (_model (actions)), pos));
          if (gtk_tree_list_row_is_expandable (row))
            gtk_tree_list_row_set_expanded (
                row, !gtk_tree_list_row_get_expanded (row));
          else
            record ();
        }));
  links.push_back (gtk::connect (action_search, "search-changed",
                                 [this] { list_actions (); }));
  links.push_back (gtk::connect (key_search, "search-changed",
                                 [this] { list_bindings (); }));
  links.push_back (gtk::connect (
      window, "unmap",
      [this]
        {
          // a retained transient can outlive the desk that supplied its
          // actions
          const auto keep = gtk::detach<std::shared_ptr<editor>> (window);
          stop ();
          cancel_dialog (receiver ());
          unbind_input (receiver ());
        }));
  bind_input (receiver (), { .capture = true,
                             .event = [this] (GdkEvent *input)
                               {
                                 const auto next = desktop_event (input);
                                 if (!next || next->action == phase::release)
                                   return false;
                                 if (next->input.type == kind::key
                                     && next->input.code == GDK_KEY_Escape)
                                   {
                                     if (listening)
                                       stop ();
                                     else
                                       gtk_window_close (window);
                                     return true;
                                   }
                                 if (!listening)
                                   return false;
                                 assign (next->input);
                                 return true;
                               } });
  list_bindings ();
  list_actions (requested);
  gtk_window_present (window);
}

void
show_editor (desk &d, std::optional<shortcut_target> selected,
             GtkWindow *parent)
{
  auto *window = GTK_WINDOW (gtk_window_new ());
  gtk_window_set_transient_for (window, parent ? parent : d.window ());
  auto state = std::make_shared<editor> (d, window);
  gtk::attach<std::shared_ptr<editor>> (window, state);
  state->build (selected);
}
}
