/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ui/gui/welcome.hpp"
#include "catalog/retention.h"
#include "ui/gtk_ffi.hpp"
#include "ui/gui/desktop/theme.h"
#include "ui/gui/preferences_dialogs.hpp"
#include "ui/gui/view_router.hpp"

#include <algorithm>
#include <cmath>
#include <format>
#include <glib/gi18n.h>
#include <map>
#include <sstream>
#include <type_traits>
#include <utility>

namespace dt
{
namespace fs = std::filesystem;

std::vector<fs::path>
known_catalogs (const settings_store &settings)
{
  std::vector<fs::path> list;
  std::istringstream lines (settings.text ("catalogs", "recent"));
  for (std::string line; std::getline (lines, line);)
    if (std::error_code error; fs::is_regular_file (line, error))
      list.emplace_back (line);
  return list;
}

void
remember_catalog (settings_store &settings, const fs::path &catalog)
{
  auto list = known_catalogs (settings);
  const auto path = fs::absolute (catalog).lexically_normal ();
  std::erase (list, path);
  list.insert (list.begin (), path);
  std::string text;
  for (std::size_t i = 0; i < std::min<std::size_t> (list.size (), 10); ++i)
    text += list[i].string () + "\n";
  settings.set_text ("catalogs", "recent", text);
}

static std::string
_collect (const fs::path &catalog)
{
  const auto failed = [] (const std::exception &error)
    {
      return std::string (_ ("superseded edits were not removed")) + " - "
             + error.what ();
    };
  std::error_code missing;
  if (!fs::file_size (catalog, missing) || missing)
    return {};
  try
    {
      {
        auto store = catalog_store::maintenance (catalog);
        edit_events events;
        if (!recover_file_ops (store, events).empty ())
          return _ ("file operations need attention");
      }
      collect_unreachable (catalog, {});
    }
  catch (const catalog_error &error)
    {
      // another window has the catalog open, and with it perhaps some of the
      // edits
      if (!error.busy ())
        return failed (error);
    }
  catch (const std::exception &error)
    {
      return failed (error);
    }
  return {};
}

static GtkWidget *
_picture (const char *resource, int width)
{
  auto *widget = gtk_picture_new_for_resource (resource);
  auto *paintable = gtk_picture_get_paintable (GTK_PICTURE (widget));
  const auto height = static_cast<int> (std::lround (
      width / gdk_paintable_get_intrinsic_aspect_ratio (paintable)));
  // keep the svg intrinsic size out of the layout without resampling it
  auto *frame = GTK_OVERLAY (gtk_overlay_new ());
  gtk_widget_set_size_request (GTK_WIDGET (frame), width, height);
  gtk_widget_set_halign (GTK_WIDGET (frame), GTK_ALIGN_START);
  gtk_overlay_add_overlay (frame, widget);
  return GTK_WIDGET (frame);
}

startup_window
show_startup_splash (GtkApplication *app, const settings_store &settings,
                     const char *version, bool force)
{
  if (!force && !settings.get (show_splash_screen))
    return {};

  const auto error = apply_theme (gdk_display_get_default ());
  if (!error.empty ())
    g_warning ("%s", error.c_str ());

  startup_window window (
      g_object_ref (open_window (app, _ ("darktable starting"))));
  gtk_widget_add_css_class (GTK_WIDGET (window.get ()), "startup-splash");
  gtk_window_set_decorated (window.get (), false);
  gtk_window_set_resizable (window.get (), false);
  gtk_window_set_deletable (window.get (), false);
  gtk::on (window.get (), "close-request", [] { return true; });
  gtk_window_set_default_size (window.get (), 720, -1);

  auto *body = GTK_BOX (gtk_box_new (GTK_ORIENTATION_VERTICAL, 0));
  auto *header = GTK_BOX (gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 25));
  gtk_widget_add_css_class (GTK_WIDGET (header), "splash-heading");
  auto *logo = GTK_BOX (gtk_box_new (GTK_ORIENTATION_VERTICAL, 2));
  gtk_box_append (logo, _picture (seasonal_logo_resource (), 150));
  g_autoptr (GDateTime) now = g_date_time_new_now_local ();
  const auto years = std::format ("© 2009-{}", g_date_time_get_year (now));
  auto *copyright = gtk_label_new (years.c_str ());
  gtk_widget_add_css_class (copyright, "splash-copyright");
  gtk_box_append (logo, copyright);
  gtk_box_append (header, GTK_WIDGET (logo));
  auto *title = GTK_BOX (gtk_box_new (GTK_ORIENTATION_VERTICAL, 4));
  gtk_widget_set_valign (GTK_WIDGET (title), GTK_ALIGN_CENTER);
  gtk_box_append (title,
                  _picture ("/org/darktable/themes/darktable.svg", 320));
  auto *number = gtk_label_new (version);
  gtk_widget_add_css_class (number, "splash-version");
  gtk_widget_set_halign (number, GTK_ALIGN_START);
  gtk_box_append (title, number);
  gtk_box_append (header, GTK_WIDGET (title));
  gtk_box_append (body, GTK_WIDGET (header));

