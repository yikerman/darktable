/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ui/gui/desktop/input.h"
#include "ui/gui/desktop/theme.h"
#include "ui/gui/preferences_dialogs.hpp"
#include "ui/gui/presets.hpp"
#include "ui/gui/view_router.hpp"
#include "ui/views/darkroom.hpp"

#include <algorithm>
#include <cmath>
#include <glib/gi18n.h>

namespace dt
{
namespace
{
const setting<int> preview_size{
  "plugins/lighttable/style", "preview_size", N_ ("preview size"), 0, 0, 1
};
const setting<int> normal_extent{
  "ui/style", "preview_size", N_ ("max style preview size"), 250, 100, 500
};
const setting<int> large_extent{
  "ui/style", "large_preview_size", N_ ("large style preview size"), 500, 100,
  800
};
const setting<int> mode{
  "plugins/lighttable/style", "applymode", N_ ("mode"), 0, 0, 1
};
const setting<int> list_height{ "plugins/lighttable/style",
                                "windowheight",
                                N_ ("height of the styles list"),
                                400,
                                1,
                                1000 };
// one logical row in the reference style list at the default text size
constexpr int list_height_step = 26;
const setting<bool> ask_delete{ "plugins/lighttable/style",
                                "ask_before_delete_style",
                                N_ ("ask before deleting a style"), true };
const setting<bool> hide_preview{ "ui_last", "styles_hide_preview",
                                  N_ ("hide preview") };
const setting<bool> duplicate{ "ui_last", "styles_create_duplicate",
                               N_ ("create duplicate") };

void
_preferences (desk &d)
{
  files::form form (d.window (), _ ("style preview settings"));
  gtk_window_set_default_size (form.window, 250, 116);
  auto *choice = files::choice (form.body, _ (preview_size.label),
                                { _ ("default"), _ ("large") },
                                d.settings ().get (preview_size));
  gtk_widget_set_tooltip_text (
      GTK_WIDGET (choice), _ ("change size of preview on tooltip of style"));
  form.accept (
      _ ("save"), [&d, choice]
        { d.settings ().set (preview_size, int (files::read (choice))); });
}

void
_remove (desk &d, std::optional<std::vector<std::string>> selection = {})
{
  auto styles = freeze_styles (d.store (), selection);
  const auto count = styles.size ();
  if (!count)
    return;
  const auto erase = [&d, styles = std::move (styles)]
    {
      if (!remove_styles (d.store (), styles))
        return d.report (_ ("a style changed before removal"),
                         severity::warning);
      d.events ().publish (catalog_change{});
    };
  if (!d.settings ().get (ask_delete))
    return erase ();
  auto *receiver = GTK_WIDGET (d.window ());
  if (selection)
    {
      std::string question;
      for (const auto &name : *selection)
        question += name + "\n";
      return confirm (receiver, _ ("delete style?"), question.c_str (), erase);
    }
  g_autofree char *question = g_strdup_printf (
      ngettext ("do you really want to remove %zu style?",
                "do you really want to remove %zu styles?", count),
      count);
  confirm (receiver, ngettext ("remove style?", "remove styles?", count),
           question, erase);
}

struct style_panel
{
  desk &d;
  GtkBox *box = GTK_BOX (gtk_box_new (GTK_ORIENTATION_VERTICAL, 4));
  GtkListBox *list = GTK_LIST_BOX (gtk_list_box_new ());
  gtk::weak<GtkWidget> scroller;
  GtkWidget *search = gtk_search_entry_new ();
  gtk::owned<GtkWidget> tip;
  GtkWidget *frame = nullptr;
  GtkPicture *preview = nullptr;
  int extent;
  std::string hovered;
  std::shared_ptr<const edit_style> shown;
  GtkCheckButton *hide, *copy;
  GtkWidget *apply, *create, *change, *remove, *send;
  gtk::connections links, rows;
  gtk::connection dialog, mapped, dismiss;
  std::string filter;
  std::set<std::string> expanded;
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
    if (scroller)
      unbind_input (scroller.get ());
    cancel ();
  }

  void
  cancel ()
  {
    if (task)
      task->cancel ();
    task.reset ();
  }

  std::vector<std::string>
  selected () const
  {
    std::vector<std::string> result;
    for (auto *row = gtk_widget_get_first_child (GTK_WIDGET (list)); row;
         row = gtk_widget_get_next_sibling (row))
      if (const auto *name = gtk::attached<std::string> (row);
          name && gtk_list_box_row_is_selected (GTK_LIST_BOX_ROW (row)))
        result.push_back (*name);
    return result;
  }

