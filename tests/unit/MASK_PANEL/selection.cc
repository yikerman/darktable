/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "catalog/catalog_facts.h"
#include "ops/exposure/settings.h"
#include "tests/unit/support/edits.h"
#include "tests/unit/support/gtk_x11.h"
#include "tests/unit/support/profile.h"
#include "tests/unit/support/render.h"
#include "ui/gui/desktop/transfer.h"
#include "ui/masks/editor.hpp"
#include <source_location>

using namespace dt;
namespace
{
void
_check (bool ok, std::source_location at = std::source_location::current ())
{
  if (!ok)
    g_error ("failed at %u", at.line ());
}

void
_wait (auto ready, std::source_location at = std::source_location::current ())
{
  const auto end = g_get_monotonic_time () + 5 * G_TIME_SPAN_SECOND;
  while (!ready () && g_get_monotonic_time () < end)
    {
      while (g_main_context_iteration (nullptr, false))
        {
        }
      g_usleep (1000);
    }
  _check (ready (), at);
}

GtkWidget *
_find (GtkWidget *widget, std::string_view text)
{
  if (text == gtk_widget_get_name (widget))
    return widget;
  if (GTK_IS_BUTTON (widget))
    {
      auto *label = gtk_button_get_label (GTK_BUTTON (widget));
      auto *tip = gtk_widget_get_tooltip_text (widget);
      if ((label && text == label) || (tip && text == tip))
        return widget;
    }
  for (auto *w = gtk_widget_get_first_child (widget); w;
       w = gtk_widget_get_next_sibling (w))
    if (auto *found = _find (w, text))
      return found;
  return nullptr;
}

GtkWidget *
_dialog (GtkWindow *window)
{
  auto *windows = gtk_window_get_toplevels ();
  for (guint i = 0; i < g_list_model_get_n_items (windows); ++i)
    {
      auto *w = GTK_WINDOW (g_list_model_get_item (windows, i));
      const auto match = gtk_window_get_transient_for (w) == window
                         && gtk_widget_get_mapped (GTK_WIDGET (w));
      g_object_unref (w);
      if (match)
        return GTK_WIDGET (w);
    }
  return nullptr;
}

GtkWidget *
_popover (GtkWidget *anchor)
{
  for (auto *w = gtk_widget_get_first_child (anchor); w;
       w = gtk_widget_get_next_sibling (w))
    if (GTK_IS_POPOVER (w) && gtk_widget_get_mapped (w))
      return w;
  return nullptr;
}

void
_press (GtkWidget *window, GtkWidget *button, const char *action)
{
  graphene_rect_t bounds;
  _check (gtk_widget_compute_bounds (button, window, &bounds));
  const auto scale = gtk_widget_get_scale_factor (window);
  const auto cmd = std::format (
      "xdotool search --onlyvisible --name ^mask-selection$ mousemove "
      "--window %1 {} {} {}",
      int (scale * (bounds.origin.x + bounds.size.width * .5)),
      int (scale * (bounds.origin.y + bounds.size.height * .5)), action);
  int status;
  _check (g_spawn_command_line_sync (cmd.c_str (), nullptr, nullptr, &status,
                                     nullptr)
          && !status);
}

void
_drop (GtkWidget *from, GtkWidget *to)
{
  g_autoptr (GListModel) controllers = gtk_widget_observe_controllers (from);
  for (guint i = 0; i < g_list_model_get_n_items (controllers); ++i)
    {
      g_autoptr (GObject) c
          = G_OBJECT (g_list_model_get_item (controllers, i));
      if (!GTK_IS_DRAG_SOURCE (c))
        continue;
      g_autoptr (GdkContentProvider) data = nullptr;
      g_signal_emit_by_name (c, "prepare", 2., 2., &data);
      _check (data
              && gdk_clipboard_set_content (gtk_widget_get_clipboard (from),
                                            data));
      _check (paste_transfer (to));
      return;
    }
  _check (false);
}
}