  auto *description = gtk_label_new (
      _ ("photography workflow application\nand RAW developer"));
  gtk_widget_add_css_class (description, "splash-description");
  gtk_widget_set_halign (description, GTK_ALIGN_START);
  gtk_box_append (body, description);
  gtk_box_append (body, gtk_separator_new (GTK_ORIENTATION_HORIZONTAL));

  auto *message = gtk_label_new (_ ("opening image library"));
  gtk_widget_add_css_class (message, "splash-progress");
  gtk_widget_set_halign (message, GTK_ALIGN_START);
  gtk_box_append (body, message);
  gtk_window_set_child (window.get (), GTK_WIDGET (body));
  gtk_window_present (window.get ());
  return window;
}

namespace
{
// keeps the application running, which owns it
struct preparation
{
  gtk::weak<GtkApplication> app;
  std::function<void (std::string)> ready;
  work_queue worker{ 1 };
  std::optional<job<std::string>> result{};
  gtk::weak<GtkWindow> window{};
  startup_window splash;
  gtk::source first_frame{};
  gtk::wakeup finished{ [this]
                          {
                            // the next step can prepare another catalog
                            const auto self
                                = gtk::detach<preparation> (app.get ());
                            splash.reset ();
                            ready (result.value ().get ());
                          } };
  // nobody needs to see a quick one
  gtk::source patience{};

  preparation (GtkApplication *app, std::function<void (std::string)> ready,
               startup_window splash)
      : app (app), ready (std::move (ready)), splash (std::move (splash))
  {
    g_application_hold (G_APPLICATION (app));
  }
  ~preparation ()
  {
    if (window)
      gtk_window_destroy (window.get ());
    if (app)
      g_application_release (G_APPLICATION (app.get ()));
  }

  void
  start (const fs::path &catalog)
  {
    result
        = worker.submit ([catalog] (std::stop_token)
                           { return _collect (catalog); }, finished.remote ());
  }

  void
  show ()
  {
    window = open_window (app.get (), "darktable");
    gtk_window_set_default_size (window.get (), 360, 120);
    gtk_window_set_deletable (window.get (), false);
    gtk_window_set_child (window.get (),
                          gtk_label_new (_ ("preparing the catalog")));
    gtk_window_present (window.get ());
  }
};
}

void
prepare_catalog (GtkApplication *app, const fs::path &catalog,
                 std::function<void (std::string)> ready,
                 startup_window splash)
{
  auto &w = gtk::attach<preparation> (app, app, std::move (ready),
                                      std::move (splash));
  if (w.splash)
    {
      // give a fast open a frame to paint before completion can destroy it
      gtk::each_frame (GTK_WIDGET (w.splash.get ()),
                       [&w, catalog]
                         {
                           w.first_frame = gtk::idle (
                               [&w, catalog] { w.start (catalog); });
                           return false;
                         });
    }
  else
    {
      w.patience = gtk::after (400, [&w] { w.show (); });
      w.start (catalog);
    }
}