  void
  show ()
  {
    const auto any = !selected ().empty ();
    const bool photos = !d.targets (false).versions.empty ();
    gtk_widget_set_sensitive (apply, any && photos);
    gtk_widget_set_sensitive (create, photos);
    for (auto *w : { remove, send, change })
      gtk_widget_set_sensitive (w, any);
  }

  void
  rebuild (const std::vector<std::string> &selection)
  {
    rows.clear ();
    gtk_list_box_remove_all (list);
    std::set<std::string> groups;
    for (const auto &name : names)
      {
        std::size_t start = 0;
        int indent = 0;
        bool visible = true;
        for (;;)
          {
            const auto end = name.find ('|', start);
            if (end == std::string::npos)
              break;
            const auto path = name.substr (0, end);
            if (groups.insert (path).second)
              {
                if (std::ranges::any_of (
                        selection, [&] (const auto &n)
                          { return n.starts_with (path + "|"); }))
                  expanded.insert (path);
                auto *button = gtk_button_new ();
                auto *line
                    = GTK_BOX (gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 4));
                gtk_box_append (line, gtk_image_new_from_icon_name (
                                          expanded.contains (path)
                                              ? "pan-down-symbolic"
                                              : "pan-end-symbolic"));
                gtk_box_append (
                    line,
                    gtk_label_new (name.substr (start, end - start).c_str ()));
                gtk_button_set_child (GTK_BUTTON (button), GTK_WIDGET (line));
                gtk_widget_add_css_class (button, "flat");
                gtk_widget_set_margin_start (button, indent);
                auto *row = GTK_LIST_BOX_ROW (gtk_list_box_row_new ());
                gtk_list_box_row_set_selectable (row, false);
                gtk_list_box_row_set_activatable (row, false);
                gtk_list_box_row_set_child (row, button);
                gtk_widget_set_visible (GTK_WIDGET (row), visible);
                gtk_list_box_append (list, GTK_WIDGET (row));
                rows.push_back (gtk::connect (
                    button, "clicked",
                    [this, path]
                      {
                        if (!expanded.erase (path))
                          expanded.insert (path);
                        auto keep = selected ();
                        if (!expanded.contains (path))
                          std::erase_if (
                              keep, [&] (const auto &n)
                                { return n.starts_with (path + "|"); });
                        rebuild (keep);
                      }));
              }
            visible &= expanded.contains (path);
            indent += 16;
            start = end + 1;
          }
        auto *row = GTK_LIST_BOX_ROW (gtk_list_box_row_new ());
        auto *label = gtk_label_new (name.substr (start).c_str ());
        gtk_label_set_ellipsize (GTK_LABEL (label), PANGO_ELLIPSIZE_MIDDLE);
        gtk_label_set_xalign (GTK_LABEL (label), 0);
        gtk_widget_set_margin_start (label, indent + 16);
        gtk_list_box_row_set_child (row, label);
        gtk_widget_set_visible (GTK_WIDGET (row), visible);
        gtk_list_box_append (list, GTK_WIDGET (row));
        gtk::attach<std::string> (row, name);
        if (std::ranges::contains (selection, name))
          gtk_list_box_select_row (list, row);
        gtk_widget_set_has_tooltip (GTK_WIDGET (row), true);
        rows.push_back (gtk::connect (
            row, "query-tooltip",
            [this, name] (GtkWidget *self, int, int, bool, GtkTooltip *tooltip)
              {
                if (!tooltips_enabled (self))
                  return false;
                if (hovered != name || !tip
                    || !gtk_widget_get_mapped (tip.get ()))
                  tooltip_for (name);
                gtk_tooltip_set_custom (tooltip, tip.get ());
                return true;
              }));
      }
    show ();
  }

  void
  refresh ()
  {
    auto next = style_names (d.store (), filter);
    if (next != names)
      {
        names = std::move (next);
        rebuild (selected ());
      }
    else
      show ();
    refresh_preview ();
  }

  void
  refresh_preview ()
  {
    if (tip && gtk_widget_get_mapped (tip.get ())
        && std::ranges::contains (names, hovered))
      render ();
  }

