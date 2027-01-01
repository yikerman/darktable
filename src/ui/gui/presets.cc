/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ui/gui/presets.hpp"
#include "catalog/catalog_facts.h"
#include "core/work_queue.h"
#include "runtime/photo.h"
#include "ui/gtk_ffi.hpp"
#include "ui/gui/desktop/input.h"
#include "ui/panels/color_boundary.hpp"

#include <algorithm>
#include <cmath>
#include <exception>
#include <glib/gi18n.h>
#include <map>
#include <ranges>
#include <utility>

namespace dt
{
const setting<bool> builtins_first{ "modules", "default_presets_first",
                                    N_ ("sort built-in presets first"), true };
const setting<bool> hide_builtins{
  "plugins/darkroom", "hide_default_presets",
  N_ ("hide built-in presets for processing modules")
};
const setting<bool> ask_delete_preset{ "plugins/lighttable/preset",
                                       "ask_before_delete_preset",
                                       N_ ("ask before deleting a preset"),
                                       true };

const setting<int> ashift_autocrop_choice{ "ashift", "autocrop_value",
                                           "",       1,
                                           0,        2 };
const setting<bool> zoom_step{ "bauhaus", "zoom_step",
                               N_ ("scale slider step with min/max"), true };
const setting<bool> per_camera{ "plugins/darkroom/basecurve",
                                "auto_apply_percamera_presets",
                                N_ ("auto-apply per camera basecurve presets"),
                                false };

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
  welcome_page::workflow
};

template <class Entry>
static void
_prepare (std::span<Entry> entries, bool builtin, auto menu)
{
  // edit and delete use the last matching personal preset in catalog order
  if (!builtin)
    {
      bool matched = false;
      for (auto &entry :
           entries | std::views::reverse | std::views::transform (menu))
        if (entry.selected == true)
          entry.selected = !std::exchange (matched, true);
    }
  const auto key = [menu] (const Entry &row)
    {
      const auto &entry = std::invoke (menu, row);
      g_autofree char *folded = g_utf8_casefold (entry.label.c_str (), -1);
      g_autofree char *key = g_utf8_collate_key (folded, -1);
      return std::string (key);
    };
  std::ranges::stable_sort (entries, {}, key);
  for (auto &entry : entries | std::views::transform (menu))
    {
      if (!entry.label.contains ('|'))
        continue;
      // spaces in personal names belong to the user
      g_auto (GStrv) parts = g_strsplit (entry.label.c_str (), "|", -1);
      for (auto **part = parts; *part; ++part)
        {
          const char *text = builtin ? g_strstrip (*part) : *part;
          if (!*text)
            {
              entry.path.clear ();
              break;
            }
          if (part[1])
            entry.path.emplace_back (text);
          else
            entry.label = text;
        }
    }
}

void
prepare_presets (std::span<menu_action> entries, bool builtin)
{
  _prepare (entries, builtin, std::identity{});
}

preset_rows
module_choices (catalog_store &store, const module_presets &input,
                const revision_resources &resources, bool wheel)
{
  preset_rows rows;
  auto &choices = rows.choices;
  const auto &root = input.root;
  const auto id = input.id;
  const auto &initial = input.initial;
  const auto *item = find_instance (*root, id);
  const auto facts = read_metadata (store, root->source);

  const auto names
      = matching_presets (store, item->params.name, facts, &rows.personal);
  const auto &spec = operation (item->params.name);
  const auto chosen = workflow (store);

  // a disabled preset has a position on the wheel but no menu mark
  const bool match = wheel || item->enabled;
  const auto caption = [&] (std::string label, const partial_settings &preset)
    {
      const auto included = [&] (const field_spec &field)
        {
          return field.implicit
                 || std::ranges::contains (preset.keys, field.key);
        };
      if (preset.values == initial
          && std::ranges::all_of (spec.fields, included)
          && (!preset.blend
              || *preset.blend
                     == preset_blend{ .producer = preset.blend->producer }))
        label += std::string (" ") + _ ("(default)");
      return label;
    };
  if (!input.hide)
    {
      const preset_blend blend{ {},
                                item->coverage,
                                {},
                                item->opacity,
                                item->mode,
                                item->blend_ev,
                                item->blend_enabled };
      const auto add = [&] (const char *name, partial_settings preset)
        {
          std::string label = _ (name);
          if (std::ranges::contains (names, label))
            label += _ (" (built-in)");
          const bool selected = match && item->enabled == preset.enabled
                                && item->params == preset.values
                                && (!preset.blend || *preset.blend == blend);
          choices.push_back (
              { { caption (std::move (label), preset), {}, selected },
                { name, std::move (preset), true } });
        };
      if (const auto *name = workflow_preset_label (spec, chosen);
          name && !initial.name.empty ())
        {
          partial_settings preset{ initial, {}, true, preset_blend{} };
          for (const auto &[key, value] : initial.fields)
            preset.keys.push_back (key);
          add (name, std::move (preset));
        }
      for (const auto &choice : spec.presets)
        {
          if ((spec.scene_default && !input.mosaic)
              || !eligible (choice, facts, item->params, resources))
            continue;
          add (choice.label, builtin_preset (spec, choice));
        }
    }
  _prepare (std::span (choices), true, &preset_row::menu);
  const auto personal = choices.size ();

  for (const auto &name : names)
    {
      auto current = load_preset (store, spec.name, name);
      const auto after = apply_preset (*root, id, current);
      const bool selected = match && after && **after == *root;
      choices.push_back ({ { caption (name, current), {}, selected },
                           { name, std::move (current) } });
    }
  _prepare (std::span (choices).subspan (personal), false, &preset_row::menu);
  const auto commands = choices.size ();
  auto separator = choices.begin () + personal;
  if (!input.first)
    separator = std::rotate (choices.begin (), separator, choices.end ());
  if (personal && commands > personal)
    separator->menu.section = true;

  return rows;
}

