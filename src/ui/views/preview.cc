/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ui/views/preview.hpp"
#include "ui/views/darkroom.hpp"

#include "catalog/photo_groups.h"
#include "catalog/variables.hpp"
#include "ui/gui/metadata_tags.hpp"

#include <algorithm>
#include <charconv>
#include <format>
#include <limits>
#include <ranges>

namespace dt
{
namespace
{
const setting<bool> smooth{
  "lighttable", "thumbtable_fractional_scrolling",
  N_ ("enable smooth scrolling for lighttable thumbnails"), false
};
const setting<bool> scrollbars{ "lighttable/ui", "scrollbars",
                                N_ ("show scrollbars for central view"),
                                true };
const setting<std::string> sizes{ "plugins/lighttable", "thumbnail_sizes",
                                  N_ ("delimiters for size categories"),
                                  "120|400" };
const setting<std::string> player{ "plugins/lighttable", "audio_player",
                                   N_ ("executable for playing audio files"),
                                   "aplay" };
const setting<std::string> pattern{
  "plugins/lighttable", "extended_pattern",
  N_ ("pattern for the thumbnail extended overlay text"),
  "$(FILE_NAME).$(FILE_EXTENSION)$(NL)<b>$(EXIF.EXPOSURE)</b> • "
  "<b>f/$(EXIF.APERTURE)</b> • <b>$(EXIF.FOCAL.LENGTH)</b>mm • ISO "
  "<b>$(EXIF.ISO)</b> $(GPS.LOCATION.ICON) $(EXIF.FLASH.ICON) $(SIDECAR_TXT)"
};
const setting<std::string> tooltip{
  "plugins/lighttable", "thumbnail_tooltip_pattern",
  N_ ("pattern for the thumbnail tooltip (empty to disable)"),
  "<b>$(FILE_NAME).$(FILE_EXTENSION)</b>$(NL)$(EXIF.DATE.REGIONAL) "
  "$(EXIF.TIME.REGIONAL) $(GPS.LOCATION.ICON) "
  "$(EXIF.FLASH.ICON)$(NL)<b>$(EXIF.EXPOSURE)</b> • <b>f/$(EXIF.APERTURE)</b> "
  "• <b>$(EXIF.FOCAL.LENGTH)</b>mm • ISO <b>$(EXIF.ISO)</b>"
};
const setting<int> columns{
  "plugins/lighttable", "images_in_row", N_ ("images per row"), 5, 1, 25
};
const setting<int> fixed_count{ "plugins/lighttable",
                                "culling_num_images",
                                N_ ("images to display in culling layout"),
                                2,
                                1,
                                25 };
const setting<int> layout{
  "plugins/lighttable", "layout", N_ ("lighttable layout"), 1, 0, 3
};
const setting<int> base{ "plugins/lighttable",
                         "base_layout",
                         N_ ("default lighttable layout"),
                         1,
                         0,
                         1 };
struct thumbnail_patterns
{
  std::string text, tip, workspace;
  bool pretty, milliseconds, opencl;
  bool operator== (const thumbnail_patterns &) const = default;
};

struct suspended_preview
{
  board_view current, previous;
  std::set<version_id> followed;
};

struct board_state
{
  bool held = false, restore = false;
  std::optional<board_layout> resume{};
  std::optional<board_view> previous{};
  std::set<version_id> followed{};
  std::optional<thumbnail_patterns> patterns{};
  gtk::owned<GSubprocess> audio{};
  std::filesystem::path playing{};
  ~board_state ()
  {
    if (audio)
      g_subprocess_force_exit (audio.get ());
  }
};

board_state &
_state (thumb_table &table)
{
  return *gtk::attached<board_state> (table.widget ());
}

int
_category (const settings_store &s, int edge)
{
  int category = 0, previous = 0;
  for (auto token : s.get (sizes) | std::views::split ('|'))
    {
      int limit = 0;
      auto [end, ec] = std::from_chars (token.data (),
                                        token.data () + token.size (), limit);
      if (ec != std::errc{} || end != token.data () + token.size ()
          || limit <= previous)
        throw std::invalid_argument (_ ("invalid thumbnail size delimiters"));
      previous = limit;
      if (edge >= limit)
        ++category;
    }
  return category;
}

std::string
_section (desk &d, const thumb_table &table, bool strip)
{
  if (table.view ().comparing ())
    return table.view ().layout == board_layout::preview ? "culling/1"
                                                         : "culling/0";
  return std::format ("{}/{}",
                      strip                                            ? 1
                      : table.view ().layout == board_layout::zoomable ? 2
                                                                       : 0,
                      _category (d.settings (), table.edge ()));
}

thumbnail_options
_options (desk &d, const thumb_table &table, bool strip)
{
  auto &s = d.settings ();
  const auto section = _section (d, table, strip);
  const bool compare = table.view ().comparing ();
  const int category = _category (s, table.edge ());
  const bool extended = !strip && category >= 2;
  const int mode = compare ? 6 : category == 0 ? 0 : extended ? 4 : 1;
  auto get = [&] (const char *key, int initial, int lo, int hi)
    {
      return std::clamp (
          std::atoi (s.text (std::string ("plugins/lighttable/") + key,
                             section, std::to_string (initial))
                         .c_str ()),
          lo, hi);
    };
  return { overlay_mode (get ("overlays", mode, 0, 6)),
           bool (get ("tooltips", !compare && !extended, 0, 1)),
           get ("block_timeout", 3, -1, 99),
           s.get (peaking),
           s.get (smooth),
           s.get (scrollbars),
           s.get (prefer_hover) };
}

std::string
_markup (const std::string &format, const output_variables &v)
{
  auto result = expand_variables (format, v, variable_context::markup);
  if (!pango_parse_markup (result.c_str (), -1, 0, nullptr, nullptr, nullptr,
                           nullptr))
    {
      g_autofree char *plain = g_markup_escape_text (result.c_str (), -1);
      return plain;
    }
  return result;
}

void
_play (desk &d, thumb_table &table, const std::filesystem::path &path)
{
  auto &state = _state (table);
  if (state.audio)
    {
      g_subprocess_force_exit (state.audio.get ());
      state.audio.reset ();
      if (state.playing == path)
        return;
    }
  g_autoptr (GError) error = nullptr;
  state.audio.reset (g_subprocess_new (G_SUBPROCESS_FLAGS_NONE, &error,
                                       d.settings ().get (player).c_str (),
                                       path.c_str (), nullptr));
  if (!state.audio)
    throw std::runtime_error (error->message);
  state.playing = path;
  gtk::async (
      [weak = gtk::weak (table.widget ())] (GSubprocess *process,
                                            GAsyncResult *result)
        {
          g_subprocess_wait_finish (process, result, nullptr);
          if (auto *widget = weak.get ())
            {
              auto *state = gtk::attached<board_state> (widget);
              if (state && state->audio.get () == process)
                state->audio.reset ();
            }
        },
      g_subprocess_wait_async, state.audio.get (), nullptr);
}

void
_mark (desk &d, thumb_table &table, GtkWidget *box, const browse_row &row,
       std::string name, GdkModifierType mods)
{
  auto &b = d.browse ();
  auto *overlay
      = gtk::attached<thumbnail_overlay> (gtk_widget_get_last_child (box));
  if (name == "voice")
    return _play (d, table, overlay->details.voice);
  if (name == "group")
    {
      const auto mode
          = d.editor () ? browse_mode::editing : browse_mode::collection;
      if (mods & (GDK_CONTROL_MASK | GDK_SHIFT_MASK))
        {
          const auto page = b.page (0, b.size ());
          for (const auto &member : page.rows)
            if (row.group == member.group
                && !b.selection ().contains (member.id))
              b.select ({ page.generation, member.id }, selection_mode::toggle,
                        mode);
        }
      else if (!b.filter ().group_sources
               || (row.expanded && row.id != row.leader))
        d.history ().record (lead_group (d.store (), d.events (), row.id));
      else if (b.expand ({ b.generation (), row.id }, !row.expanded, mode))
        d.table ()->refresh ();
      return;
    }
  const browse_cell cell{ b.generation (), row.id };
  const auto targets = b.target (cell);
  if (name.starts_with ("rate/") && d.view () == "lighttable"
      && d.table () == &table && !table.view ().comparing ())
    b.select (cell, mods == GDK_CONTROL_MASK ? selection_mode::toggle
                    : mods == GDK_SHIFT_MASK ? selection_mode::extend
                                             : selection_mode::replace);
  const auto apply = [&d, targets] (const std::string &action)
    {
      if (auto command = d.actions ().find (action);
          command && targets.generation == d.browse ().generation ())
        command->run ({ d, targets });
    };
  if (name == "label")
    {
      std::vector<menu_action> list;
      for (int i = 0; i <= 5; ++i)
        {
          const auto label = "label/" + std::to_string (i);
          list.push_back ({ _ (d.actions ().find (label)->label.c_str ()),
                            [apply, label] { apply (label); } });
        }
      popup_menu (box, std::move (list));
    }
  else
    apply (name);
}

void
_size (desk &d, int number)
{
  auto &t = *d.table ();
  auto view = t.view ();
  if (view.layout >= board_layout::dynamic)
    return;
  view.size = std::clamp (number, 1, 25);
  d.settings ().set (view.comparing () ? fixed_count : columns, view.size);
  t.show (view);
  d.changed ();
}

void
_display (desk &d, thumb_table &t, board_layout next,
          bool unrestricted = false, bool detect = false)
{
  auto &b = d.browse ();
  const auto &s = d.settings ();
  const auto count
      = next == board_layout::preview
            ? 1
            : s.get (next >= board_layout::fixed ? fixed_count : columns);
  bool follow = false;
  bool restricted = next == board_layout::dynamic;
  if (restricted && b.selection ().empty ())
    d.report (_ ("no image selected!"));
  if (next >= board_layout::fixed && b.size ())
    {
      const auto &selection = b.selection ();
      const auto selected = b.freeze (false, false).versions;
      const auto first = selected.front ();
      const auto active = s.get (prefer_hover) && b.hovering ()
                              ? *b.hovering ()
                              : t.view ().first.value_or (first);
      b.focus ({ b.generation (), active });
      if (!restricted && selection.contains (active))
        {
          follow
              = selection.size () == 1
                || (selection.size () == std::size_t (count)
                    && *b.position (selected.back ()) - *b.position (first) + 1
                           == selected.size ());
          restricted = !unrestricted && !follow;
        }
    }
  t.show ({ .layout = next,
            .size = count,
            .restricted = restricted,
            .detect = detect,
            .follow = follow },
          detect ? d.thumbnails (true) : thumb_table::loader{});
}

void
_dismiss_preview (desk &d)
{
  auto &t = *d.table ();
  auto &state = _state (t);
  if (auto previous = std::exchange (state.previous, {}))
    {
      if (state.restore)
        d.hide_all (false);
      state.held = false;
      if (previous->follow && state.followed != d.browse ().selection ())
        previous->follow = false;
      t.show (*previous,
              t.view ().detect ? d.thumbnails () : thumb_table::loader{});
      d.changed ();
    }
}

void
_show (desk &d, board_layout next, bool unrestricted = false,
       bool hold = false, bool detect = false)
{
  auto &b = d.browse ();
  auto &t = *d.table ();
  auto &state = _state (t);
  if (std::exchange (state.resume, {}))
    gtk::detach<suspended_preview> (d.window ());
  auto &s = d.settings ();
  if (next == board_layout::preview && !b.size ())
    return;
  if (next == board_layout::preview && state.previous)
    {
      if (!state.held)
        _dismiss_preview (d);
      return;
    }
  if (state.previous)
    _dismiss_preview (d);
  const auto old = t.view ();
  if (next == board_layout::preview)
    {
      state.previous = old;
      if (old.follow)
        state.followed = b.selection ();
      state.held = hold;
      state.restore = !d.alone_shown ();
      d.hide_all (true);
    }
  else
    {
      if (next == old.layout && next >= board_layout::fixed)
        next = board_layout (s.get (base));
      if (next < board_layout::fixed)
        s.set (base, int (next));
      s.set (layout, int (next));
    }
  _display (d, t, next, unrestricted, detect);
  d.changed ();
}

void
_toggle_culling (desk &d, board_layout mode, bool unrestricted = false)
{
  auto &table = *d.table ();
  const auto old = _state (table).previous.value_or (table.view ());
  _show (d, old.comparing () ? board_layout (d.settings ().get (base)) : mode,
         unrestricted);
}

GtkWidget *
_overlay_options (desk &d)
{
  auto &t = *d.table ();
  const bool strip = d.view () != "lighttable";
  const auto options = _options (d, t, strip);
  const auto section = _section (d, t, strip);
  auto *box = GTK_BOX (gtk_box_new (GTK_ORIENTATION_VERTICAL, 3));
  const std::string title
      = t.view ().layout == board_layout::preview ? _ ("preview overlays")
        : t.view ().comparing ()
            ? _ ("culling overlays")
            : std::string (_ ("thumbnails overlays for size")) + " "
                  + std::to_string (t.edge ());
  gtk_box_append (box, gtk_label_new (title.c_str ()));
  const auto save = [&d, section] (const char *key, int value)
    {
      d.settings ().set_text (std::string ("plugins/lighttable/") + key,
                              section, std::to_string (value));
      d.changed ();
    };
  constexpr std::array labels{
    N_ ("no overlays"),
    N_ ("overlays on mouse hover"),
    N_ ("extended overlays on mouse hover"),
    N_ ("permanent overlays"),
    N_ ("permanent extended overlays"),
    N_ ("permanent overlays extended on mouse hover"),
    N_ ("overlays block on mouse hover")
  };
  auto *timeout = gtk_spin_button_new_with_range (-1, 99, 1);
  gtk_spin_button_set_value (GTK_SPIN_BUTTON (timeout), options.timeout);
  gtk_widget_set_sensitive (timeout, options.mode == overlay_mode::block);
  GtkCheckButton *first = nullptr;
  for (int i = 0; i < 7; ++i)
    {
      if (t.view ().comparing () && (i == 1 || i == 2 || i == 5))
        continue;
      auto *radio
          = GTK_CHECK_BUTTON (gtk_check_button_new_with_label (_ (labels[i])));
      if (first)
        gtk_check_button_set_group (radio, first);
      else
        first = radio;
      gtk_check_button_set_active (radio, int (options.mode) == i);
      gtk::on (radio, "toggled",
               [save, i, timeout] (GtkCheckButton *button)
                 {
                   if (gtk_check_button_get_active (button))
                     {
                       gtk_widget_set_sensitive (timeout, i == 6);
                       save ("overlays", i);
                     }
                 });
      gtk_box_append (box, GTK_WIDGET (radio));
    }
  gtk::on (timeout, "value-changed",
           [save] (GtkSpinButton *button)
             {
               save ("block_timeout",
                     gtk_spin_button_get_value_as_int (button));
             });
  gtk_widget_set_tooltip_text (timeout,
                               _ ("duration before hiding the overlay in "
                                  "seconds (-1 to keep showing)"));
  gtk_box_append (box, timeout);
  auto *tip = GTK_CHECK_BUTTON (
      gtk_check_button_new_with_label (_ ("show tooltip")));
  gtk_check_button_set_active (tip, options.tooltip);
  gtk::on (tip, "toggled", [save] (GtkCheckButton *button)
             { save ("tooltips", gtk_check_button_get_active (button)); });
  gtk_box_append (box, GTK_WIDGET (tip));
  return GTK_WIDGET (box);
}

panel_instance
_spin (desk &d)
{
  auto *spin = GTK_SPIN_BUTTON (gtk_spin_button_new_with_range (1, 25, 1));
  gtk_editable_set_width_chars (GTK_EDITABLE (spin), 2);
  gtk_widget_set_tooltip_text (GTK_WIDGET (spin), _ ("images per row"));
  auto link = std::make_shared<gtk::connection> (gtk::connect (
      spin, "value-changed",
      [&d, spin]
        {
          const int count = gtk_spin_button_get_value_as_int (spin);
          if (count != d.table ()->view ().size)
            _size (d, count);
        }));
  auto update = [&d, spin]
    {
      const auto mode = d.table ()->view ();
      gtk_widget_set_sensitive (GTK_WIDGET (spin),
                                mode.layout < board_layout::dynamic);
      gtk_spin_button_set_value (spin, mode.size);
    };
  update ();
  return { GTK_WIDGET (spin), link, update };
}

painter
_icon (board_layout mode)
{
  return [mode] (const paint_context &ctx)
    {
      auto *cr = ctx.cr;
      if (mode <= board_layout::grid)
        {
          for (int i = 0; i < 3; ++i)
            for (int j = 0; j < 2; ++j)
              if (mode == board_layout::grid || i == 1)
                cairo_rectangle (cr, i * .35, .1 + j * .45, .29, .36);
          if (mode == board_layout::zoomable)
            for (double y : { .1, .46, .55, .91 })
              {
                cairo_move_to (cr, 0, y);
                cairo_line_to (cr, .28, y);
                cairo_move_to (cr, .72, y);
                cairo_line_to (cr, 1, y);
              }
        }
      else if (mode == board_layout::preview)
        {
          cairo_rectangle (cr, 0, .12, 1, .76);
          for (int i = 0; i < 4; ++i)
            {
              cairo_move_to (cr, .1, .22);
              cairo_line_to (cr, .26, .35);
              cairo_translate (cr, 1, 0);
              cairo_rotate (cr, G_PI / 2);
            }
        }
      else
        {
          cairo_rectangle (cr, .06, .14, .42, .72);
          cairo_rectangle (cr, .52, .14, .42, .72);
          cairo_move_to (cr, .15, .33);
          cairo_line_to (cr, .39, .67);
          cairo_move_to (cr, .15, .67);
          cairo_line_to (cr, .39, .33);
          cairo_move_to (cr, .61, .33);
          cairo_line_to (cr, .73, .5);
          cairo_line_to (cr, .85, .33);
          cairo_move_to (cr, .73, .5);
          cairo_line_to (cr, .73, .67);
          if (mode == board_layout::fixed)
            for (double x : { 0., 1. })
              {
                cairo_move_to (cr, x, .36);
                cairo_line_to (cr, x == 0 ? -.11 : 1.11, .5);
                cairo_line_to (cr, x, .64);
              }
        }
      cairo_stroke (cr);
    };
}

std::vector<action_spec>
_actions ()
{
  std::vector<action_spec> list;
  const auto add = [&] (board_layout mode, const char *name, const char *label,
                        int pos, std::vector<accelerator> keys = {})
    {
      list.push_back (
          { name,
            label,
            [mode] (const action_call &c) { _show (c.host, mode); },
            { "lighttable" },
            std::move (keys),
            action_place::footer_center,
            pos,
            {},
            [mode] (desk &d)
              { return d.table () && d.table ()->view ().layout == mode; },
            _icon (mode) });
    };
  add (board_layout::grid, "layout/grid", N_ ("file manager"), 38);
  add (board_layout::zoomable, "layout/zoomable", N_ ("zoomable lighttable"),
       39);
  add (board_layout::fixed, "layout/fixed", N_ ("fixed culling layout"), 40);
  add (board_layout::dynamic, "layout/dynamic", N_ ("dynamic culling layout"),
       41);
  add (board_layout::preview, "preview", N_ ("full preview"), 42,
       { { GDK_KEY_f } });
  const auto move = [&] (const char *name, const char *label, int delta,
                         std::initializer_list<guint> keys, bool page = false)
    {
      auto &action = list.emplace_back (action_spec{
          .name = name,
          .label = label,
          .run =
              [delta, page] (const action_call &c)
            {
              auto &table = *c.host.table ();
              if (!table.step (page ? delta * table.view ().size : delta))
                {
                  if (table.view ().restricted)
                    c.host.report (delta < 0 ? _ ("you have reached the start "
                                                  "of your selection")
                                             : _ ("you have reached the end "
                                                  "of your selection"));
                  else
                    c.host.report (delta < 0 ? _ ("you have reached the start "
                                                  "of your collection")
                                             : _ ("you have reached the end "
                                                  "of your collection"));
                }
            },
          .views = { "lighttable" },
          .enabled =
              [] (const action_call &c)
            {
              const auto &table = *c.host.table ();
              auto *focus = gtk_window_get_focus (c.host.window ());
              return table.view ().comparing ()
                     && (!focus || focus == table.widget ()
                         || gtk_widget_is_ancestor (table.widget (), focus)
                         || gtk_widget_is_ancestor (focus, table.widget ()));
            } });
      for (const auto key : keys)
        {
          action.keys.push_back ({ key });
          action.keys.push_back ({ key, GDK_SHIFT_MASK });
        }
    };
  move ("culling/previous", N_ ("previous image"), -1,
        { GDK_KEY_Left, GDK_KEY_Up });
  move ("culling/next", N_ ("next image"), 1, { GDK_KEY_Right, GDK_KEY_Down });
  move ("culling/page_up", N_ ("previous page"), -1, { GDK_KEY_Page_Up },
        true);
  move ("culling/page_down", N_ ("next page"), 1, { GDK_KEY_Page_Down }, true);
  move ("culling/start", N_ ("first image"), -std::numeric_limits<int>::max (),
        { GDK_KEY_Home });
  move ("culling/end", N_ ("last image"), std::numeric_limits<int>::max (),
        { GDK_KEY_End });
  const auto key = [&] (const char *name, const char *label, guint key,
                        GdkModifierType mods, std::function<void (desk &)> run,
                        std::function<void (desk &)> release = {})
    {
      list.push_back ({ name,
                        label,
                        [run = std::move (run)] (const action_call &c)
                          { run (c.host); },
                        { "lighttable" },
                        { { key, mods } } });
      list.back ().release = std::move (release);
    };
  key (
      "layout/info", N_ ("show infos"), GDK_KEY_i, {},
      [] (desk &d) { d.table ()->show_info (true); },
      [] (desk &d) { d.table ()->show_info (false); });
  key (
      "preview/hold", N_ ("preview"), GDK_KEY_w, {}, [] (desk &d)
        { _show (d, board_layout::preview, false, true); }, release_preview);
  key (
      "preview/focus", N_ ("focus detection"), GDK_KEY_w, GDK_CONTROL_MASK,
      [] (desk &d) { _show (d, board_layout::preview, false, true, true); },
      release_preview);
  key ("preview/unrestricted", N_ ("preview without restriction"), GDK_KEY_f,
       GDK_SHIFT_MASK,
       [] (desk &d) { _show (d, board_layout::preview, true); });
  key ("culling", N_ ("toggle culling mode"), GDK_KEY_x, {},
       [] (desk &d) { _toggle_culling (d, board_layout::fixed); });
  key ("culling/dynamic", N_ ("toggle culling dynamic mode"), GDK_KEY_x,
       GDK_CONTROL_MASK,
       [] (desk &d) { _toggle_culling (d, board_layout::dynamic); });
  key ("culling/unrestricted", N_ ("culling without restriction"), GDK_KEY_x,
       GDK_SHIFT_MASK,
       [] (desk &d) { _toggle_culling (d, board_layout::fixed, true); });
  key ("culling/restrict", N_ ("toggle culling restricted"), GDK_KEY_r,
       GDK_CONTROL_MASK, [] (desk &d) { d.table ()->toggle_restriction (); });
  key ("culling/zoom", N_ ("toggle culling zoom mode"), GDK_KEY_less, {},
       [] (desk &d)
         {
           const auto mode = d.table ()->view ().layout;
           if (mode == board_layout::fixed)
             _show (d, board_layout::dynamic);
           else if (mode == board_layout::dynamic)
             _show (d, board_layout::fixed);
         });
  key ("layout/exit", N_ ("exit current layout"), GDK_KEY_Escape, {},
       [] (desk &d)
         {
           if (d.table ()->view ().layout == board_layout::preview)
             _dismiss_preview (d);
           else
             _show (d, board_layout (d.settings ().get (base)));
         });
  key ("layout/zoom_in", N_ ("zoom in"), GDK_KEY_plus, GDK_CONTROL_MASK,
       [] (desk &d) { _size (d, d.table ()->view ().size - 1); });
  key ("layout/zoom_out", N_ ("zoom out"), GDK_KEY_minus, GDK_CONTROL_MASK,
       [] (desk &d) { _size (d, d.table ()->view ().size + 1); });
  key ("layout/zoom_min", N_ ("zoom min"), GDK_KEY_minus, GDK_ALT_MASK,
       [] (desk &d) { _size (d, 25); });
  key ("layout/zoom_max", N_ ("zoom max"), GDK_KEY_plus, GDK_ALT_MASK,
       [] (desk &d) { _size (d, 1); });
  list.push_back (
      { "overlays",
        N_ ("thumbnail overlays options"),
        [] (const action_call &c) { c.host.show_options ("overlays"); },
        { "lighttable", "darkroom" },
        {},
        action_place::toolbar_end,
        32,
        {},
        {},
        [] (const paint_context &ctx) { paint_star (ctx.cr, false); },
        _overlay_options });
  list.push_back (
      { "focus_peaking",
        N_ ("toggle focus peaking"),
        [] (const action_call &c)
          {
            auto &s = c.host.settings ();
            s.set (peaking, !s.get (peaking));
            if (auto *room = c.host.editor ())
              room->set_peaking (s.get (peaking));
            c.host.changed ();
          },
        { "lighttable", "darkroom" },
        { { GDK_KEY_f, GdkModifierType (GDK_CONTROL_MASK | GDK_SHIFT_MASK) } },
        action_place::footer_end,
        43,
        {},
        [] (desk &d) { return d.settings ().get (peaking); },
        [] (const paint_context &ctx)
          {
            auto *cr = ctx.cr;
            for (int i = 0; i < 4; ++i)
              {
                cairo_move_to (cr, 0, .25);
                cairo_line_to (cr, 0, 0);
                cairo_line_to (cr, .25, 0);
                cairo_translate (cr, 1, 0);
                cairo_rotate (cr, G_PI / 2);
              }
            cairo_new_sub_path (cr);
            cairo_arc (cr, .5, .5, .24, 0, 2 * G_PI);
            cairo_stroke (cr);
          } });
  return list;
}
}

void
leave_preview (desk &d)
{
  auto &table = *d.table ();
  auto &state = _state (table);
  if (!state.previous)
    return;
  if (!state.held)
    gtk::attach<suspended_preview> (d.window (), table.view (),
                                    *state.previous,
                                    std::move (state.followed));
  if (state.restore)
    d.hide_all (false);
}

void
release_preview (desk &d)
{
  if (d.view () == "lighttable" && d.table () && _state (*d.table ()).held)
    _dismiss_preview (d);
}

void
bind_board (desk &d, thumb_table &table, bool strip)
{
  auto &state = gtk::attach<board_state> (table.widget ());
  if (!strip)
    {
      const auto mode = board_layout (d.settings ().get (layout));
      if (mode >= board_layout::fixed
          || gtk::attached<suspended_preview> (d.window ()))
        {
          // the desk restores the saved selection after mounting the view
          state.resume = mode;
          return;
        }
      _display (d, table, mode);
    }
  update_board (d, table, strip);
}

void
update_board (desk &d, thumb_table &table, bool strip)
{
  auto &state = _state (table);
  if (const auto resume = std::exchange (state.resume, {}))
    {
      auto saved = gtk::detach<suspended_preview> (d.window ());
      auto &b = d.browse ();
      if (saved && saved->current.first && b.position (*saved->current.first)
          && (!saved->current.restricted
              || b.selection ().contains (*saved->current.first)))
        {
          state.previous = saved->previous;
          state.followed = std::move (saved->followed);
          state.restore = !d.alone_shown ();
          d.hide_all (true);
          if (b.selection ().size () != 1
              || !b.selection ().contains (*b.anchor ()))
            saved->current.follow = false;
          b.focus ({ b.generation (), *saved->current.first });
          table.show (saved->current);
        }
      else
        _display (d, table, *resume);
    }
  const auto &settings = d.settings ();
  const thumbnail_patterns patterns{ settings.get (pattern),
                                     settings.get (tooltip),
                                     settings.text ("workspace", "label"),
                                     settings.get (labels::pretty_location),
                                     settings.get (labels::show_milliseconds),
                                     settings.text ("processing", "device")
                                         == std::to_string (
                                             int (backend::opencl)) };
  if (patterns != state.patterns)
    {
      state.patterns = patterns;
      table.bind (
          { [&d, &table] (GtkWidget *box, const browse_row &row,
                          std::string mark, GdkModifierType mods)
              { _mark (d, table, box, row, std::move (mark), mods); },
            [path = d.opened ().catalog, patterns] (const browse_row &row)
              {
                auto db = catalog_store::read_only (path);
                auto v = capture_variables (db, row.id,
                                            { .local_categories = true });
                v.pretty_location = patterns.pretty;
                v.milliseconds = patterns.milliseconds;
                v.opencl = patterns.opencl;
                v.workspace = patterns.workspace;
                const auto mono = v.metadata.find ("monochrome");
                return thumbnail_details{
                  .text = _markup (patterns.text, v),
                  .tooltip = _markup (patterns.tip, v),
                  .voice = voice_note (row.path),
                  .monochrome
                  = mono != v.metadata.end () && mono->second == "1",
                  .local_copy
                  = std::ranges::any_of (source_locations (db, row.source),
                                         &source_location::offline)
                };
              },
            [&d] (int delta)
              { _size (d, d.table ()->view ().size + delta); } });
    }
  table.configure (_options (d, table, strip));
}

namespace parts
{
extern const part culling{ .panels = { { .name = "thumbnail_size",
                                         .label = N_ ("thumbnail size"),
                                         .views = { "lighttable" },
                                         .side = panel_side::bottom_toolbar,
                                         .position = 42,
                                         .build = _spin,
                                         .heading = false } },
                           .actions = _actions (),
                           .settings
                           = { { "thumbnails",
                                 N_ ("thumbnails"),
                                 { &smooth, &sizes, &pattern, &tooltip,
                                   &scrollbars, &center_strip, &player },
                                 [] (desk &d)
                                   {
                                     _category (d.settings (), 0);
                                     if (d.table ())
                                       d.changed ();
                                   } } } };
}
}
