/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ui/gui/presets.hpp"
#include "ui/gtk_ffi.hpp"
#include "ui/gui/desktop/input.h"

#include <algorithm>
#include <cmath>
#include <glib/gi18n.h>

namespace dt
{
const setting<int> workflow_choice{
  "plugins/darkroom",
  "workflow",
  N_ ("auto-apply pixel workflow defaults"),
  int (pixel_workflow::sigmoid),
  0,
  int (pixel_workflow::none),
  { { int (pixel_workflow::sigmoid), N_ ("scene-referred (sigmoid)") },
    { int (pixel_workflow::filmic), N_ ("scene-referred (filmic)") },
    { int (pixel_workflow::agx), N_ ("scene-referred (AgX)") },
    { int (pixel_workflow::spektrafilm), N_ ("scene-referred (spektrafilm)") },
    { int (pixel_workflow::display), N_ ("display-referred (legacy)") },
    { int (pixel_workflow::none), N_ ("none") } },
  {},
  true
};

void
sort_presets (std::span<menu_action> entries)
{
  const auto key = [] (const menu_action &entry)
    {
      g_autofree char *folded = g_utf8_casefold (entry.label.c_str (), -1);
      g_autofree char *key = g_utf8_collate_key (folded, -1);
      return std::string (key);
    };
  std::ranges::stable_sort (entries, {}, key);
}

GtkEditable *
recipe_entry (GtkBox *box, const char *label, const std::string &text)
{
  auto *entry = gtk_entry_new ();
  gtk_editable_set_text (GTK_EDITABLE (entry), text.c_str ());
  gtk_entry_set_placeholder_text (GTK_ENTRY (entry), label);
  gtk_accessible_update_property (GTK_ACCESSIBLE (entry),
                                  GTK_ACCESSIBLE_PROPERTY_LABEL, label, -1);
  gtk_widget_set_tooltip_text (entry, label);
  gtk_widget_set_hexpand (entry, true);
  gtk_box_append (box, entry);
  return GTK_EDITABLE (entry);
}

GtkCheckButton *
recipe_check (GtkBox *box, const char *label, bool active)
{
  auto *button = GTK_CHECK_BUTTON (gtk_check_button_new_with_label (label));
  gtk_check_button_set_active (button, active);
  gtk_box_append (box, GTK_WIDGET (button));
  return button;
}

GtkWidget *
recipe_dialog (GtkWidget *receiver, const char *title, GtkBox *content,
               const char *accept, std::function<void ()> submit)
{
  auto *window = GTK_WINDOW (gtk_window_new ());
  gtk_window_set_transient_for (window,
                                GTK_WINDOW (gtk_widget_get_root (receiver)));
  gtk_window_set_destroy_with_parent (window, true);
  gtk_window_set_modal (window, true);
  gtk_window_set_title (window, title);
  gtk_window_set_default_size (window, 460, 530);
  auto &links = gtk::attach<gtk::connections> (window);
  links.push_back (gtk::connect (receiver, "unmap",
                                 [window] { gtk_window_destroy (window); }));
  auto *body = gtk_box_new (GTK_ORIENTATION_VERTICAL, 8);
  gtk_widget_set_margin_start (body, 12);
  gtk_widget_set_margin_end (body, 12);
  gtk_widget_set_margin_top (body, 12);
  gtk_widget_set_margin_bottom (body, 12);
  gtk_window_set_child (window, body);
  auto *scroll = gtk_scrolled_window_new ();
  gtk_scrolled_window_set_child (GTK_SCROLLED_WINDOW (scroll),
                                 GTK_WIDGET (content));
  gtk_widget_set_vexpand (scroll, true);
  gtk_box_append (GTK_BOX (body), scroll);
  auto *feedback = GTK_LABEL (gtk_label_new (nullptr));
  gtk_label_set_wrap (feedback, true);
  gtk_box_append (GTK_BOX (body), GTK_WIDGET (feedback));
  auto *buttons = gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 6);
  gtk_widget_set_halign (buttons, GTK_ALIGN_END);
  gtk_box_append (GTK_BOX (body), buttons);
  auto *cancel = gtk_button_new_with_label (_ ("cancel"));
  auto *save = gtk_button_new_with_label (accept);
  gtk_box_append (GTK_BOX (buttons), cancel);
  gtk_box_append (GTK_BOX (buttons), save);
  links.push_back (gtk::connect (cancel, "clicked",
                                 [window] { gtk_window_destroy (window); }));
  links.push_back (
      gtk::connect (save, "clicked",
                    [window, feedback, submit = std::move (submit)]
                      {
                        const auto hold = gtk::hold (window);
                        try
                          {
                            submit ();
                            gtk_window_destroy (window);
                          }
                        catch (const std::exception &e)
                          {
                            gtk_label_set_text (feedback, e.what ());
                          }
                      }));
  bind_input (GTK_WIDGET (window),
              { .key = [window] (guint key, GdkModifierType)
                  {
                    if (key != GDK_KEY_Escape)
                      return false;
                    gtk_window_destroy (window);
                    return true;
                  } });
  gtk_window_present (window);
  return GTK_WIDGET (window);
}

