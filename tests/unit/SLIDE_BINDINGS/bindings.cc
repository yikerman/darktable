/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "tests/unit/DESK/steps.h"
#include "tests/unit/support/gtk_x11.h"
#include "tests/unit/support/profile.h"
#include "ui/gui/shortcuts.hpp"
#include "ui/libs/file_jobs.hpp"

#include <array>
#include <fstream>
#include <set>

using namespace dt;
using namespace dt::cases;
using inputs::kind;

namespace
{
// 568e41788a src/views/slideshow.c:748-778
constexpr inputs::control secondary{ kind::button, GDK_BUTTON_SECONDARY };
constexpr std::array reference_keys{
  std::pair{ GDK_KEY_space, "start and stop" },
  std::pair{ GDK_KEY_Escape, "exit slideshow" },
  std::pair{ GDK_KEY_Up, "slow down" },
  std::pair{ GDK_KEY_plus, "slow down" },
  std::pair{ GDK_KEY_KP_Add, "slow down" },
  std::pair{ GDK_KEY_Down, "speed up" },
  std::pair{ GDK_KEY_minus, "speed up" },
  std::pair{ GDK_KEY_KP_Subtract, "speed up" },
  std::pair{ GDK_KEY_Right, "step forward" },
  std::pair{ GDK_KEY_Left, "step back" }
};

GtkWidget *
_label (desk &d, std::string_view text)
{
  return find (GTK_WIDGET (d.window ()),
               [&] (GtkWidget *w)
                 {
                   return GTK_IS_LABEL (w) && gtk_widget_get_mapped (w)
                          && gtk_label_get_text (GTK_LABEL (w)) == text;
                 });
}

void
_help (desk &d, bool remapped)
{
  send ("keydown h");
  wait ([&] { return _label (d, "mouse actions"); });
  const auto rows = [&] (const char *title)
    {
      auto *heading = _label (d, title);
      check (heading);
      auto *grid = GTK_GRID (gtk_widget_get_parent (heading));
      std::multiset<std::pair<std::string, std::string>> result;
      for (int i = 2; gtk_grid_get_child_at (grid, 0, i); ++i)
        {
          auto text = [&] (int col)
            {
              return gtk_label_get_text (
                  GTK_LABEL (gtk_grid_get_child_at (grid, col, i)));
            };
          result.emplace (text (0), text (1));
        }
      return result;
    };
  const auto mouse = rows ("mouse actions");
  check (mouse.contains ({ "left-click", "go to next image" })
         && mouse.contains ({ "right-click", "go to previous image" })
                == !remapped);
  auto keys = rows ("views");
  if (remapped)
    check (keys.erase ({ shortcuts::label (secondary), "step forward" }) == 1);
  for (auto [key, label] : reference_keys)
    {
      const auto expected
          = remapped && key == GDK_KEY_Right ? GDK_KEY_F8 : key;
      check (keys.erase (
                 { shortcuts::label ({ kind::key, guint (expected) }), label })
             == 1);
    }
  check (keys.empty ());
  send ("keyup h");
  wait ([&] { return !_label (d, "mouse actions"); });
}

void
_frame (desk &d, const char *name,
        std::source_location site = std::source_location::current ())
{
  wait (
      [&]
        {
          return d.view () == "slideshow" && !d.busy ()
                 && find (
                     GTK_WIDGET (d.window ()),
                     [&] (GtkWidget *w)
                       {
                         return GTK_IS_PICTURE (w) && gtk_widget_get_mapped (w)
                                && gtk_picture_get_paintable (GTK_PICTURE (w))
                                && !g_strcmp0 (
                                    gtk_picture_get_alternative_text (
                                        GTK_PICTURE (w)),
                                    name);
                       });
        },
      5, site);
}

void
_remap (desk &d)
{
  auto &actions = d.actions ();
  const auto forward
      = *actions.lookup ({ kind::key, GDK_KEY_Right }, "slideshow");
  shortcuts::store (d, actions.remove (forward));
  shortcuts::show_editor (d, forward.target);
  wait ([] { return window ("shortcuts"); });
  auto *editor = GTK_WIDGET (window ("shortcuts"));
  click (editor, "record");
  send ("search --onlyvisible --name '^shortcuts$' windowfocus --sync key F8");
  wait (
      [&]
        {
          const auto added
              = actions.lookup ({ kind::key, GDK_KEY_F8 }, "slideshow");
          return added && added->target == forward.target;
        });
  click (editor, "close");
  wait ([] { return !window ("shortcuts"); });
  check (!actions.match ({ GDK_KEY_Right }, "slideshow"));
  shortcuts::store (d, actions.assign ({ secondary, forward.target }));
  d.settings ().save ();
}
}