const preset_row *
preset_rows::selected () const
{
  const auto it
      = std::ranges::find_last_if (choices, [] (const preset_row &row)
                                     { return row.menu.selected == true; })
            .begin ();
  return it == choices.end () ? nullptr : &*it;
}

void
preset_rows::select (const preset_entry *prior)
{
  if (!prior)
    return;
  const auto it = std::ranges::find (choices, *prior, &preset_row::entry);
  if (it != choices.end ())
    for (auto &row : choices)
      row.menu.selected = &row == &*it;
}

preset_rows
color_choices (catalog_store &store, std::string_view panel, const edit &root)
{
  preset_rows rows;
  const auto names = matching_presets (
      store, panel, read_metadata (store, root.source), &rows.personal);
  const auto initial = initial_color (root.input);
  const auto defaults = resolve_color_preset (panel, {}, initial);
  for (const auto &[name, saved] : color_presets (store, panel))
    {
      if (!std::ranges::binary_search (names, name))
        continue;
      const auto colors = resolve_color_preset (panel, saved, initial);
      const bool selected
          = (!colors.input || colors.input == root.color)
            && (!colors.working || colors.working == root.working)
            && (!colors.output
                || colors.output
                       == output_color{ root.output, root.output_profile });
      auto label = name;
      if (colors == defaults)
        label += std::string (" ") + _ ("(default)");
      rows.choices.push_back (
          { { std::move (label), {}, selected }, { name, saved } });
    }
  _prepare (std::span (rows.choices), false, &preset_row::menu);
  return rows;
}

namespace
{
struct preset_change
{
  // a matching row may require confirmation before the change is made
  using result = std::optional<style_id>;
  using action = std::function<result (catalog_store &)>;

  std::filesystem::path file;
  preset_writer writer;
  action work;
  bool accepted;
  std::function<void (result, std::exception_ptr)> finish;
  // the panel and the departing darkroom can each be waiting for this write
  std::map<GtkWidget *, std::function<void ()>> resume{};
  gtk::connection hidden{};
  std::optional<job<result>> running{};
  std::exception_ptr failure{};
  std::optional<revision_id> submitted{};

  bool
  saving () const
  {
    return writer.saving && writer.saving ();
  }

  bool
  canceled () const
  {
    return !accepted && !finish;
  }
};

// focus captures the edit before a possible reset. the newest successful
// match wins, independently of the order in which the readers finish
struct recent_presets
{
  struct observation
  {
    using match = std::function<recipe_name (catalog_store &)>;
    using result = std::variant<recipe_name, match>;

    work_queue &workers;
    std::filesystem::path file;
    match query;
    std::function<preset_save ()> save;
    std::optional<job<result>> reading{};
    bool replayed = false, certain = true;

    void
    start (std::function<void ()> ready)
    {
      reading = workers.submit (
          [file = file,
           query = std::move (query)] (std::stop_token stop) mutable -> result
            {
              try
                {
                  check_canceled (stop);
                  auto reader = catalog_store::read_only (file);
                  check_canceled (stop);
                  return query (reader);
                }
              catch (const catalog_error &e)
                {
                  if (!e.busy ())
                    throw;
                  return std::move (query);
                }
            },
          std::move (ready));
    }
  };

  std::shared_ptr<preset_change> writing{};
  std::uint64_t sequence = 0;
  recipe_name last{};
  bool certain = true;
  std::vector<observation> pending{};
  std::function<void ()> settled{};
  gtk::wakeup ready{ [this] { resolve (); } };
  gtk::wakeup written{ [this] { finish_write (); } };

  void
  clear ()
  {
    for (auto &item : pending)
      if (item.reading)
        item.reading->cancel ();
    pending.clear ();
    settled = {};
  }
  ~recent_presets () { clear (); }

  void
  finish ()
  {
    auto notify = std::move (settled);
    clear ();
    if (notify)
      notify ();
  }

  void
  record (recipe_name name)
  {
    last = std::move (name);
    certain = true;
    ++sequence;
  }

  void
  start_write ()
  {
    // the save observer hands accepted work to the desk queue even if the
    // photograph has been unbound by the time this save finishes
    auto submit = [next = writing, wake = written.remote ()]
      {
        if (next->canceled ())
          return;
        try
          {
            next->submitted = next->writer.head ();
            next->running = next->writer.workers->submit (
                [file = next->file, work = next->work,
                 accepted = next->accepted] (std::stop_token stop)
                  {
                    check_canceled (stop);
                    auto catalog = accepted ? catalog_store::existing (file)
                                            : catalog_store::read_only (file);
                    check_canceled (stop);
                    return work (catalog);
                  },
                wake);
            if (!next->running)
              throw std::runtime_error (_ ("job queue closed"));
          }
        catch (...)
          {
            next->failure = std::current_exception ();
            wake ();
          }
      };
    if (writing->saving ())
      writing->writer.after_save (std::move (submit));
    else
      submit ();
  }

