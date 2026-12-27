/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ui/views/preview.hpp"

#include <algorithm>

namespace dt
{
namespace
{
const setting<bool> keep_one{
  "lighttable", "rating_one_double_tap",
  N_ ("rating an image one star twice will not zero out the rating"), false
};

void
_rate (const action_call &c, int rating)
{
  auto &d = c.host;
  const auto &ids = c.photos.versions;
  if (ids.empty ())
    return;
  const bool reject = rating < 0;
  const bool toggle
      = (reject || (rating == 1 && !d.settings ().get (keep_one)))
        && std::ranges::all_of (
            ids,
            [&] (version_id id)
              {
                const auto facts = read_facts (d.store (), id);
                return reject ? facts.rejected
                              : (!facts.rejected && facts.rating == 1);
              });
  facts_patch patch;
  patch.rejected = reject && !toggle;
  if (!reject)
    patch.rating = toggle ? 0 : rating;
  d.history ().record (change_facts (d.store (), d.events (), ids, patch));
}

std::vector<action_spec>
_ratings ()
{
  std::vector<action_spec> list;
  for (int n = 0; n <= 5; ++n)
    list.push_back ({ "rate/" + std::to_string (n),
                      n ? std::string (n, '*') : N_ ("no stars"),
                      [n] (const action_call &c) { _rate (c, n); },
                      {},
                      { { GDK_KEY_0 + guint (n) } } });
  list.push_back ({ "rate/reject",
                    N_ ("reject"),
                    [] (const action_call &c) { _rate (c, -1); },
                    {},
                    { { GDK_KEY_r } } });
  list.append_range (color_labels ());
  return list;
}

panel_instance
_marks (desk &d)
{
  auto *box = gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 0);
  gtk_widget_add_css_class (box, "board-marks");
  auto links = std::make_shared<gtk::connections> ();
  for (int i = 0; i < 12; ++i)
    {
      const auto name = (i < 6 ? "rate/" : "label/") + std::to_string (i % 6);
      const auto action = d.actions ().find (name);
      auto *button = icon_button (
          _ (action->label.c_str ()),
          [i] (const paint_context &ctx)
            {
              const double size = std::min (ctx.width, ctx.height) * .78;
              auto *cr = ctx.cr;
              cairo_translate (cr, (ctx.width - size) / 2,
                               (ctx.height - size) / 2);
              cairo_scale (cr, size, size);
              cairo_set_line_width (cr, .065);
              if (i >= 6)
                paint_label (cr, i - 6);
              else
                {
                  paint_star (cr, ctx.state & GTK_STATE_FLAG_PRELIGHT);
                  if (i == 0)
                    {
                      cairo_move_to (cr, 0, .5);
                      cairo_line_to (cr, 1, .5);
                      cairo_stroke (cr);
                    }
                }
            });
      gtk_widget_set_size_request (button, i >= 6 ? 32 : 25, 30);
      if (i == 6)
        gtk_widget_set_margin_start (button, 15);
      gtk_widget_set_focus_on_click (button, false);
      links->push_back (
          gtk::connect (button, "clicked", [&d, name] { d.run (name); }));
      gtk_box_append (GTK_BOX (box), button);
    }
  return { box, links };
}
}

namespace parts
{
extern const part ratings{
  .panels = { { .name = "ratings",
                .label = N_ ("ratings"),
                .views = { "lighttable" },
                .side = panel_side::bottom_toolbar,
                .position = 0,
                .build = _marks,
                .heading = false,
                .slot = panel_slot::start } },
  .actions = _ratings (),
  .settings = { { "ratings", N_ ("ratings"), { &keep_one, &prefer_hover } } }
};
}
}