void
choose_catalog (GtkApplication *app, GtkWindow *parent,
                const settings_store &settings,
                std::function<void (fs::path)> open,
                std::function<void ()> dismissed)
{
  files::form dialog (parent, _ ("choose a catalog"));
  if (app)
    gtk_window_set_application (dialog.window, app);
  const auto answered = std::make_shared<bool> (false);
  const auto choose = [=] (const fs::path &path)
    {
      *answered = true;
      gtk_window_destroy (dialog.window);
      open (path);
    };
  auto *list = files::section (dialog.body, _ ("catalogs"));
  for (const auto &path : known_catalogs (settings))
    {
      g_autofree char *name = g_filename_display_name (path.c_str ());
      files::button (list, name, [=] { choose (path); });
    }
  const auto ask_file = [=] (file_choice kind, const char *title)
    {
      choose_files (GTK_WIDGET (dialog.window), kind, title,
                    [=] (file_reply reply)
                      {
                        if (!reply.error.empty ())
                          dialog.error (reply.error.c_str ());
                        if (reply.paths.empty ())
                          return;
                        const auto &path = reply.paths.front ();
                        if (kind == file_choice::save && fs::exists (path))
                          dialog.error (_ ("choose the name of a new file"));
                        else
                          choose (path);
                      });
    };
  files::button (dialog.buttons, _ ("open another"),
                 [=] { ask_file (file_choice::open, _ ("open a catalog")); });
  files::button (dialog.buttons, _ ("create"), [=]
                   { ask_file (file_choice::save, _ ("create a catalog")); });
  gtk::on (dialog.window, "destroy",
           [answered, dismissed = std::move (dismissed)]
             {
               if (!*answered && dismissed)
                 dismissed ();
             });
  gtk_window_present (dialog.window);
}

namespace parts
{
extern const part catalogs{
  .actions = { { "catalogs",
                 N_ ("catalogs"),
                 [] (const action_call &c)
                   {
                     choose_catalog (nullptr, c.host.window (),
                                     c.host.settings (),
                                     c.host.opened ().reopen);
                   },
                 {},
                 {},
                 action_place::menu,
                 85,
                 [] (const action_call &c)
                   { return bool (c.host.opened ().reopen); } } }
};
}