  void
  finish_write ()
  {
    auto task = take_finished (writing->running);
    if (!task && !writing->failure && !writing->canceled ())
      return;
    preset_change::result result;
    try
      {
        if (task && !writing->canceled ())
          result = task->get ();
      }
    catch (const catalog_error &error)
      {
        // every retry requires a local save since this attempt was submitted
        if (error.busy ()
            && (writing->saving ()
                || writing->submitted != writing->writer.head ()))
          return start_write ();
        writing->failure = std::current_exception ();
      }
    catch (...)
      {
        writing->failure = std::current_exception ();
      }
    const auto done = std::exchange (writing, {});
    done->hidden = {};
    gtk::guard ("preset",
                [&]
                  {
                    if (done->finish)
                      done->finish (result, done->failure);
                    else if (done->failure)
                      std::rethrow_exception (done->failure);
                  });
    if (!pending.empty ())
      resolve ();
    for (const auto &[receiver, wake] : done->resume)
      wake ();
  }

  void
  resolve ()
  {
    if (writing)
      return;
    while (!pending.empty ())
      {
        auto &item = pending.back ();
        if (!item.reading)
          {
            if (item.save && item.save () == preset_save::active)
              return;
            item.start (ready.remote ());
            if (item.reading)
              return;
          }
        auto result = take_finished (item.reading);
        if (item.reading)
          return;
        bool known = false;
        if (result && result->status () == job_status::completed)
          {
            auto reply = result->get ();
            if (auto *choice = std::get_if<recipe_name> (&reply))
              {
                if (!choice->name.empty ())
                  {
                    last = std::move (*choice);
                    certain = item.certain;
                    return finish ();
                  }
                known = item.certain;
              }
            else if (!item.replayed && item.save
                     && item.save () != preset_save::idle)
              {
                item.query = std::get<observation::match> (std::move (reply));
                item.replayed = true;
                continue;
              }
          }
        // an inconclusive newer read cannot authorize overwriting an older
        // match
        pending.pop_back ();
        if (!known)
          (pending.empty () ? certain : pending.back ().certain) = false;
      }
    finish ();
  }
};

recent_presets &
_recent (GtkWidget *receiver)
{
  auto *window = GTK_WINDOW (gtk_widget_get_root (receiver));
  while (auto *parent = gtk_window_get_transient_for (window))
    window = parent;
  if (auto *recent = gtk::attached<recent_presets> (window))
    return *recent;
  return gtk::attach<recent_presets> (window);
}
}

bool
writing_presets (GtkWidget *receiver, std::function<void ()> ready)
{
  if (!gtk_widget_get_root (receiver))
    return false;
  auto &change = _recent (receiver).writing;
  if (change && ready)
    change->resume.insert_or_assign (receiver, std::move (ready));
  return bool (change);
}

bool
reading_presets (GtkWidget *receiver)
{
  if (!gtk_widget_get_root (receiver))
    return false;
  return !_recent (receiver).pending.empty ();
}

void
resume_preset_focus (GtkWidget *receiver)
{
  if (reading_presets (receiver))
    _recent (receiver).resolve ();
}

void
clear_preset_focus (GtkWidget *receiver)
{
  if (gtk_widget_get_root (receiver))
    _recent (receiver).clear ();
}

void
remember_preset (GtkWidget *receiver, recipe_name choice)
{
  auto &recent = _recent (receiver);
  recent.record (std::move (choice));
  recent.finish ();
}

recipe_name
last_preset (GtkWidget *receiver)
{
  return _recent (receiver).last;
}

recipe_name
preset_to_update (GtkWidget *receiver)
{
  const auto &recent = _recent (receiver);
  return recent.certain && recent.pending.empty () ? recent.last
                                                   : recipe_name{};
}

void
focus_preset (GtkWidget *receiver, catalog_store &store, work_queue *workers,
              std::function<recipe_name (catalog_store &)> match,
              std::function<void ()> ready, std::function<preset_save ()> save)
{
  if (!workers || store.file ().empty ())
    {
      auto choice = match (store);
      if (!choice.name.empty ())
        remember_preset (receiver, std::move (choice));
      return;
    }
  auto &recent = _recent (receiver);
  recent.pending.push_back (
      { *workers, store.file (), std::move (match), std::move (save) });
  recent.settled = std::move (ready);
  recent.resolve ();
}

std::string
update_preset_label (const std::string &name)
{
  g_auto (GStrv) parts = g_strsplit (name.c_str (), "|", -1);
  for (auto **part = parts; *part; ++part)
    g_strstrip (*part);
  g_autofree char *caption = g_strjoinv (" | ", parts);
  return std::string (_ ("update preset")) + " " + caption;
}