namespace
{
struct criterion
{
  std::string key;
  GtkEditable *first, *last;

  std::optional<fact_condition>
  read () const
  {
    const std::string a = gtk_editable_get_text (first);
    if (!last)
      return a.empty () ? std::nullopt
                        : std::optional (fact_condition{ key, a });
    const std::string b = gtk_editable_get_text (last);
    if (a.empty () && b.empty ())
      return {};
    const auto number = [] (const std::string &text)
      {
        const auto value = fact_number (text);
        if (!value && !text.empty ())
          throw std::invalid_argument (
              _ ("enter a number or leave the limit empty"));
        return value;
      };
    return fact_condition{ key, {}, number (a), number (b) };
  }
};

std::vector<criterion>
_criteria (GtkBox *box, const recipe_options &options)
{
  std::vector<criterion> fields;
  for (const auto &field : camera_fields ())
    {
      if (field.key == "flash_fired")
        continue;
      const auto add = [&] (const fact_condition &c)
        {
          auto *row = GTK_BOX (gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 5));
          gtk_box_append (box, GTK_WIDGET (row));
          const std::string label (field.key);
          auto *caption = gtk_label_new (_ (label.c_str ()));
          gtk_widget_set_size_request (caption, 108, -1);
          gtk_label_set_xalign (GTK_LABEL (caption), 0);
          gtk_box_append (row, caption);
          if (field.number)
            fields.push_back (
                { label,
                  recipe_entry (row, _ ("minimum"),
                                c.low ? fact_text (*c.low) : ""),
                  recipe_entry (row, _ ("maximum"),
                                c.high ? fact_text (*c.high) : "") });
          else
            fields.push_back (
                { label,
                  recipe_entry (row, _ ("pattern, * matches any text"),
                                c.pattern.value_or ("")),
                  nullptr });
        };
      const auto n = fields.size ();
      for (const auto &c : options.conditions)
        if (c.key == field.key)
          add (c);
      if (n == fields.size ()
          && (field.key == "make" || field.key == "model"
              || field.key == "lens" || field.key == "kind"
              || field.key == "iso" || field.key == "exposure"
              || field.key == "focal_length" || field.key == "aperture"
              || field.key == "monochrome"))
        add ({});
    }
  return fields;
}
}

