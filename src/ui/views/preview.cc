/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ui/views/preview.hpp"

#include "catalog/photo_groups.h"

#include <algorithm>
#include <charconv>
#include <format>
#include <fstream>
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
const setting<bool> peaking{ "lighttable", "focus_peaking",
                             N_ ("toggle focus peaking"), false };

struct board_state
{
  bool held = false, restore = false, follow = false, followed = false;
  std::optional<board_view> previous{};
  std::optional<version_id> anchor{};
  std::set<version_id> selection{};
  std::optional<std::string> pattern{}, tooltip{};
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
_expand (const std::string &format, const browse_row &row,
         const metadata_fields &fields)
{
  const auto fact = [&] (const char *key)
    {
      auto it = fields.find (key);
      return it == fields.end () ? std::string{} : it->second;
    };
  const auto number = [&] (const char *key)
    { return fact_number (fact (key)).value_or (0); };
  const auto date = fact ("capture_time");
  const auto value = [&] (std::string_view token) -> std::string
    {
      if (token == "FILE_NAME")
        return row.path.stem ();
      if (token == "FILE_EXTENSION")
        return row.path.has_extension ()
                   ? row.path.extension ().string ().substr (1)
                   : "";
      if (token == "FILE_FOLDER")
        return row.path.parent_path ();
      if (token == "NL")
        return "\n";
      if (token == "EXIF.EXPOSURE")
        {
          const double t = number ("exposure");
          return !t       ? "1/inf"
                 : t >= 1 ? std::format ("{:.1f}", t)
                          : std::format ("1/{:.0f}", 1. / t);
        }
      if (token == "EXIF.APERTURE")
        return std::format ("{:.1f}", number ("aperture"));
      if (token == "EXIF.FOCAL.LENGTH")
        return std::format ("{:.1f}", number ("focal_length"));
      if (token == "EXIF.ISO")
        return std::format ("{:.0f}", number ("iso"));
      if (token == "EXIF.DATE.REGIONAL")
        return date.substr (0, 10);
      if (token == "EXIF.TIME.REGIONAL")
        return date.size () >= 19 ? date.substr (11, 8) : "";
      if (token == "GPS.LOCATION.ICON")
        return fact ("gps").empty () ? "" : "⌖";
      if (token == "EXIF.FLASH.ICON")
        return fact ("flash").empty () ? "" : "⚡";
      if (token == "SIDECAR_TXT")
        {
          auto file = row.path;
          std::error_code error;
          if (std::filesystem::is_regular_file (
                  file.replace_extension (".txt"), error))
            {
              std::ifstream text (file);
              std::string line;
              std::getline (text, line);
              return line;
            }
        }
      if (token == "RATING")
        return std::to_string (row.rating);
      if (token == "IMAGE.ID")
        return std::to_string (row.id.value);
      if (token == "EXIF.MODEL")
        return fact ("model");
      if (token == "EXIF.MAKER")
        return fact ("make");
      if (token == "EXIF.LENS")
        return fact ("lens");
      return {};
    };
  std::string result;
  std::size_t start = 0;
  while (start < format.size ())
    {
      const auto pos = format.find ("$(", start);
      result += format.substr (start, pos - start);
      if (pos == format.npos)
        break;
      const auto end = format.find (')', pos + 2);
      if (end == format.npos)
        {
          result += format.substr (pos);
          break;
        }
      auto raw
          = value (std::string_view (format).substr (pos + 2, end - pos - 2));
      g_autofree char *valid = g_utf8_make_valid (raw.c_str (), -1);
      g_autofree char *escaped = g_markup_escape_text (valid, -1);
      result += escaped;
      start = end + 1;
    }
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
_show (desk &d, board_layout next, bool unrestricted = false,
       bool hold = false, bool detect = false)
{
  auto &b = d.browse ();
  auto &t = *d.table ();
  auto &state = _state (t);
  auto &s = d.settings ();
  const auto old = t.view ();
  if (next == board_layout::dynamic && b.selection ().empty ()
      && old.layout != next)
    return d.report (_ ("no image selected!"));
  if (next == board_layout::preview && !b.size ())
    return;
  if (next == board_layout::preview && state.previous)
    {
      if (!state.held)
        leave_preview (d);
      return;
    }
  if (state.previous)
    leave_preview (d);
  if (next == board_layout::preview)
    {
      state.previous = old;
      state.followed = state.follow;
      state.held = hold;
      state.restore = !d.alone_shown ();
      if (s.get (prefer_hover) && b.hovering ())
        b.focus ({ b.generation (), *b.hovering () });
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
  const auto count
      = next == board_layout::preview
            ? 1
            : s.get (next >= board_layout::fixed ? fixed_count : columns);
  state.follow = false;
  bool restricted = next == board_layout::dynamic;
  if (next >= board_layout::fixed && b.size ())
    {
      const auto &selection = b.selection ();
      const auto selected = b.freeze (false, false).versions;
      const auto first = selected.front ();
      const auto active = s.get (prefer_hover) && b.hovering () && !restricted
                              ? *b.hovering ()
                              : first;
      b.focus ({ b.generation (), active });
      if (!restricted && selection.contains (active))
        {
          // common selection follows a continuous comparison window. Other
          // selections define the set through which the window can move
          state.follow
              = selection.size () == 1
                || (selection.size () == std::size_t (count)
                    && *b.position (selected.back ()) - *b.position (first) + 1
                           == selected.size ());
          restricted = !unrestricted && !state.follow;
        }
      state.selection = selection;
    }
  t.show ({ next, count, restricted, detect },
          detect ? d.thumbnails (true) : thumb_table::loader{});
  d.changed ();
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
  add (board_layout::fixed, "culling", N_ ("culling"), 40, { { GDK_KEY_x } });
  add (board_layout::dynamic, "culling/dynamic", N_ ("dynamic culling"), 41,
       { { GDK_KEY_x, GDK_CONTROL_MASK } });
  add (board_layout::preview, "preview", N_ ("full preview"), 42,
       { { GDK_KEY_f } });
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
  key ("culling/unrestricted", N_ ("culling without restriction"), GDK_KEY_x,
       GDK_SHIFT_MASK, [] (desk &d) { _show (d, board_layout::fixed, true); });
  key ("culling/restrict", N_ ("toggle culling restricted"), GDK_KEY_r,
       GDK_CONTROL_MASK,
       [] (desk &d)
         {
           auto view = d.table ()->view ();
           if (view.comparing ())
             {
               view.restricted = !view.restricted;
               d.table ()->show (view);
             }
         });
  key ("culling/zoom", N_ ("toggle culling zoom mode"), GDK_KEY_less, {},
       [] (desk &d)
         {
           if (d.table ()->view ().comparing ())
             d.table ()->zoom (0);
         });
  key ("layout/exit", N_ ("exit current layout"), GDK_KEY_Escape, {},
       [] (desk &d)
         {
           if (d.table ()->view ().layout == board_layout::preview)
             leave_preview (d);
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
  auto &t = *d.table ();
  auto &state = _state (t);
  if (const auto previous = std::exchange (state.previous, {}))
    {
      if (state.restore)
        d.hide_all (false);
      state.held = false;
      state.follow = state.followed;
      t.show (*previous,
              t.view ().detect ? d.thumbnails () : thumb_table::loader{});
      d.changed ();
    }
}
void
release_preview (desk &d)
{
  if (d.view () == "lighttable" && d.table () && _state (*d.table ()).held)
    leave_preview (d);
}

void
bind_board (desk &d, thumb_table &table, bool strip)
{
  gtk::attach<board_state> (table.widget ());
  if (!strip)
    {
      auto &s = d.settings ();
      const auto mode = board_layout (s.get (layout));
      table.show (
          { mode, s.get (mode >= board_layout::fixed ? fixed_count : columns),
            mode == board_layout::dynamic });
    }
  update_board (d, table, strip);
}

void
update_board (desk &d, thumb_table &table, bool strip)
{
  auto &state = _state (table);
  const auto text = d.settings ().get (pattern),
             tip = d.settings ().get (tooltip);
  if (text != state.pattern || tip != state.tooltip)
    {
      state.pattern = text;
      state.tooltip = tip;
      table.bind (
          { [&d, &table] (GtkWidget *box, const browse_row &row,
                          std::string mark, GdkModifierType mods)
              { _mark (d, table, box, row, std::move (mark), mods); },
            [path = d.opened ().catalog, text, tip] (const browse_row &row)
              {
                auto db = catalog_store::read_only (path);
                const auto facts = effective_metadata (db, row.id);
                const auto mono = facts.find ("monochrome");
                return thumbnail_details{
                  .text = _expand (text, row, facts),
                  .tooltip = _expand (tip, row, facts),
                  .voice = voice_note (row.path),
                  .monochrome = mono != facts.end () && mono->second == "1",
                  .local_copy
                  = std::ranges::any_of (source_locations (db, row.source),
                                         &source_location::offline)
                };
              },
            [&d] (int delta)
              { _size (d, d.table ()->view ().size + delta); } });
    }
  table.configure (_options (d, table, strip));
  auto &b = d.browse ();
  if (!strip && table.view ().comparing ())
    {
      if (state.selection != b.selection ())
        state.follow = false;
      if (state.anchor != b.anchor () || state.selection != b.selection ())
        table.refresh ();
      if (state.follow && !table.rows ().empty ())
        {
          auto rows = table.rows ();
          if (rows.size () != b.selection ().size ()
              || !std::ranges::all_of (
                  rows, [&] (const browse_row &r)
                    { return b.selection ().contains (r.id); }))
            {
              const auto head
                  = browse_cell{ b.generation (), rows.front ().id };
              b.select (head);
              if (rows.size () > 1)
                {
                  b.select ({ b.generation (), rows.back ().id },
                            selection_mode::extend);
                  b.focus (head);
                }
            }
        }
      state.anchor = b.anchor ();
      state.selection = b.selection ();
    }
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