  void
  tooltip_for (const std::string &name)
  {
    cancel ();
    const auto description
        = recipe_settings (d.store (), {}, name).description;
    hovered = name;
    tip = gtk::hold (gtk_box_new (GTK_ORIENTATION_VERTICAL, 3));
    shown = std::make_shared<const edit_style> (load_style (d.store (), name));
    auto *body = GTK_BOX (tip.get ());
    const auto title = [body] (const std::string &text)
      {
        g_auto (GStrv) parts = g_strsplit (text.c_str (), "|", -1);
        for (auto *part = parts; *part; ++part)
          g_strstrip (*part);
        g_autofree char *joined = g_strjoinv (" | ", parts);
        auto *w = gtk_label_new (joined);
        gtk_label_set_max_width_chars (GTK_LABEL (w), 30);
        gtk_label_set_wrap (GTK_LABEL (w), true);
        gtk_widget_add_css_class (w, "heading");
        gtk_box_append (body, w);
        gtk_box_append (body, gtk_separator_new (GTK_ORIENTATION_HORIZONTAL));
      };
    title (name);
    if (!description.empty ())
      title (description);
    std::map<std::string_view, int> counts;
    for (const auto &item : shown->fragment->stack)
      {
        const auto index = counts[item.params.name]++;
        const auto text
            = std::string (item.enabled ? "● " : "○ ")
              + _ (operation (item.params.name).label) + " ("
              + (item.name.empty () ? std::to_string (index) : item.name)
              + ")";
        auto *w = gtk_label_new (text.c_str ());
        gtk_widget_set_halign (w, GTK_ALIGN_START);
        gtk_widget_set_margin_start (w, 6);
        gtk_box_append (body, w);
      }
    const auto &settings = d.settings ();
    extent = settings.get (settings.get (preview_size) ? large_extent
                                                       : normal_extent);
    frame = gtk_overlay_new ();
    gtk_widget_set_size_request (frame, extent, extent);
    gtk_widget_set_halign (frame, GTK_ALIGN_CENTER);
    preview = GTK_PICTURE (gtk_picture_new ());
    gtk_overlay_add_overlay (GTK_OVERLAY (frame), GTK_WIDGET (preview));
    gtk_box_append (body, gtk_separator_new (GTK_ORIENTATION_HORIZONTAL));
    gtk_box_append (body, frame);
    auto *hint
        = gtk_label_new (_ ("available styles,\ndouble-click to apply"));
    gtk_widget_set_halign (hint, GTK_ALIGN_START);
    gtk_box_append (body, hint);
    dismiss = gtk::connect (body, "unmap", [this] { cancel (); });
    mapped = gtk::connect (body, "map", [this] { render (); });
  }

  void
  render ()
  {
    cancel ();
    gtk_picture_set_paintable (preview, nullptr);
    const auto targets = d.targets (false);
    const bool visible
        = !gtk_check_button_get_active (hide) && !targets.versions.empty ();
    gtk_widget_set_visible (frame, visible);
    if (!visible)
      return;
    // the reference preview has a fixed pixel extent inside a logical square
    const auto scale = gtk_widget_get_scale_factor (frame);
    const int margin = extent - extent / scale;
    gtk_widget_set_margin_end (GTK_WIDGET (preview), margin);
    gtk_widget_set_margin_bottom (GTK_WIDGET (preview), margin);
    std::optional<document_data> live;
    if (auto *room = d.editor (); room && room->current ())
      {
        const auto &doc = room->current ()->document;
        live.emplace (doc.version (), doc.editor.current (), doc.resources);
      }
    task = d.workers ().submit (
        [target = targets.versions.front (), path = d.store ().file (), live,
         monitor = d.output ().device, engine = d.engine (), style = shown,
         size = extent,
         filters = preferred_filters (d.settings ())] (std::stop_token stop)
          {
            auto store = catalog_store::read_only (path);
            auto document = live ? *live : read_document (store, target);
            auto &resources = document.resources;
            // a tooltip always appends (src/imageio/imageio.c:1830)
            const auto result = checked (preview_styles (
                store, document.version.id, document.root, { style.get (), 1 },
                paste_mode::append, resources));
            for (auto &[id, binding] : resources.originals)
              if (!binding)
                {
                  check_canceled (stop);
                  auto file = resolve_source (store, id);
                  if (auto *source = std::get_if<resolved_source> (&file))
                    binding = source->source;
                }
            if (!resources.originals.at (document.version.source))
              throw unavailable_original ();
            return render_thumbnail (
                std::make_shared<const thumbnail_request> (
                    browse_cell{}, document.version, thumbnail_kind::edited,
                    size, monitor, result, std::move (resources), false,
                    filters),
                stop, engine);
          },
        complete.remote ());
  }

  void
  use (const std::vector<std::string> &selection)
  {
    const auto targets = freeze_style_targets (d.store (), d.targets (false));
    if (targets.empty ())
      return d.report (_ ("no images selected"));
    std::vector<edit_style> styles;
    for (const auto &name : selection)
      styles.push_back (load_style (d.store (), name));
    apply_parts (d, targets, styles,
                 d.editor () ? paste_mode::append
                             : paste_mode (d.settings ().get (mode)),
                 !d.editor () && gtk_check_button_get_active (copy));
  }