GtkEditable *
recipe_entry (GtkBox *box, const char *label, const std::string &text)
{
  auto *entry = gtk_entry_new ();
  gtk_editable_set_text (GTK_EDITABLE (entry), text.c_str ());
  gtk_entry_set_activates_default (GTK_ENTRY (entry), true);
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

namespace
{
struct recipe_form
{
  GtkWindow *window = nullptr;
  GtkLabel *feedback = nullptr;
  GtkWidget *content = nullptr;
  GtkWidget *cancel = nullptr;

  void
  pending (bool busy, bool accepted = false) const
  {
    if (!window)
      return;
    gtk_widget_set_sensitive (content, !busy);
    gtk_widget_set_sensitive (gtk_window_get_default_widget (window), !busy);
    gtk_widget_set_sensitive (cancel, !accepted);
  }

  void
  run (const std::function<void ()> &action) const
  {
    const auto held = gtk::hold (window);
    try
      {
        action ();
      }
    catch (const std::exception &error)
      {
        if (!feedback)
          throw;
        gtk_label_set_text (feedback, error.what ());
      }
  }
};

using submission = std::function<void (recipe_form)>;

submission
_accept (std::function<void ()> action)
{
  return [action = std::move (action)] (recipe_form form)
    {
      action ();
      gtk_window_destroy (form.window);
    };
}

recipe_form
_dialog (GtkWidget *receiver, const char *title, GtkBox *content,
         const char *accept, submission submit, menu_action alternative = {})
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
  gtk_box_append (GTK_BOX (buttons), cancel);
  links.push_back (gtk::connect (cancel, "clicked",
                                 [window] { gtk_window_destroy (window); }));
  const recipe_form form{ window, feedback, GTK_WIDGET (content), cancel };
  const auto add = [&] (const char *label, submission prepare)
    {
      auto *button = gtk_button_new_with_label (label);
      gtk_box_append (GTK_BOX (buttons), button);
      links.push_back (
          gtk::connect (button, "clicked",
                        [form, prepare = std::move (prepare)]
                          {
                            if (gtk_widget_get_sensitive (form.content))
                              form.run ([&] { prepare (form); });
                          }));
      return button;
    };
  if (alternative.activate)
    add (alternative.label.c_str (),
         _accept (std::move (alternative.activate)));
  gtk_window_set_default_widget (window, add (accept, std::move (submit)));
  bind_input (GTK_WIDGET (window),
              { .key =
                    [window, cancel] (guint key, GdkModifierType)
                  {
                    if (key != GDK_KEY_Escape)
                      return false;
                    if (gtk_widget_get_sensitive (cancel))
                      gtk_window_destroy (window);
                    return true;
                  },
                .capture = true });
  gtk_window_present (window);
  return form;
}
}

GtkWidget *
recipe_dialog (GtkWidget *receiver, const char *title, GtkBox *content,
               const char *accept, std::function<void ()> submit,
               menu_action alternative)
{
  return GTK_WIDGET (_dialog (receiver, title, content, accept,
                              _accept (std::move (submit)),
                              std::move (alternative))
                         .window);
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

}