namespace
{
GtkLabel *
_paragraph (GtkBox *box, const char *text, bool centered = true)
{
  auto *label = GTK_LABEL (gtk_label_new (nullptr));
  gtk_label_set_markup (label, text);
  gtk_label_set_wrap (label, true);
  gtk_label_set_wrap_mode (label, PANGO_WRAP_WORD_CHAR);
  gtk_label_set_xalign (label, centered ? .5f : 0.f);
  gtk_label_set_justify (label,
                         centered ? GTK_JUSTIFY_CENTER : GTK_JUSTIFY_LEFT);
  gtk_box_append (box, GTK_WIDGET (label));
  return label;
}

const char *
_description (welcome_page page)
{
  switch (page)
    {
    case welcome_page::workflow:
      return _ (
          "choose the default workflow for new photographs in the darkroom\n\n"
          "<b>scene-referred (sigmoid)</b> fewer tone mapping controls\n\n"
          "<b>scene-referred (filmic)</b> more tone mapping controls\n\n"
          "<b>scene-referred (AgX)</b> full control over tone mapping\n\n"
          "<b>scene-referred (spektrafilm)</b> simulated film and print\n\n"
          "<b>display-referred (legacy)</b> older workflow (not "
          "recommended)\n\n"
          "<b>none</b> no predefined workflow");
    case welcome_page::directory:
      return _ (
          "darktable stores new film rolls here when you copy and import "
          "photographs. <b>$(PICTURES_FOLDER)</b> expands to your system's "
          "pictures folder, for example <i>~/Pictures</i>");
    case welcome_page::catalog:
      return _ (
          "darktable saves your edits automatically in the catalog. "
          "to save ratings, tags and titles next to the originals, choose "
          "<b>write XMP sidecars</b> in the export panel\n\n"
          "the catalog with your edits is");
    case welcome_page::hover:
      return _ ("in the lighttable you can apply actions such as setting "
                "ratings to the hovered image or to the selection\n\n"
                "<b>enabled</b> actions apply to the hovered image (less "
                "clicking)\n\n"
                "<b>disabled</b> actions apply to the current selection (less "
                "error prone)");
    case welcome_page::scrolling:
      return _ (
          "in the darkroom, use the mouse wheel or a touchpad scroll "
          "gesture to scroll the modules panel or to adjust the control "
          "under the pointer. adjusting controls directly is faster, "
          "but can cause accidental changes\n\n"
          "<b>enabled</b> the wheel scrolls the panel. hold <i>Ctrl+Alt</i> "
          "to adjust a control\n\n"
          "<b>disabled</b> the wheel adjusts the control under the pointer. "
          "hold <i>Ctrl+Alt</i> to scroll the panel");
    case welcome_page::theme:
      return _ ("the shade around your photograph affects how you see its "
                "colors and tones while editing. gray is recommended because "
                "it is the most neutral\n\n"
                "<b>gray</b> for accurate color work\n\n"
                "<b>dark</b> for fewer distractions around your image\n\n"
                "<b>darker</b> for dimly lit rooms");
    }
  std::unreachable ();
}

void
_directory (GtkWidget *entry)
{
  const std::string pattern = gtk_editable_get_text (GTK_EDITABLE (entry));
  choose_files (
      entry, file_choice::folder, _ ("select directory"),
      [entry] (file_reply reply)
        {
          if (!reply.error.empty ())
            ask (entry, reply.error.c_str (), {});
          if (!reply.paths.empty ())
            {
              // the import pattern consumes a backslash before a literal
              g_autoptr (GString) path
                  = g_string_new (reply.paths.front ().c_str ());
              g_string_replace (path, "\\", "\\\\", 0);
              gtk_editable_set_text (GTK_EDITABLE (entry), path->str);
            }
        },
      pattern.substr (0, pattern.find ('$')));
}

void
_question (desk &d, GtkBox *page, gtk::connections &links,
           const any_setting &field)
{
  auto *row = GTK_BOX (gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 4));
  gtk_box_append (page, GTK_WIDGET (row));
  std::visit (
      [&]<typename T> (const setting<T> *item)
        {
          auto *label = GTK_LABEL (gtk_label_new (
              item->first_run == welcome_page::theme ? _ ("darktable theme")
                                                     : _ (item->label)));
          gtk_label_set_wrap (label, true);
          gtk_label_set_xalign (label, 0);
          gtk_widget_set_hexpand (GTK_WIDGET (label), true);
          gtk_box_append (row, GTK_WIDGET (label));
          const auto value = d.settings ().get (*item);
          const auto apply = [&d, item] (T answer)
            {
              // avoid a durable write on every keystroke in the directory
              // pattern
              if constexpr (std::is_same_v<T, std::string>)
                d.settings ().set (*item, std::move (answer));
              else
                d.change_settings ([&] (settings_store &settings)
                                     { settings.set (*item, answer); });
            };
          GtkWidget *control = nullptr;
          if constexpr (std::is_same_v<T, bool>)
            {
              control = gtk_check_button_new ();
              gtk_check_button_set_active (GTK_CHECK_BUTTON (control), value);
              links.push_back (gtk::connect (
                  control, "toggled", [apply] (GtkCheckButton *check)
                    { apply (files::read (check)); }));
            }
          else if constexpr (std::is_same_v<T, int>)
            {
              auto *names = gtk_string_list_new (nullptr);
              std::vector<int> values;
              for (const auto &choice : item->choices)
                {
                  if (item->first_run == welcome_page::theme
                      && choice.value == int (palette::high_contrast)
                      && value != choice.value)
                    continue;
                  gtk_string_list_append (names, _ (choice.label));
                  values.push_back (choice.value);
                }
              control = gtk_drop_down_new (G_LIST_MODEL (names), nullptr);
              gtk_drop_down_set_selected (GTK_DROP_DOWN (control),
                                          std::ranges::find (values, value)
                                              - values.begin ());
              links.push_back (gtk::connect (
                  control, "notify::selected",
                  [apply, values = std::move (values)] (GtkDropDown *choice)
                    { apply (values[files::read (choice)]); }));
            }
          else if constexpr (std::is_same_v<T, std::string>)
            {
              control = gtk_entry_new ();
              gtk_widget_set_hexpand (GTK_WIDGET (label), false);
              gtk_widget_set_hexpand (control, true);
              gtk_editable_set_text (GTK_EDITABLE (control), value.c_str ());
              links.push_back (
                  gtk::connect (control, "changed", [apply] (GtkEntry *entry)
                                  { apply (files::read (entry)); }));
            }
          else
            broken_contract ("unsupported welcome setting");
          gtk_label_set_mnemonic_widget (label, control);
          gtk_accessible_update_property (GTK_ACCESSIBLE (control),
                                          GTK_ACCESSIBLE_PROPERTY_LABEL,
                                          gtk_label_get_text (label), -1);
          gtk_box_append (row, control);
          if constexpr (std::is_same_v<T, std::string>)
            {
              auto *browse
                  = gtk_button_new_from_icon_name ("folder-open-symbolic");
              gtk_widget_set_tooltip_text (browse, _ ("select directory"));
              links.push_back (gtk::connect (browse, "clicked", [control]
                                               { _directory (control); }));
              gtk_box_append (row, browse);
            }
        },
      field);
}