  void
  edit_selected (std::vector<std::string> remaining)
  {
    const auto name = remaining.front ();
    remaining.erase (remaining.begin ());
    auto *window = edit_style_dialog (
        d, GTK_WIDGET (box), load_style (d.store (), name), name,
        [this, name] (const std::string &next)
          {
            auto keep = selected ();
            std::ranges::replace (keep, name, next);
            names = style_names (d.store (), filter);
            rebuild (keep);
          });
    if (!remaining.empty ())
      dialog = gtk::connect (window, "unmap",
                             [this, remaining]
                               {
                                 next_dialog = gtk::idle (
                                     [this, remaining]
                                       { edit_selected (remaining); });
                               });
  }

  void
  create_from (browse_targets targets)
  {
    const auto id = targets.versions.back ();
    targets.versions.pop_back ();
    auto source = source_parts (d, { targets.generation, { id } });
    edit_style_dialog (
        d, GTK_WIDGET (box), std::move (source), {},
        [this, remaining = std::move (targets)] (const std::string &) mutable
          {
            if (!remaining.versions.empty ())
              next_dialog = gtk::idle (
                  [this, targets = std::move (remaining)] () mutable
                    { create_from (std::move (targets)); });
          });
  }

  void
  resize_list (int cap)
  {
    const auto round_up = [] (int height)
      {
        return (height + list_height_step - 1) / list_height_step
               * list_height_step;
      };
    const int height = round_up (cap);
    gtk_widget_set_size_request (scroller.get (), -1,
                                 std::min (height, round_up (250)));
    gtk_scrolled_window_set_max_content_height (
        GTK_SCROLLED_WINDOW (scroller.get ()), height);
  }