std::function<std::vector<fact_condition> ()>
recipe_criteria (GtkBox *box, const std::vector<fact_condition> &conditions)
{
  std::vector<criterion> fields;
  for (const auto &field : camera_fields ())
    {
      if (!field.preset_criterion)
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
      for (const auto &c : conditions)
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
  return [fields = std::move (fields)]
    {
      std::vector<fact_condition> result;
      for (const auto &field : fields)
        if (auto c = field.read ())
          {
            check_preset_condition (*c);
            result.push_back (std::move (*c));
          }
      return result;
    };
}

static std::string
_operation (const valid_edit &root, preset_target target)
{
  if (auto *id = std::get_if<instance_id> (&target))
    return present (find_instance (*root, *id)).params.name;
  return std::get<const color_panel *> (target)->name;
}

static color_change
_capture (std::string_view panel, const edit &root)
{
  if (panel == input_color_panel)
    return { .input = root.color, .working = root.working };
  return { .output = output_color{ root.output, root.output_profile } };
}

namespace
{
struct preset_dialog
{
  GtkWidget *receiver;
  catalog_store &store;
  preset_writer writer;
  recipe_form form{};

  void
  run (preset_change::action work,
       std::function<void (preset_change::result)> done,
       bool accepted = true) const
  {
    if (!writer.workers || store.file ().empty ())
      return form.run ([&] { done (work (store)); });
    auto *owner = form.window ? GTK_WIDGET (form.window) : receiver;
    if (form.window && !gtk_widget_get_sensitive (form.content))
      return;
    // GtkText needs its focus-out event before its parent becomes insensitive
    const gtk::weak focus (form.window ? gtk_window_get_focus (form.window)
                                       : nullptr);
    if (focus)
      gtk_window_set_focus (form.window, nullptr);
    form.pending (true, accepted);
    auto &recent = _recent (owner);
    pre (!recent.writing);
    recent.writing = std::make_shared<preset_change> (
        store.file (), writer, std::move (work), accepted,
        [form = form, focus, done = std::move (done)] (
            preset_change::result result, std::exception_ptr failure)
          {
            form.run (
                [&]
                  {
                    form.pending (false);
                    if (focus)
                      gtk_window_set_focus (form.window, focus.get ());
                    if (failure)
                      std::rethrow_exception (failure);
                    done (result);
                  });
          });
    recent.writing->hidden
        = gtk::connect (owner, "unmap",
                        [change = recent.writing.get (), &recent]
                          {
                            change->finish = {};
                            if (!change->accepted)
                              {
                                if (change->running)
                                  change->running->cancel ();
                                else
                                  recent.written ();
                              }
                          });
    recent.start_write ();
  }

  void
  close () const
  {
    if (form.window)
      gtk_window_destroy (form.window);
  }
};

struct preset_value
{
  recipe_name previous;
  std::optional<style_id> source;
  preset_entry entry;
  revision_resources owned;
  recipe_options options;
  bool duplicate = false;

  std::optional<style_id>
  write (catalog_store &store, std::optional<style_id> overwrite) const
  {
    const auto &op = previous.operation;
    catalog_write tx (store);
    if (source)
      {
        const auto current = preset_id (store, op, previous.name);
        if (!current || current->value != source->value)
          throw std::invalid_argument (_ ("preset has changed"));
      }
    if (!overwrite && (duplicate || previous.name != entry.name))
      if (const auto conflict = preset_id (store, op, entry.name))
        return conflict;
    for (auto id : { duplicate ? std::nullopt : source, overwrite })
      if (id && !remove_preset (tx, op, *id))
        throw std::invalid_argument (_ ("preset has changed"));
    if (const auto *colors = std::get_if<color_change> (&entry.value))
      save_color_preset (tx, op, entry.name, { *colors, owned.assets },
                         options);
    else
      save_preset (tx, entry.name, std::get<partial_settings> (entry.value),
                   owned, options);
    tx.commit ();
    return {};
  }
};

void
_save (preset_dialog dialog, std::shared_ptr<const preset_value> value,
       std::function<void ()> saved = {},
       std::optional<style_id> overwrite = {})
{
  const auto before = _recent (dialog.receiver).sequence;
  dialog.run ([value, overwrite] (catalog_store &store)
                { return value->write (store, overwrite); },
              [=] (std::optional<style_id> conflict)
                {
                  const auto &name = value->entry.name;
                  if (conflict)
                    return confirm (
                        GTK_WIDGET (dialog.form.window),
                        _ ("overwrite preset?"), name.c_str (),
                        [=] { _save (dialog, value, saved, conflict); });
                  auto &recent = _recent (dialog.receiver);
                  if (recent.sequence == before)
                    {
                      recent.record ({ value->previous.operation, name });
                      if (saved)
                        saved ();
                    }
                  dialog.close ();
                });
}

void
_erase (preset_dialog dialog, recipe_name recipe, style_id id, bool ask,
        std::function<void ()> changed)
{
  auto erase = [=]
    {
      dialog.run (
          [recipe, id] (catalog_store &store)
            {
              catalog_write tx (store);
              if (!remove_preset (tx, recipe.operation, id))
                throw std::invalid_argument (_ ("preset has changed"));
              tx.commit ();
              return std::nullopt;
            },
          [=] (preset_change::result)
            {
              auto &recent = _recent (dialog.receiver);
              if (recent.last.operation == recipe.operation
                  && recent.last.name == recipe.name)
                recent.record ({});
              dialog.close ();
              if (changed)
                changed ();
            });
    };
  if (!ask)
    return erase ();
  auto prompt = [=]
    {
      confirm (dialog.receiver, _ ("delete preset?"), recipe.name.c_str (),
               erase);
    };
  if (!dialog.form.window)
    return prompt ();
  // a personal editor can outlive its original row
  dialog.run ([recipe] (catalog_store &store)
                { return preset_id (store, recipe.operation, recipe.name); },
              [=] (preset_change::result current)
                {
                  if (!current || current->value != id.value)
                    throw std::invalid_argument (_ ("preset has changed"));
                  prompt ();
                },
              false);
}
}

void
delete_preset (GtkWidget *receiver, catalog_store &store, recipe_name recipe,
               style_id id, bool ask, std::function<void ()> changed,
               preset_writer writer)
{
  _erase ({ receiver, store, std::move (writer) }, std::move (recipe), id, ask,
          std::move (changed));
}

void
update_preset (GtkWidget *receiver, catalog_store &store,
               const valid_edit &root, preset_target target,
               const revision_resources &resources,
               const personal_preset &previous, bool ask, preset_writer writer)
{
  const auto operation = _operation (root, target);
  const auto &name = previous.entry.name;
  preset_entry entry{ name, color_change{} };
  if (const auto *instance = std::get_if<instance_id> (&target))
    {
      const auto &old = std::get<partial_settings> (previous.entry.value);
      entry.value
          = capture_preset (root, *instance, old.keys, old.blend.has_value ());
    }
  else
    {
      auto colors = _capture (operation, *root);
      const auto &old = std::get<color_change> (previous.entry.value);
      if (old != color_change{})
        {
          if (!old.input)
            colors.input.reset ();
          if (!old.working)
            colors.working.reset ();
        }
      entry.value = colors;
    }
  const auto value = std::make_shared<const preset_value> (
      recipe_name{ operation, name }, previous.id, std::move (entry),
      resources, previous.options);
  auto save = [dialog = preset_dialog{ receiver, store, std::move (writer) },
               value] { _save (dialog, value); };
  if (ask)
    confirm (receiver, _ ("update preset?"), name.c_str (), save);
  else
    save ();
}

personal_preset
read_personal_preset (catalog_store &store, const recipe_name &recipe,
                      style_id id)
{
  const auto &[op, name] = recipe;
  personal_preset result{
    id, { name, color_change{} }, {}, recipe_settings (store, op, name)
  };
  if (color_panel_name (op))
    {
      auto choice = load_color_preset (store, op, name);
      result.entry.value = std::move (choice.colors);
      result.resources.assets = std::move (choice.profiles);
    }
  else
    result.entry.value = load_preset (store, op, name, &result.resources);
  return result;
}

static void
_edit (GtkWidget *receiver, catalog_store &store, std::string op,
       std::optional<personal_preset> previous, bool ask,
       std::function<void ()> changed, std::optional<valid_edit> root = {},
       instance_id target = {}, const revision_resources &resources = {},
       std::function<void (const std::string &)> saved = {},
       preset_writer writer = {})
{
  const auto name = previous ? previous->entry.name : std::string{};
  const recipe_name recipe{ op, name };
  const auto source = previous ? std::optional (previous->id) : std::nullopt;
  const auto options
      = previous ? std::move (previous->options) : recipe_options{};
  revision_resources owned;
  std::optional<partial_settings> old;
  color_change colors;
  const bool color = color_panel_name (op);
  if (previous)
    {
      owned = std::move (previous->resources);
      if (color)
        colors = std::get<color_change> (previous->entry.value);
      else
        old = std::get<partial_settings> (std::move (previous->entry.value));
    }
  owned.assets.insert_range (resources.assets);
  if (!color)
    {
      owned.revisions.insert_range (resources.revisions);
      owned.originals.insert_range (resources.originals);
    }
  auto *box = GTK_BOX (gtk_box_new (GTK_ORIENTATION_VERTICAL, 5));
  auto *title = recipe_entry (box, _ ("preset name"), name);
  auto *description
      = recipe_entry (box, _ ("description"), options.description);
  GtkCheckButton *reset = nullptr, *enabled = nullptr;
  if (color)
    {
      reset = recipe_check (
          box, _ ("reset all module parameters to their default values"),
          source && colors == color_change{});
      gtk_widget_set_sensitive (GTK_WIDGET (reset), root.has_value ());
    }
  else
    enabled = recipe_check (
        box, _ ("module enabled"),
        old ? old->enabled : present (find_instance (**root, target)).enabled);
  auto *automatic = recipe_check (
      box, _ ("auto apply this preset to matching images"), options.automatic);
  auto *filter
      = recipe_check (box, _ ("only show this preset for matching images"),
                      options.matching_only);
  auto *priority
      = recipe_entry (box, _ ("priority"), std::to_string (options.rank));
  auto *conditions = gtk_expander_new (_ ("matching images"));
  auto *rows = GTK_BOX (gtk_box_new (GTK_ORIENTATION_VERTICAL, 4));
  auto criteria = recipe_criteria (rows, options.conditions);
  gtk_expander_set_child (GTK_EXPANDER (conditions), GTK_WIDGET (rows));
  gtk_expander_set_expanded (GTK_EXPANDER (conditions),
                             options.automatic || options.matching_only);
  gtk_box_append (box, conditions);
  GtkCheckButton *blend = nullptr;
  std::vector<std::pair<std::string, GtkCheckButton *>> fields;
  if (!color)
    {
      const auto &spec = operation (op);
      if (root ? spec.formats ((*root)->input.kind).reads == picture::rgb
                     && spec.preserves_frame ()
               : old->blend.has_value ())
        blend = recipe_check (box, _ ("blending and masks"),
                              !old || old->blend.has_value ());
      for (const auto &field : spec.fields)
        if (!field.implicit)
          fields.emplace_back (
              field.key,
              recipe_check (
                  box, _ (field.label),
                  !old || std::ranges::contains (old->keys, field.key)));
    }
  auto &links = gtk::attach<gtk::connections> (box);
  for (auto *toggle : { automatic, filter })
    links.push_back (
        gtk::connect (toggle, "toggled",
                      [conditions, automatic, filter]
                        {
                          gtk_expander_set_expanded (
                              GTK_EXPANDER (conditions),
                              gtk_check_button_get_active (automatic)
                                  || gtk_check_button_get_active (filter));
                        }));
  GtkWidget *remove = nullptr;
  if (source)
    {
      auto *bar = GTK_BOX (gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 6));
      gtk_box_append (box, GTK_WIDGET (bar));
      auto *send = gtk_button_new_with_label (_ ("export..."));
      remove = gtk_button_new_with_label (_ ("delete"));
      gtk_box_append (bar, send);
      gtk_box_append (bar, remove);
      links.push_back (gtk::connect (
          send, "clicked", [send, &store, recipe]
            { export_recipes_dialog (send, store, { recipe }); }));
    }
  auto *duplicate
      = source ? recipe_check (box, _ ("create duplicate"), false) : nullptr;
  const auto form = _dialog (
      receiver, _ ("edit preset"), box, _ ("save"),
      [=, &store, owned = std::move (owned)] (recipe_form editor)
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
          next.conditions = criteria ();
          const std::string label = gtk_editable_get_text (title);
          if (label.empty () || label == _ ("new preset"))
            throw std::invalid_argument (_ ("please give preset a name"));
          preset_entry entry{ label, colors };
          if (reset)
            {
              if (gtk_check_button_get_active (reset))
                entry.value = color_change{};
              else if (colors == color_change{})
                entry.value = _capture (op, **root);
            }
          else
            {
              std::vector<std::string> keys;
              for (const auto &[key, button] : fields)
                if (gtk_check_button_get_active (button))
                  keys.push_back (key);
              const bool masks = blend && gtk_check_button_get_active (blend);
              auto choice
                  = old ? *old : capture_preset (*root, target, keys, masks);
              choice.enabled = gtk_check_button_get_active (enabled);
              choice.keys = std::move (keys);
              if (!masks)
                choice.blend.reset ();
              else if (!choice.blend)
                choice.blend
                    = capture_preset (*root, target, choice.keys, true).blend;
              entry.value = std::move (choice);
            }
          auto value = std::make_shared<const preset_value> (
              recipe, source, std::move (entry), owned, std::move (next),
              duplicate && gtk_check_button_get_active (duplicate));
          _save ({ receiver, store, writer, editor }, std::move (value),
                 [saved, label, changed]
                   {
                     if (saved)
                       saved (label);
                     if (changed)
                       changed ();
                   });
        });
  if (remove)
    links.push_back (gtk::connect (remove, "clicked",
                                   [=, &store]
                                     {
                                       _erase ({ remove, store, writer, form },
                                               recipe, *source, ask, changed);
                                     }));
}