void
edit_preset (GtkWidget *receiver, catalog_store &store, const valid_edit &root,
             instance_id target, const revision_resources &resources,
             const std::string &name)
{
  const auto &item = present (find_instance (*root, target));
  const auto &spec = operation (item.params.name);
  const auto options = name.empty ()
                           ? recipe_options{}
                           : recipe_settings (store, spec.name, name);
  revision_resources owned;
  const auto old
      = name.empty ()
            ? std::nullopt
            : std::optional (load_preset (store, spec.name, name, &owned));
  owned.assets.insert_range (resources.assets);
  owned.revisions.insert_range (resources.revisions);
  owned.originals.insert_range (resources.originals);
  auto *box = GTK_BOX (gtk_box_new (GTK_ORIENTATION_VERTICAL, 5));
  auto *title = recipe_entry (box, _ ("preset name"), name);
  auto *description
      = recipe_entry (box, _ ("description"), options.description);
  auto *enabled = recipe_check (box, _ ("module enabled"),
                                old ? old->enabled : item.enabled);
  auto *automatic = recipe_check (
      box, _ ("auto apply this preset to matching images"), options.automatic);
  auto *filter
      = recipe_check (box, _ ("only show this preset for matching images"),
                      options.matching_only);
  auto *priority
      = recipe_entry (box, _ ("priority"), std::to_string (options.rank));
  auto *conditions = gtk_expander_new (_ ("matching images"));
  auto *rows = GTK_BOX (gtk_box_new (GTK_ORIENTATION_VERTICAL, 4));
  auto criteria = _criteria (rows, options);
  gtk_expander_set_child (GTK_EXPANDER (conditions), GTK_WIDGET (rows));
  gtk_expander_set_expanded (GTK_EXPANDER (conditions),
                             options.automatic || options.matching_only);
  gtk_box_append (box, conditions);
  GtkCheckButton *blend = nullptr;
  if (spec.formats (root->input.kind).reads == picture::rgb && !spec.geometry)
    blend = recipe_check (box, _ ("blending and masks"),
                          !old || old->blend.has_value ());
  std::vector<std::pair<std::string, GtkCheckButton *>> fields;
  for (const auto &field : spec.fields)
    fields.emplace_back (
        field.key,
        recipe_check (box, _ (field.label),
                      !old || std::ranges::contains (old->keys, field.key)));
  recipe_dialog (
      receiver, _ ("edit preset"), box, _ ("save"),
      [=, &store, owned = std::move (owned)]
        {
          recipe_options next;
          next.description = gtk_editable_get_text (description);
          next.automatic = gtk_check_button_get_active (automatic);
          next.matching_only = gtk_check_button_get_active (filter);
          const auto rank = fact_number (gtk_editable_get_text (priority));
          if (!rank || *rank < INT32_MIN || *rank > INT32_MAX
              || std::trunc (*rank) != *rank)
            throw std::invalid_argument (_ ("enter an integer priority"));
          next.rank = std::int64_t (*rank);
          for (const auto &field : criteria)
            if (auto c = field.read ())
              next.conditions.push_back (std::move (*c));
          std::vector<std::string> keys;
          for (const auto &[key, button] : fields)
            if (gtk_check_button_get_active (button))
              keys.push_back (key);
          const bool masks = blend && gtk_check_button_get_active (blend);
          auto choice
              = old ? *old : capture_preset (root, target, keys, masks);
          choice.enabled = gtk_check_button_get_active (enabled);
          choice.keys = std::move (keys);
          if (!masks)
            choice.blend.reset ();
          else if (!choice.blend)
            choice.blend
                = capture_preset (root, target, choice.keys, true).blend;
          save_preset (store, gtk_editable_get_text (title), choice, owned,
                       next, name);
        });
}

void
import_recipe_dialog (GtkWidget *receiver, catalog_store &store,
                      std::string operation, std::function<void ()> changed)
{
  choose_files (receiver, file_choice::open, _ ("import"),
                [&store, operation, changed] (file_reply reply)
                  {
                    if (!reply.error.empty ())
                      throw std::invalid_argument (reply.error);
                    if (!reply.paths.empty ())
                      {
                        import_recipe (reply.paths.front (), store, operation);
                        if (changed)
                          changed ();
                      }
                  });
}

void
export_recipe_dialog (GtkWidget *receiver, catalog_store &store,
                      recipe_name recipe)
{
  choose_files (
      receiver, file_choice::save, _ ("export"),
      [&store, recipe] (file_reply reply)
        {
          if (!reply.error.empty ())
            throw std::invalid_argument (reply.error);
          if (!reply.paths.empty ())
            export_recipe (reply.paths.front (), store, recipe);
        },
      recipe.name + (recipe.operation.empty () ? ".dtstyle2" : ".dtpreset2"));
}

void
manage_presets (GtkWidget *receiver, catalog_store &store,
                const std::string &operation,
                std::function<void (const std::string &)> edit,
                std::function<void (const std::string &)> preview)
{
  std::vector<menu_action> choices;
  for (const auto &name : preset_names (store, operation))
    choices.push_back (
        { name, [=, &store]
            {
              std::vector<menu_action> menu;
              if (preview)
                menu.push_back (
                    { _ ("preview"), [preview, name] { preview (name); } });
              if (edit)
                menu.push_back ({ _ ("edit this preset..."),
                                  [edit, name] { edit (name); } });
              menu.push_back ({ _ ("export..."), [=, &store]
                                  {
                                    export_recipe_dialog (receiver, store,
                                                          { operation, name });
                                  } });
              menu.push_back (
                  { _ ("delete this preset"), [=, &store]
                      {
                        confirm (receiver, _ ("delete preset?"), name.c_str (),
                                 [=, &store]
                                   { remove_style (store, name, operation); });
                      } });
              popup_menu (receiver, std::move (menu));
            } });
  sort_presets (choices);
  choices.push_back (
      { _ ("import..."),
        [=, &store] { import_recipe_dialog (receiver, store, operation); } });
  popup_menu (receiver, std::move (choices));
}
}