  void
  build ()
  {
    auto *root = GTK_WIDGET (box);
    gtk_search_entry_set_placeholder_text (GTK_SEARCH_ENTRY (search),
                                           _ ("filter style names"));
    gtk_widget_set_tooltip_text (search, _ ("filter style names"));
    gtk_box_append (box, search);
    auto *scroll = GTK_SCROLLED_WINDOW (gtk_scrolled_window_new ());
    scroller = GTK_WIDGET (scroll);
    gtk_scrolled_window_set_policy (scroll, GTK_POLICY_NEVER,
                                    GTK_POLICY_AUTOMATIC);
    gtk_scrolled_window_set_propagate_natural_height (scroll, true);
    gtk_scrolled_window_set_child (scroll, GTK_WIDGET (list));
    resize_list (d.settings ().get (list_height));
    bind_input (
        GTK_WIDGET (scroll),
        { .scroll =
              [this] (pointer_sample p, double dx, double dy)
            {
              if (p.modifiers != (GDK_SHIFT_MASK | GDK_ALT_MASK))
                return false;
              const auto steps
                  = int (std::abs (dx) > std::abs (dy) ? -dx : dy);
              if (!steps)
                return false;
              const int cap = std::clamp (
                  d.settings ().get (list_height) + list_height_step * steps,
                  list_height.minimum, list_height.maximum);
              d.settings ().set (list_height, cap);
              resize_list (cap);
              g_autofree char *message
                  = g_strdup_printf (_ ("never show more than %d lines"),
                                     1 + cap / list_height_step);
              d.report (message);
              return true;
            },
          .capture = true,
          .discrete = true });
    gtk_box_append (box, GTK_WIDGET (scroll));
    gtk_widget_set_tooltip_text (
        GTK_WIDGET (list), _ ("available styles,\ndouble-click to apply"));
    gtk_list_box_set_selection_mode (list, GTK_SELECTION_MULTIPLE);
    gtk_list_box_set_activate_on_single_click (list, false);
    hide = recipe_check (box, _ (hide_preview.label),
                         d.settings ().get (hide_preview));
    gtk_widget_set_tooltip_text (GTK_WIDGET (hide),
                                 _ ("hide preview of style on tooltip"));
    copy = recipe_check (box, _ (duplicate.label),
                         d.settings ().get (duplicate));
    gtk_widget_set_tooltip_text (
        GTK_WIDGET (copy),
        _ ("creates a duplicate of the image before applying style"));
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
            refresh ();
          });
    gtk_widget_set_tooltip_text (chooser,
                                 _ ("how to handle existing history"));
    gtk_box_append (box, chooser);
    const auto line = [&]
      {
        auto *row = GTK_BOX (gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 3));
        gtk_box_set_homogeneous (row, true);
        gtk_box_append (box, GTK_WIDGET (row));
        return row;
      };
    auto *row = line ();
    const auto button
        = [&] (const char *title, const char *hint, std::function<void ()> run)
      {
        auto *w = gtk_button_new_with_label (title);
        gtk_widget_set_tooltip_text (w, hint);
        gtk_label_set_ellipsize (
            GTK_LABEL (gtk_button_get_child (GTK_BUTTON (w))),
            PANGO_ELLIPSIZE_END);
        gtk_box_append (row, w);
        links.push_back (gtk::connect (w, "clicked", std::move (run)));
        return w;
      };
    create = button (_ ("create..."),
                     _ ("create styles from history stack of selected images"),
                     [this]
                       {
                         auto targets = d.targets (false);
                         std::ranges::reverse (targets.versions);
                         create_from (std::move (targets));
                       });
    change
        = button (_ ("edit..."), _ ("edit the selected styles in list above"),
                  [this] { edit_selected (selected ()); });
    remove = button (_ ("remove"),
                     _ ("removes the selected styles in list above"),
                     [this] { _remove (d, selected ()); });
    row = line ();
    button (_ ("import..."), _ ("import styles from files"),
            [this, root]
              {
                import_recipe_dialog (
                    root, d.store (), "",
                    [this] { d.events ().publish (catalog_change{}); });
              });
    send = button (_ ("export..."),
                   _ ("export the selected styles into files"),
                   [this, root]
                     {
                       std::vector<recipe_name> styles;
                       for (const auto &name : selected ())
                         styles.push_back ({ {}, name });
                       export_recipes_dialog (root, d.store (),
                                              std::move (styles));
                     });
    row = line ();
    apply = button (
        _ ("apply"),
        _ ("apply the selected styles in list above to selected images"),
        [this] { use (selected ()); });
    links.push_back (gtk::connect (list, "row-activated",
                                   [this] (GtkListBox *, GtkListBoxRow *row)
                                     {
                                       if (const auto *name
                                           = gtk::attached<std::string> (row))
                                         use ({ *name });
                                     }));
    links.push_back (
        gtk::connect (list, "selected-rows-changed",
                      [this]
                        {
                          if (gtk_widget_get_root (GTK_WIDGET (list)))
                            show ();
                        }));
    links.push_back (gtk::connect (
        hide, "toggled",
        [this]
          {
            d.settings ().set (hide_preview,
                               bool (gtk_check_button_get_active (hide)));
            refresh_preview ();
          }));
    links.push_back (gtk::connect (
        search, "activate",
        [this]
          {
            const auto *text = gtk_editable_get_text (GTK_EDITABLE (search));
            if (std::ranges::contains (names, text))
              use ({ text });
          }));
    links.push_back (gtk::connect (
        search, "search-changed",
        [this]
          {
            auto *entry = GTK_EDITABLE (search);
            const std::string text = gtk_editable_get_text (entry);
            const bool completing = text.size () > filter.size ();
            filter = text;
            auto matches = style_names (d.store (), text);
            if (!text.empty ())
              for (const auto &name : matches)
                for (auto i = name.find ('|'); i != name.npos;
                     i = name.find ('|', i + 1))
                  expanded.insert (name.substr (0, i));
            names = std::move (matches);
            rebuild ({});
            if (completing && names.size () == 1
                && names.front ().starts_with (text) && text != names.front ())
              {
                gtk_editable_set_text (entry, names.front ().c_str ());
                gtk_editable_select_region (
                    entry, g_utf8_strlen (text.c_str (), -1), -1);
              }
          }));
  }
};

panel_instance
_styles (desk &d)
{
  auto s = std::make_shared<style_panel> (d);
  s->build ();
  return { .widget = GTK_WIDGET (s->box),
           .owner = s,
           .update = [s] { s->refresh (); },
           .reset = [&d] { _remove (d); },
           .display = [s] { s->refresh_preview (); } };
}
}

namespace parts
{
extern const part recipes{
  .panels = { { .name = "styles",
                .label = N_ ("styles"),
                .views = { "lighttable" },
                .side = panel_side::right,
                .position = 25,
                .build = _styles,
                .expanded = false,
                .resettable = true,
                .help = "module-reference/utility-modules/shared/styles/",
                .preferences = _preferences,
                .optional_views = { "darkroom" } } },
  .settings
  = { { "styles", N_ ("styles"), { &ask_delete } },
      { "presets",
        N_ ("presets"),
        { &builtins_first, &hide_builtins, &ask_delete_preset },
        {},
        [] (desk &d, GtkBox *box)
          { preset_preferences (box, d.store (), d.settings ()); } } }
};
}
}