void
edit_preset (GtkWidget *receiver, catalog_store &store, const valid_edit &root,
             preset_target target, const revision_resources &resources,
             std::optional<personal_preset> previous, bool ask,
             std::function<void (const std::string &)> saved,
             preset_writer writer)
{
  const auto *id = std::get_if<instance_id> (&target);
  _edit (receiver, store, _operation (root, target), std::move (previous), ask,
         {}, root, id ? *id : instance_id{}, resources, std::move (saved),
         std::move (writer));
}

namespace
{
struct imports
{
  GtkWidget *receiver;
  catalog_store &store;
  std::optional<std::string> operation;
  std::function<void ()> changed;
  std::vector<std::filesystem::path> files;

  void
  run (std::optional<bool> overwrite = {})
  {
    while (!files.empty ())
      {
        const auto file = files.back ();
        files.pop_back ();
        const auto key = inspect_recipe (file);
        if (operation ? *operation != key.operation : key.operation.empty ())
          throw std::invalid_argument (
              _ ("recipe belongs to a different module"));
        const bool exists = std::ranges::contains (
            preset_names (store, key.operation), key.name);
        if (exists && !overwrite)
          {
            ask_batch (receiver, _ ("replace recipe?"), key.name.c_str (),
                       { _ ("overwrite"), _ ("skip"), _ ("cancel") },
                       [rest = std::move (*this), key,
                        file] (std::size_t answer, bool all) mutable
                         {
                           if (answer == 2)
                             return;
                           if (answer == 0)
                             {
                               import_recipe (file, rest.store, key.operation,
                                              key.name);
                               if (rest.changed)
                                 rest.changed ();
                             }
                           rest.run (all ? std::optional (answer == 0)
                                         : std::nullopt);
                         });
            return;
          }
        if (exists && !overwrite.value ())
          continue;
        import_recipe (file, store, key.operation,
                       exists ? std::optional<std::string_view> (key.name)
                              : std::nullopt);
        if (changed)
          changed ();
      }
  }
};
}