int
main ()
{
  profile paths;
  g_set_application_name ("darktable");
  g_autoptr (GtkApplication) app = gtk_application_new (
      "org.darktable.test.slide-bindings", G_APPLICATION_NON_UNIQUE);
  check (g_application_register (G_APPLICATION (app), nullptr, nullptr));
  g_log_set_writer_func (popup_log, nullptr, nullptr);
  {
    desktop d (app, paths.database);
    check (!d.show ("slideshow") && d.view () == "lighttable"
           && posted (d, "there are no images in this collection"));
    std::set<std::string> actions;
    for (auto [key, label] : reference_keys)
      {
        const auto command = d.actions ().match ({ guint (key) }, "slideshow");
        check (command && command->label == label);
        check (!command->available ("lighttable")
               && !command->available ("darkroom") && !d.run (*command));
        actions.insert (command->name);
      }
    check (actions.size () == 6);
    std::vector<std::filesystem::path> images;
    for (const char name : std::string_view ("abcd"))
      {
        images.push_back (paths.home / (std::string (1, name) + ".ppm"));
        std::ofstream (images.back (), std::ios::binary)
            << "P6\n16 16\n255\n"
            << std::string (16 * 16 * 3, name);
      }
    import_files (d, images);
    auto &browse = d.browse ();
    wait ([&] { return !d.busy () && browse.size () == 4; });
    const auto page = browse.page (0, 4);
    check (browse.select (page.cell (1)) && browse.focus (page.cell (0)));
    const auto left = d.side_visible (panel_side::left);
    send ("windowfocus --sync key s");
    _frame (d, "b.ppm");
    _help (d, false);
    check (d.run ("panels/left") && !d.side_visible (panel_side::left));
    send ("key Right");
    _frame (d, "c.ppm");
    send ("key Left");
    _frame (d, "b.ppm");
    send ("mousemove --window %1 110 120 click 1");
    _frame (d, "c.ppm");
    send ("click 3");
    _frame (d, "b.ppm");
    for (const auto &[key, delay] :
         std::array{ std::pair{ "Up", 6 }, std::pair{ "plus", 7 },
                     std::pair{ "KP_Add", 8 }, std::pair{ "Down", 7 },
                     std::pair{ "minus", 6 }, std::pair{ "KP_Subtract", 5 } })
      {
        send (std::string ("key ") + key);
        const auto text
            = "slideshow delay set to " + std::to_string (delay) + " seconds";
        wait ([&] { return _label (d, text); });
      }
    send ("key space");
    _frame (d, "c.ppm");
    send ("key Left");
    _frame (d, "b.ppm");
    check (_label (d, "slideshow paused"));
    send ("key Left Left");
    _frame (d, "a.ppm");
    wait ([&] { return _label (d, "end of images"); });
    send ("key F8 Right Right Right Up");
    _frame (d, "d.ppm");
    wait ([&] { return _label (d, "slideshow delay set to 6 seconds"); });
    send ("key Right F8");
    wait ([&] { return _label (d, "end of images"); });
    _frame (d, "d.ppm");
    send ("key Escape");
    wait (
        [&]
          {
            return d.view () == "lighttable" && _label (d, "4 photographs");
          });
    check (browse.selection () == std::set{ page.cell (1).id }
           && browse.anchor () == page.cell (0).id
           && d.side_visible (panel_side::left) == left);
    send ("key s Up");
    _frame (d, "b.ppm");
    wait ([&] { return _label (d, "slideshow delay set to 7 seconds"); });
    check (!_label (d, "4 photographs"));
    send ("key Escape");
    wait ([&] { return d.view () == "lighttable" && !d.busy (); });
    _remap (d);
  }
  {
    desktop d (app, paths.database);
    wait ([&] { return !d.busy () && d.browse ().size () == 4; });
    check (d.browse ().select (d.browse ().page (0, 4).cell (1)));
    send ("windowfocus --sync key s");
    _frame (d, "b.ppm");
    _help (d, true);
    send ("key Right F8 Up");
    wait ([&] { return _label (d, "slideshow delay set to 8 seconds"); });
    _frame (d, "c.ppm");
    send ("mousemove --window %1 110 120 click 3");
    _frame (d, "d.ppm");
    send ("key Left");
    _frame (d, "c.ppm");
    auto &actions = d.actions ();
    const auto up = actions.lookup ({ kind::key, GDK_KEY_Up }, "slideshow");
    actions.replace ({ { { kind::key, GDK_KEY_F9 }, up->target } }, false);
    const auto count = d.messages ().history ().size ();
    send ("key Up plus KP_Add Down minus KP_Subtract space Left Right Escape "
          "F9");
    wait ([&] { return _label (d, "slideshow delay set to 9 seconds"); });
    check (d.messages ().history ().size () == count + 1);
    _frame (d, "c.ppm");
    shortcuts::store (d, {});
    _help (d, false);
    send ("key F8 Left");
    _frame (d, "b.ppm");
    send ("key Right");
    _frame (d, "c.ppm");
    send ("key Escape");
    wait ([&] { return d.view () == "lighttable" && !d.busy (); });
  }
}