void
_pages (desk &d, GtkStack *stack, gtk::connections &links)
{
  const auto add = [stack] (int spacing)
    {
      auto *page = gtk_box_new (GTK_ORIENTATION_VERTICAL, spacing);
      gtk_widget_add_css_class (page, "welcome-page");
      gtk_widget_set_valign (page, GTK_ALIGN_CENTER);
      gtk_stack_add_child (stack, page);
      return GTK_BOX (page);
    };
  auto *intro = add (30);
  _paragraph (intro, _ ("let's set up a few options to get you started"));
  _paragraph (intro, _ ("if you are unsure, keep the defaults. you can always "
                        "change these settings later in <b>preferences</b>"));
  _paragraph (intro,
              _ ("you can close this window at any time. darktable "
                 "keeps your choices and uses the defaults for the rest"));

  std::map<welcome_page, std::vector<any_setting>> questions;
  for (const auto *part : d.opened ().parts)
    for (const auto &group : part->settings)
      for (const auto &field : group.values)
        if (const auto page = std::visit (
                [] (const auto *item) { return item->first_run; }, field))
          questions[*page].push_back (field);

  for (const auto &[topic, fields] : questions)
    {
      auto *page = add (6);
      for (const auto &field : fields)
        _question (d, page, links, field);
      _paragraph (page, _description (topic), false);
      if (topic == welcome_page::catalog)
        {
          g_autofree char *path
              = g_filename_display_name (d.opened ().catalog.c_str ());
          auto *location = _paragraph (page, "", false);
          gtk_label_set_text (location, path);
          gtk_label_set_selectable (location, true);
        }
    }

  auto *end = add (30);
  _paragraph (end, _ ("<b>you are all set!</b>"));
  _paragraph (end,
              _ ("these are the most essential options. explore the "
                 "<b>preferences</b> to see what else you can configure"));
  g_autofree char *manual = g_markup_printf_escaped (
      _ ("read the <a href=\"%s\">user manual</a> "
         "to learn more and make the most of darktable"),
      manual_url);
  _paragraph (end, manual);
  _paragraph (end, _ ("click the <b>?</b> on the top toolbar to get help "
                      "right where you need it"));
  _paragraph (end, _ ("happy editing with darktable!"));
}