void
import_recipe_dialog (GtkWidget *receiver, catalog_store &store,
                      std::optional<std::string> operation,
                      std::function<void ()> changed)
{
  const bool styles = operation && operation->empty ();
  choose_files (receiver, file_choice::open_many, _ ("import"),
                [receiver, &store, operation, changed] (file_reply reply)
                  {
                    if (!reply.error.empty ())
                      throw std::invalid_argument (reply.error);
                    std::ranges::reverse (reply.paths);
                    imports{ receiver, store, operation, changed,
                             std::move (reply.paths) }
                        .run ();
                  },
                {},
                { styles ? _ ("styles") : _ ("presets"),
                  { styles ? "dtstyle2" : "dtpreset2" } });
}

void
export_recipes_dialog (GtkWidget *receiver, catalog_store &store,
                       std::vector<recipe_name> recipes)
{
  choose_files (receiver, file_choice::folder, _ ("export"),
                [&store, recipes = std::move (recipes)] (file_reply reply)
                  {
                    if (!reply.error.empty ())
                      throw std::invalid_argument (reply.error);
                    if (reply.paths.empty ())
                      return;
                    for (const auto &entry : recipes)
                      {
                        auto name = entry.operation.empty ()
                                        ? entry.name + ".dtstyle2"
                                        : entry.operation + "_" + entry.name
                                              + ".dtpreset2";
                        g_strdelimit (name.data (), "/<>:\"\\|*?[]", '_');
                        export_recipe (reply.paths.front () / name, store,
                                       entry);
                      }
                  });
}

void
manage_presets (GtkWidget *receiver, catalog_store &store,
                const std::string &operation, const preset_ids &personal,
                std::function<void (preset_command)> choose, bool preview)
{
  std::vector<menu_action> choices;
  for (const auto &[name, id] : personal)
    choices.push_back (
        { name, [=, &store]
            {
              const auto command = [=] (preset_action action)
                {
                  return [=] { choose ({ action, { operation, name }, id }); };
                };
              std::vector<menu_action> menu;
              if (preview)
                menu.push_back (
                    { _ ("preview"), command (preset_action::preview) });
              menu.push_back ({ _ ("edit this preset..."),
                                command (preset_action::edit) });
              menu.push_back ({ _ ("export..."), [=, &store]
                                  {
                                    export_recipes_dialog (
                                        receiver, store,
                                        { { operation, name } });
                                  } });
              menu.push_back ({ _ ("delete this preset"),
                                command (preset_action::erase) });
              popup_menu (receiver, std::move (menu));
            } });
  prepare_presets (choices);
  choices.push_back (
      { _ ("import..."),
        [=, &store] { import_recipe_dialog (receiver, store, operation); } });
  popup_menu (receiver, std::move (choices));
}

namespace
{
struct preset_list
{
  catalog_store &store;
  const settings_store &settings;
  GtkWidget *search = gtk_search_entry_new ();
  GtkListBox *list = GTK_LIST_BOX (gtk_list_box_new ());
  GtkWidget *edit = gtk_button_new_with_label (_ ("edit..."));
  GtkWidget *remove = gtk_button_new_with_label (_ ("delete"));
  GtkWidget *send = gtk_button_new_with_label (_ ("export..."));
  gtk::connections links{};
  std::vector<recipe_name> personal{};

  const recipe_name *
  selected () const
  {
    auto *row = gtk_list_box_get_selected_row (list);
    return row ? gtk::attached<recipe_name> (row) : nullptr;
  }