int
main (int argc, char **argv)
{
  cases::profile profile;
  gtk_init ();
  const std::string_view scenario = argc > 1 ? argv[1] : "drop";
  if (scenario == "activate" || scenario == "layout" || scenario == "sources")
    g_log_set_writer_func (cases::popup_log, nullptr, nullptr);
  catalog_store store (profile.database);
  edit_events events;
  work_queue workers{ 1 };
  constexpr instance_id first{ 1 }, second{ 2 };
  constexpr mask_id group{ 1 }, a{ 2 }, b{ 3 }, c{ 4 };
  edit initial{};
  initial.stack = { { first, exposure_settings{}, true, group },
                    { second, exposure_settings{} } };
  initial.masks
      = { { group,
            { first, mask_group{ { a, DT_MASKS_COMBINE_MAXIMUM },
                                 { c, DT_MASKS_COMBINE_MAXIMUM } } } },
          { a, { first, ellipse{ { .3f, .3f }, .1f, .1f } } },
          { c, { first, .5f } } };
  initial.masks.at (a).name = "A";
  initial.masks.at (c).name = "C";
  auto image = std::make_shared<bound_image> (
      document_data{ {}, cases::valid (initial), {} }, events,
      exposure_facts{});
  auto &session = image->document.editor;
  const auto send = [&] (edit_command command)
    { return image->actions.send (session.id (), std::move (command)); };
  auto all = initial;
  auto &rows = std::get<mask_group> (all.masks.at (group).value).members;
  rows.insert (rows.begin () + 1, { b, DT_MASKS_COMBINE_MAXIMUM });
  all.masks.emplace (b, mask{ first, .3f });
  all.masks.at (b).name = "B";
  _check (send (set_masks{ first, group, all.masks })
          == action_result::changed);
  if (scenario == "lockedoff")
    {
      all.stack.front ().mask_locked = true;
      all.stack.front ().blend_enabled = false;
      _check (session.apply (cases::valid (all)) == edit_result::changed);
    }
  auto view = std::make_shared<render_view> (session.id (), view_id{ 1 });
  auto original = std::make_shared<decoded_image> (cases::rgb_original (
      initial.source,
      image_buffer::allocate ({ 0, 0, 10, 10 },
                              { color_model::rgb, channel_role::alpha })));
  auto *window = GTK_WINDOW (gtk_window_new ());
  gtk_window_set_title (window, "mask-selection");
  auto *panel = GTK_BOX (gtk_box_new (GTK_ORIENTATION_VERTICAL, 0));
  gtk_window_set_child (window, GTK_WIDGET (panel));
  auto *canvas = image_canvas ("image", view, original);
  gtk_box_append (panel, canvas);
  auto *page = GTK_BOX (gtk_box_new (GTK_ORIENTATION_VERTICAL, 0));
  gtk_box_append (panel, GTK_WIDGET (page));
  auto *other = GTK_BOX (gtk_box_new (GTK_ORIENTATION_VERTICAL, 0));
  {
    mask_editor editor (canvas, image, events, store, workers, original, view,
                        std::make_shared<render_dispatch> (), [] {});
    editor.attach (panel, panel, first);
    gtk_box_append (panel, GTK_WIDGET (other));
    editor.attach (other, other, second);
    editor.place (page);
    gtk_window_present (window);
    const auto settle = [&]
      {
        while (g_main_context_iteration (nullptr, false))
          {
          }
        gtk_test_widget_wait_for_draw (GTK_WIDGET (window));
      };
    const auto button = [&] (std::string_view text)
      {
        auto *w = _find (GTK_WIDGET (panel), text);
        _check (w);
        return w;
      };
    const auto click = [&] (std::string_view text)
      {
        g_signal_emit_by_name (button (text), "clicked");
        settle ();
      };
    _wait (
        [&]
          {
            return gtk_widget_get_mapped (GTK_WIDGET (page))
                   && _find (GTK_WIDGET (page), "B");
          });
    settle ();
    const auto current = session.current ();
    auto members = [&]
      {
        return std::get<mask_group> (
                   session.current ()->masks.at (group).value)
            .members;
      };
    auto remove = [&] { _check (editor.key (GDK_KEY_Delete, {})); };
    if (scenario == "lockedoff")
      {
        _check (gtk_widget_is_sensitive (button ("lock mask")));
        _check (!gtk_widget_is_sensitive (button ("show mask")));
        click ("lock mask");
        _check (!session.current ()->stack.front ().mask_locked
                && !session.current ()->stack.front ().blend_enabled);
        _check (!gtk_widget_is_sensitive (button ("lock mask")));
      }
    else if (scenario == "sources")
      {
        constexpr mask_id loose{ 5 }, later{ 6 };
        mask form{ .producer = first,
                   .value = ellipse{ { .6f, .4f }, .15f, .1f },
                   .name = "unlinked" };
        _check (send (set_masks{ first, group, { { loose, form } } })
                == action_result::changed);
        form.producer = second;
        form.name = "later";
        _check (send (set_masks{ second, {}, { { later, form } } })
                == action_result::changed);
        settle ();
        for (bool copy : { false, true })
          {
            const auto before = session.current ();
            click ("import mask");
            auto *popup = _popover (button ("import mask"));
            _check (popup);
            auto *model
                = gtk_popover_menu_get_menu_model (GTK_POPOVER_MENU (popup));
            std::optional<unsigned> choice;
            for (int i = 0; i < g_menu_model_get_n_items (model); ++i)
              {
                g_autofree char *label = nullptr;
                _check (g_menu_model_get_item_attribute (
                    model, i, G_MENU_ATTRIBUTE_LABEL, "s", &label));
                const std::string_view name (label);
                _check (!name.contains ("later"));
                if (name.starts_with (copy ? "copy unlinked ("
                                           : "link unlinked ("))
                  {
                    _check (!choice);
                    choice = i;
                  }
              }
            _check (choice.has_value ());
            _check (gtk_widget_activate_action (popup, "prompt.activate", "u",
                                                *choice));
            settle ();
            const auto child = members ().back ().child;
            _check ((child != loose) == copy
                    && session.current ()->masks.at (child)
                           == before->masks.at (loose));
            _check (send (undo{}) == action_result::changed
                    && session.current () == before);
            settle ();
          }
      }
    else if (scenario == "layout")
      {
        save_setting (store, "mask layouts", "sample",
                      masks::encode_layout (
                          { { -1, DT_MASKS_COMBINE_PRODUCT, 1, "" } }));
        const auto choose = [&] (const char *name)
          {
            click ("mask layouts");
            auto *anchor = button ("mask layouts");
            _wait ([&] { return _popover (anchor); });
            for (const auto *id : { "preset-drawn", "preset-parametric",
                                    "preset-drawn_parametric",
                                    "preset-mask_intersect_subtract" })
              _check (_find (_popover (anchor), id));
            auto *command = _find (_popover (anchor), name);
            _check (command);
            g_signal_emit_by_name (command, "clicked");
            settle ();
            _check (_dialog (window));
          };
        choose ("replace-user:sample");
        _check (send (set_enabled{ first, false }) == action_result::changed);
        auto changed = session.current ();
        if (auto *d = _dialog (window))
          gtk_widget_activate_action (d, "prompt.activate", "u", 0);
        settle ();
        _check (session.current () == changed);
        choose ("reset-layout");
        g_signal_emit_by_name (
            _find (GTK_WIDGET (other), "blending and masks"), "clicked");
        if (auto *d = _dialog (window))
          gtk_widget_activate_action (d, "prompt.activate", "u", 0);
        settle ();
        _check (session.current () == changed);
      }
    else if (scenario == "reset")
      {
        remove ();
        _check (session.current () == current && _dialog (window));
        _check (gtk_widget_activate_action (_dialog (window),
                                            "prompt.activate", "u", 1));
        settle ();
        _check (session.current () == current);
        click ("delete selection");
        _check (_dialog (window) && session.current () == current);
        _check (gtk_widget_activate_action (_dialog (window),
                                            "prompt.activate", "u", 0));
        settle ();
        _check (session.current () != current
                && session.revisions ().size () == 3 && members ().empty ());
        remove ();
        _check (!_dialog (window) && session.revisions ().size () == 3);
        _check (send (undo{}) == action_result::changed
                && session.current () == current);
        settle ();
        remove ();
        _check (_dialog (window));
        _check (send (set_enabled{ first, false }) == action_result::changed);
        auto changed = session.current ();
        if (auto *dialog = _dialog (window))
          gtk_widget_activate_action (dialog, "prompt.activate", "u", 0);
        settle ();
        _check (session.current () == changed);
      }
    else if (scenario == "activate")
      {
        click ("enable mask");
        _check (!session.current ()->stack.front ().blend_enabled);
        _check (gtk_widget_is_sensitive (button ("edit shapes")));
        _check (!gtk_widget_is_sensitive (button ("lock mask")));
        _check (send (set_mask_lock{ first, true })
                == action_result::rejected);
        click ("edit shapes");
        _check (session.current ()->stack.front ().blend_enabled);
        click ("enable mask");
        _check (send (set_enabled{ first, false }) == action_result::changed);
        settle ();
        click ("show mask");
        _check (session.current ()->stack.front ().blend_enabled
                && session.current ()->stack.front ().enabled);
        click ("lock mask");
        _check (session.current ()->stack.front ().mask_locked
                && gtk_widget_is_sensitive (button ("enable mask")));
        const auto locked = session.current ();
        click ("enable mask");
        _check (session.current () == locked);
        auto *toggle = button ("enable mask");
        _press (GTK_WIDGET (window), toggle, "click 3");
        _wait ([&] { return _popover (toggle); });
        _check (session.current () == locked);
        cancel_dialog (toggle);
        _check (send (set_mask_lock{ first, false })
                == action_result::changed);
        _check (send (set_masks{ first, {} }) == action_result::changed);
        _check (send (set_blend{ first, .5f, DEVELOP_BLEND_NORMAL2 })
                == action_result::changed);
        settle ();
        _check (!gtk_widget_is_sensitive (button ("edit shapes")));
        const auto flat = session.current ();
        click ("show mask");
        _check (session.current () == flat
                && (gtk_widget_get_state_flags (button ("show mask"))
                    & GTK_STATE_FLAG_CHECKED));
        render_options options{};
        adjust_view (canvas, options);
        _check (!options.plane && !options.show_mask);
        click ("show mask");
        _check (send (set_blend{ first, 1, DEVELOP_BLEND_NORMAL2 })
                == action_result::changed);
        settle ();
        _check (!gtk_widget_is_sensitive (button ("lock mask")));
        click ("show mask");
        const auto created = session.current ()->stack.front ().coverage;
        _check (created
                && std::get<mask_group> (
                       session.current ()->masks.at (*created).value)
                       .members.empty ());
        _check (members ().size () == 3);
        render_options active{};
        adjust_view (canvas, active);
        _check (active.show_mask
                && active.plane
                       == session.current ()->stack.front ().coverage);
      }
    else
      {
        click ("A");
        _press (GTK_WIDGET (window), button ("B"),
                "keydown Shift_L click 1 keyup Shift_L");
        _wait ([&] { return !_find (GTK_WIDGET (page), "move up"); });
        settle ();
        if (scenario == "undo")
          {
            _check (send (undo{}) == action_result::changed);
            const auto prior = session.current ();
            remove ();
            _check (session.current () == prior);
            settle ();
            _check (_find (GTK_WIDGET (page), "move up"));
            remove ();
            _check (members ().size () == 1 && members ()[0].child == c);
          }
        else
          {
            bool wrap = scenario == "wrap";
            _drop (button (wrap ? "C" : "A"), button (wrap ? "A" : "C"));
            _wait ([&] { return session.current () != current; });
            settle ();
            if (wrap)
              {
                click ("wrap in group");
                _check (members ().size () == 3 && members ()[1].child == a
                        && members ()[2].child == b);
                const auto &inner = std::get<mask_group> (
                    session.current ()->masks.at (members ()[0].child).value);
                _check (inner.members.size () == 1
                        && inner.members[0].child == c);
              }
            else
              {
                remove ();
                _check (members ().size () == 2 && members ()[0].child == b
                        && members ()[1].child == c);
              }
          }
      }
  }
  gtk_window_destroy (window);
}