void
_navigation (GtkWindow *window, GtkStack *stack, GtkBox *body,
             gtk::connections &links)
{
  auto *footer = GTK_BOX (gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 4));
  gtk_widget_add_css_class (GTK_WIDGET (footer), "welcome-footer");
  gtk_box_append (body, GTK_WIDGET (footer));
  auto *dots = GTK_LABEL (gtk_label_new (nullptr));
  gtk_label_set_xalign (dots, 0);
  gtk_widget_set_hexpand (GTK_WIDGET (dots), true);
  gtk_box_append (footer, GTK_WIDGET (dots));
  const auto button = [footer] (const char *label)
    {
      auto *control = gtk_button_new_with_mnemonic (label);
      gtk_box_append (footer, control);
      return control;
    };
  auto *prev = button (_ ("_prev"));
  auto *next = button (_ ("_next"));
  auto *close = button (_ ("_close"));
  const auto select = [=] (GtkWidget *page)
    {
      gtk_stack_set_visible_child (stack, page);
      gtk_widget_set_sensitive (prev,
                                gtk_widget_get_prev_sibling (page) != nullptr);
      gtk_widget_set_sensitive (next,
                                gtk_widget_get_next_sibling (page) != nullptr);
      std::string progress;
      int index = 0, total = 0;
      for (auto *p = gtk_widget_get_first_child (GTK_WIDGET (stack)); p;
           p = gtk_widget_get_next_sibling (p))
        {
          ++total;
          if (p == page)
            index = total;
          progress += p == page ? "\u25cf" : "\u25cb";
        }
      gtk_label_set_text (dots, progress.c_str ());
      g_autofree char *description
          = g_strdup_printf (_ ("page %d of %d"), index, total);
      gtk_accessible_update_property (GTK_ACCESSIBLE (dots),
                                      GTK_ACCESSIBLE_PROPERTY_LABEL,
                                      description, -1);
    };
  links.push_back (gtk::connect (prev, "clicked",
                                 [=]
                                   {
                                     select (gtk_widget_get_prev_sibling (
                                         gtk_stack_get_visible_child (stack)));
                                   }));
  links.push_back (gtk::connect (next, "clicked",
                                 [=]
                                   {
                                     select (gtk_widget_get_next_sibling (
                                         gtk_stack_get_visible_child (stack)));
                                   }));
  links.push_back (gtk::connect (close, "clicked",
                                 [window] { gtk_window_close (window); }));
  select (gtk_stack_get_visible_child (stack));
  gtk_window_set_focus (window, next);
}
}

static std::shared_ptr<void>
_welcome (desk &d)
{
  auto &settings = d.settings ();
  if (settings.text (show_welcome_screen.group, show_welcome_screen.key)
          .empty ()
      && settings.text ("ui", "welcomed") == "1")
    settings.override ("ui/show_welcome_screen=false");
  if (!d.opened ().startup || !settings.get (show_welcome_screen))
    return {};
  settings.set (show_welcome_screen, false);
  settings.save ();

  auto links = std::make_shared<gtk::connections> ();
  auto *window = GTK_WINDOW (g_object_new (
      GTK_TYPE_WINDOW, "accessible-role", GTK_ACCESSIBLE_ROLE_DIALOG, "title",
      _ ("welcome to darktable"), "transient-for", d.window (), "modal", true,
      "destroy-with-parent", true, nullptr));
  gtk_window_set_default_size (window, 515, 546);
  gtk_widget_add_css_class (GTK_WIDGET (window), "welcome");
  auto *body = GTK_BOX (gtk_box_new (GTK_ORIENTATION_VERTICAL, 0));
  gtk_window_set_child (window, GTK_WIDGET (body));
  auto *logo = _picture (seasonal_logo_resource (), 80);
  gtk_widget_set_halign (logo, GTK_ALIGN_CENTER);
  gtk_box_append (body, logo);
  gtk_box_append (body, gtk_label_new (_ ("welcome to darktable!")));
  gtk_box_append (body, gtk_separator_new (GTK_ORIENTATION_HORIZONTAL));
  auto *scroll = GTK_SCROLLED_WINDOW (gtk_scrolled_window_new ());
  gtk_scrolled_window_set_policy (scroll, GTK_POLICY_NEVER,
                                  GTK_POLICY_AUTOMATIC);
  gtk_widget_set_vexpand (GTK_WIDGET (scroll), true);
  auto *stack = GTK_STACK (gtk_stack_new ());
  gtk_stack_set_transition_type (stack,
                                 GTK_STACK_TRANSITION_TYPE_SLIDE_LEFT_RIGHT);
  _pages (d, stack, *links);
  gtk_scrolled_window_set_child (scroll, GTK_WIDGET (stack));
  gtk_box_append (body, GTK_WIDGET (scroll));
  gtk_box_append (body, gtk_separator_new (GTK_ORIENTATION_HORIZONTAL));
  _navigation (window, stack, body, *links);
  links->push_back (gtk::connect (window, "close-request",
                                  [&settings]
                                    {
                                      settings.save ();
                                      return false;
                                    }));
  links->push_back (gtk::connect (window, "destroy",
                                  [&active = *links] { active.clear (); }));
  gtk_window_present (window);
  return links;
}

namespace parts
{
extern const part welcome{ .start = _welcome };
}
}