  void
  show ()
  {
    const auto *key = selected ();
    gtk_widget_set_sensitive (edit, key != nullptr);
    gtk_widget_set_sensitive (remove, key != nullptr);
    gtk_widget_set_sensitive (send, !personal.empty ());
  }

  void
  filter ()
  {
    const auto *query = gtk_editable_get_text (GTK_EDITABLE (search));
    for (auto *row = gtk_widget_get_first_child (GTK_WIDGET (list)); row;
         row = gtk_widget_get_next_sibling (row))
      {
        const auto *label = gtk_widget_get_tooltip_text (row);
        const bool match = !*query || g_str_match_string (query, label, true);
        if (!match)
          gtk_list_box_unselect_row (list, GTK_LIST_BOX_ROW (row));
        gtk_widget_set_visible (row, match);
      }
    show ();
  }

  void
  refresh ()
  {
    gtk_list_box_remove_all (list);
    personal.clear ();
    const auto add = [&] (const char *operation, const char *label,
                          const std::string &name, bool builtin)
      {
        if (!builtin)
          personal.push_back ({ operation, name });
        auto text = std::string (_ (label)) + " - " + name;
        if (builtin)
          text += _ (" (built-in)");
        else
          {
            const auto info = recipe_settings (store, operation, name);
            if (info.automatic)
              text += _ (" (auto apply)");
            if (!info.description.empty ())
              text += " - " + info.description;
          }
        auto *row = GTK_LIST_BOX_ROW (gtk_list_box_row_new ());
        auto *caption = gtk_label_new (text.c_str ());
        gtk_label_set_xalign (GTK_LABEL (caption), 0);
        gtk_label_set_ellipsize (GTK_LABEL (caption), PANGO_ELLIPSIZE_END);
        gtk_widget_set_tooltip_text (GTK_WIDGET (row), text.c_str ());
        gtk_list_box_row_set_child (row, caption);
        if (!builtin)
          gtk::attach<recipe_name> (row, operation, name);
        gtk_list_box_append (list, GTK_WIDGET (row));
      };
    const auto chosen = workflow (store);
    for (const auto *spec : operations ())
      {
        if (const auto *name = workflow_preset_label (*spec, chosen))
          add (spec->name, spec->label, _ (name), true);
        for (const auto &preset : spec->presets)
          add (spec->name, spec->label, _ (preset.label), true);
        for (const auto &name : preset_names (store, spec->name))
          add (spec->name, spec->label, name, false);
      }
    for (const auto *panel : { input_color_panel, output_color_panel })
      for (const auto &name : preset_names (store, panel))
        add (panel,
             panel == input_color_panel ? N_ ("input color profile")
                                        : N_ ("output color profile"),
             name, false);
    filter ();
  }

  void
  build (GtkBox *box)
  {
    auto *root = GTK_WIDGET (box);
    gtk_search_entry_set_placeholder_text (GTK_SEARCH_ENTRY (search),
                                           _ ("search presets list"));
    gtk_box_append (box, search);
    auto *scroll = gtk_scrolled_window_new ();
    gtk_widget_set_size_request (scroll, -1, 240);
    gtk_list_box_set_activate_on_single_click (list, false);
    gtk_scrolled_window_set_child (GTK_SCROLLED_WINDOW (scroll),
                                   GTK_WIDGET (list));
    gtk_box_append (box, scroll);
    auto *bar = GTK_BOX (gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 4));
    gtk_box_append (box, GTK_WIDGET (bar));
    auto *load = gtk_button_new_with_label (_ ("import..."));
    for (auto *button : { edit, remove, load, send })
      gtk_box_append (bar, button);
    links.push_back (
        gtk::connect (search, "search-changed", [this] { filter (); }));
    links.push_back (gtk::connect (list, "row-selected", [this] { show (); }));
    const auto change = [this, root]
      {
        if (gtk_widget_get_sensitive (edit))
          {
            const auto &key = *selected ();
            if (auto id = preset_id (store, key.operation, key.name))
              _edit (root, store, key.operation,
                     read_personal_preset (store, key, *id),
                     settings.get (ask_delete_preset), [this] { refresh (); });
          }
      };
    links.push_back (gtk::connect (edit, "clicked", change));
    links.push_back (gtk::connect (list, "row-activated", change));
    const auto erase = [this, root]
      {
        if (const auto *key = selected ())
          if (auto id = preset_id (store, key->operation, key->name))
            delete_preset (root, store, *key, *id,
                           settings.get (ask_delete_preset),
                           [this] { refresh (); });
      };
    links.push_back (gtk::connect (remove, "clicked", erase));
    bind_input (GTK_WIDGET (list),
                { .key = [erase] (guint key, GdkModifierType)
                    {
                      if (key != GDK_KEY_Delete)
                        return false;
                      erase ();
                      return true;
                    } });
    links.push_back (gtk::connect (
        load, "clicked",
        [this, root]
          {
            import_recipe_dialog (root, store, {}, [this] { refresh (); });
          }));
    gtk_widget_set_tooltip_text (send, _ ("export all personal presets"));
    links.push_back (
        gtk::connect (send, "clicked", [this, root]
                        { export_recipes_dialog (root, store, personal); }));
    refresh ();
  }
};
}

void
preset_preferences (GtkBox *box, catalog_store &store,
                    const settings_store &settings)
{
  gtk::attach<preset_list> (box, store, settings).build (box);
}
}
