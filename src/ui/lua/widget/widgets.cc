/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ui/lua/widget/widgets.hpp"
#include "ui/bauhaus/controls.h"
#include "ui/gui/desktop/dialogs.h"

#include <algorithm>
#include <cmath>
#include <glib/gi18n.h>

namespace dt::automation
{
namespace
{
const std::string &
text (const value &v)
{
  const auto *s = v.as<std::string> ();
  if (!s)
    throw std::invalid_argument ("expected text");
  return *s;
}

bool
flag (const value &v)
{
  const auto *b = v.as<bool> ();
  if (!b)
    throw std::invalid_argument ("expected true or false");
  return *b;
}

double
real (const value &v)
{
  const auto *i = v.as<std::int64_t> ();
  const auto *x = v.as<double> ();
  if ((!i && !x) || (x && !std::isfinite (*x)))
    throw std::invalid_argument ("expected a number");
  return i ? double (*i) : *x;
}

int
whole (const value &v)
{
  const auto x = real (v);
  if (x != std::floor (x) || std::abs (x) > 1e6)
    throw std::invalid_argument ("expected a whole number");
  return int (x);
}

template <typename T>
T
pick (const value &v,
      std::initializer_list<std::pair<const char *, T>> choices)
{
  for (const auto &[name, result] : choices)
    if (text (v) == name)
      return result;
  throw std::invalid_argument ("unknown choice " + text (v));
}

GtkOrientation
orientation (const value &v)
{
  return pick<GtkOrientation> (v,
                               { { "horizontal", GTK_ORIENTATION_HORIZONTAL },
                                 { "vertical", GTK_ORIENTATION_VERTICAL } });
}

void
set_ellipsize (GtkLabel *label, const value &v)
{
  gtk_label_set_ellipsize (
      label,
      pick<PangoEllipsizeMode> (v, { { "none", PANGO_ELLIPSIZE_NONE },
                                     { "start", PANGO_ELLIPSIZE_START },
                                     { "middle", PANGO_ELLIPSIZE_MIDDLE },
                                     { "end", PANGO_ELLIPSIZE_END } }));
}

void
set_halign (GtkWidget *widget, const value &v)
{
  gtk_widget_set_halign (
      widget, pick<GtkAlign> (v, { { "fill", GTK_ALIGN_FILL },
                                   { "start", GTK_ALIGN_START },
                                   { "end", GTK_ALIGN_END },
                                   { "center", GTK_ALIGN_CENTER },
                                   { "baseline", GTK_ALIGN_BASELINE_FILL } }));
}

// children pack along the box, all with the same rule
void
pack (widget_cell &c)
{
  const bool wide
      = orientation (c.state.at ("orientation")) == GTK_ORIENTATION_HORIZONTAL;
  gtk_orientable_set_orientation (GTK_ORIENTABLE (c.widget),
                                  wide ? GTK_ORIENTATION_HORIZONTAL
                                       : GTK_ORIENTATION_VERTICAL);
  const auto choice = [&] (const char *name)
    {
      const auto &v = c.state.at (name);
      return v.as<std::nullptr_t> () ? wide : flag (v);
    };
  const bool expand = choice ("expand"), fill = choice ("fill");
  const int gap = whole (c.state.at ("padding"));
  for (auto *child = gtk_widget_get_first_child (c.widget); child;
       child = gtk_widget_get_next_sibling (child))
    {
      gtk_widget_set_hexpand (child, wide ? expand : true);
      gtk_widget_set_vexpand (child, wide ? false : expand);
      const auto align = fill ? GTK_ALIGN_FILL : GTK_ALIGN_CENTER;
      if (wide)
        {
          gtk_widget_set_halign (child, align);
          gtk_widget_set_margin_start (child, gap);
          gtk_widget_set_margin_end (child, gap);
        }
      else
        {
          gtk_widget_set_valign (child, align);
          gtk_widget_set_margin_top (child, gap);
          gtk_widget_set_margin_bottom (child, gap);
        }
    }
}

void
repack (widget_cell &c, const value &)
{
  pack (c);
}

void
build_button (widget_cell &c)
{
  c.widget = gtk_button_new ();
  auto *box = gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 4);
  gtk_widget_set_halign (box, GTK_ALIGN_CENTER);
  gtk_button_set_child (GTK_BUTTON (c.widget), c.add_part ("box", box));
  auto *image = gtk_image_new (), *label = gtk_label_new (nullptr);
  gtk_box_append (GTK_BOX (box), c.add_part ("image", image));
  gtk_box_append (GTK_BOX (box), c.add_part ("label", label));
  gtk_widget_set_visible (image, false);
  gtk_label_set_ellipsize (GTK_LABEL (label), PANGO_ELLIPSIZE_END);
  c.connect (c.widget, "clicked", "clicked");
}

// limits of the shared slider are fixed, so a changed limit makes a new one
void
rebuild_slider (widget_cell &c, const value &)
{
  const auto number
      = [&] (const char *name) { return real (c.state.at (name)); };
  bauhaus::limits bounds{ number ("hard_min"), number ("hard_max"),
                          number ("step"), 0,
                          unsigned (whole (c.state.at ("digits"))) };
  if (!(bounds.min < bounds.max) || bounds.step <= 0 || bounds.digits > 20)
    return; // until the other limit is set
  bounds.soft_min = std::clamp (number ("soft_min"), bounds.min, bounds.max);
  bounds.soft_max = std::clamp (number ("soft_max"), bounds.min, bounds.max);
  if (!(bounds.soft_min < bounds.soft_max))
    {
      bounds.soft_min = bounds.min;
      bounds.soft_max = bounds.max;
    }
  const auto current = std::clamp (number ("value"), bounds.min, bounds.max);
  bounds.reset = current;
  if (auto *old = c.part ("slider"))
    gtk_box_remove (GTK_BOX (c.widget), old);
  auto *cell = &c;
  auto *slider = bauhaus::slider (text (c.state.at ("label")).c_str (), bounds,
                                  current, [cell] (drag_phase, double x)
                                    { cell->state["value"] = x; });
  gtk_widget_set_hexpand (slider, true);
  gtk_box_append (GTK_BOX (c.widget), c.add_part ("slider", slider));
}

GtkStringList *
choices (const widget_cell &c)
{
  return GTK_STRING_LIST (
      gtk_drop_down_get_model (GTK_DROP_DOWN (c.part ("drop"))));
}

value
selected (const widget_cell &c)
{
  const auto i = gtk_drop_down_get_selected (GTK_DROP_DOWN (c.part ("drop")));
  return i == GTK_INVALID_LIST_POSITION ? value (std::int64_t (0))
                                        : value (std::int64_t (i) + 1);
}

void
select (widget_cell &c, const value &v)
{
  const auto n = g_list_model_get_n_items (G_LIST_MODEL (choices (c)));
  const auto i = v.as<std::nullptr_t> () ? 0 : whole (v);
  if (i < 0 || i > int (n))
    throw std::invalid_argument ("no choice " + std::to_string (i));
  gtk_drop_down_set_selected (GTK_DROP_DOWN (c.part ("drop")),
                              i ? i - 1 : GTK_INVALID_LIST_POSITION);
}

void
build_combobox (widget_cell &c)
{
  c.widget = gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 6);
  auto *label = gtk_label_new (nullptr), *entry = gtk_entry_new ();
  gtk_label_set_xalign (GTK_LABEL (label), 0);
  gtk_widget_set_hexpand (label, true);
  auto *drop = gtk_drop_down_new (G_LIST_MODEL (gtk_string_list_new (nullptr)),
                                  nullptr);
  gtk_widget_add_css_class (drop, "bauhaus-chooser");
  gtk_widget_set_visible (entry, false);
  for (const auto &[name, part] :
       { std::pair{ "label", label }, std::pair{ "entry", entry },
         std::pair{ "drop", drop } })
    gtk_box_append (GTK_BOX (c.widget), c.add_part (name, part));
  // a chosen item becomes the text that the user can continue to edit
  g_signal_connect (
      drop, "notify::selected",
      G_CALLBACK (+[] (GtkDropDown *drop, GParamSpec *, GtkEditable *entry)
                    {
                      if (auto *item = GTK_STRING_OBJECT (
                              gtk_drop_down_get_selected_item (drop)))
                        gtk_editable_set_text (
                            entry, gtk_string_object_get_string (item));
                    }),
      entry);
  c.connect (drop, "notify::selected", "changed");
  c.connect (entry, "activate", "changed");
}

value
combobox_value (const widget_cell &c)
{
  if (flag (c.state.at ("editable")))
    return std::string (
        gtk_editable_get_text (GTK_EDITABLE (c.part ("entry"))));
  auto *item = GTK_STRING_OBJECT (
      gtk_drop_down_get_selected_item (GTK_DROP_DOWN (c.part ("drop"))));
  return item ? value (std::string (gtk_string_object_get_string (item)))
              : value (nullptr);
}

void
set_combobox_value (widget_cell &c, const value &v)
{
  const auto *name = v.as<std::string> ();
  if (!name)
    return select (c, v);
  auto *model = choices (c);
  for (guint i = 0; i < g_list_model_get_n_items (G_LIST_MODEL (model)); ++i)
    if (*name == gtk_string_list_get_string (model, i))
      return select (c, std::int64_t (i) + 1);
  if (!flag (c.state.at ("editable")))
    throw std::invalid_argument ("no choice " + *name);
  gtk_editable_set_text (GTK_EDITABLE (c.part ("entry")), name->c_str ());
}

// matches appear below the text, the first eight that contain it
void
complete (GtkEditable *entry, widget_cell *c)
{
  auto *popover = GTK_POPOVER (c->part ("popover"));
  auto *rows = GTK_LIST_BOX (c->part ("rows"));
  gtk_list_box_remove_all (rows);
  const std::string typed = gtk_editable_get_text (entry);
  int shown = 0;
  if (const auto *words = c->state.at ("completion").as<list> ();
      words && !typed.empty ())
    {
      g_autofree char *needle = g_utf8_casefold (typed.c_str (), -1);
      for (const auto &word : *words)
        {
          g_autofree char *folded = g_utf8_casefold (text (word).c_str (), -1);
          if (shown == 8 || text (word) == typed || !strstr (folded, needle))
            continue;
          gtk_list_box_append (rows, gtk_label_new (text (word).c_str ()));
          ++shown;
        }
    }
  if (shown
      && gtk_widget_has_focus (GTK_WIDGET (gtk_editable_get_delegate (entry))))
    gtk_popover_popup (popover);
  else
    gtk_popover_popdown (popover);
}

void
build_entry (widget_cell &c)
{
  c.widget = gtk_entry_new ();
  auto *popover = gtk_popover_new (), *rows = gtk_list_box_new ();
  gtk_popover_set_autohide (GTK_POPOVER (popover), false);
  gtk_popover_set_child (GTK_POPOVER (popover), rows);
  gtk_widget_set_parent (popover, c.widget);
  c.add_part ("popover", popover);
  c.add_part ("rows", rows);
  // a popover is not a regular child and outlives the entry unless it is
  // unparented
  g_signal_connect (c.widget, "destroy",
                    G_CALLBACK (+[] (GtkWidget *entry)
                                  {
                                    if (auto *p = static_cast<GtkWidget *> (
                                            g_object_steal_data (
                                                G_OBJECT (entry), "popover")))
                                      gtk_widget_unparent (p);
                                  }),
                    nullptr);
  g_signal_connect (
      rows, "row-activated",
      G_CALLBACK (+[] (GtkListBox *, GtkListBoxRow *row, GtkEditable *entry)
                    {
                      gtk_editable_set_text (
                          entry, gtk_label_get_text (GTK_LABEL (
                                     gtk_list_box_row_get_child (row))));
                      gtk_editable_set_position (entry, -1);
                    }),
      c.widget);
  c.signals.emplace_back (
      G_OBJECT (c.widget),
      g_signal_connect (c.widget, "changed", G_CALLBACK (complete), &c));
  c.connect (c.widget, "changed", "changed");
  c.connect (c.widget, "activate", "activate");
}

void
show_file (widget_cell &c, const value &)
{
  const auto *chosen = c.state.at ("value").as<std::string> ();
  const auto &title = text (c.state.at ("title"));
  const auto name = chosen && !chosen->empty ()
                        ? std::filesystem::path (*chosen).filename ().string ()
                        : title;
  gtk_button_set_label (GTK_BUTTON (c.widget),
                        name.empty () ? _ ("choose…") : name.c_str ());
  gtk_widget_set_tooltip_text (c.widget, chosen ? chosen->c_str () : nullptr);
}

void
build_file_chooser (widget_cell &c)
{
  c.widget = gtk_button_new_with_label (_ ("choose…"));
  c.signals.emplace_back (
      G_OBJECT (c.widget),
      g_signal_connect (
          c.widget, "clicked",
          G_CALLBACK (
              +[] (GtkButton *button, widget_cell *c)
                {
                  const auto *current
                      = c->state.at ("value").as<std::string> ();
                  choose_files (
                      GTK_WIDGET (button),
                      flag (c->state.at ("is_directory")) ? file_choice::folder
                                                          : file_choice::open,
                      text (c->state.at ("title")).c_str (),
                      [weak = c->weak_from_this ()] (file_reply answer)
                        {
                          const auto c = weak.lock ();
                          if (!c || !c->widget || answer.paths.empty ())
                            return;
                          c->set ("value", answer.paths.front ().string ());
                          c->fire ("changed");
                        },
                      current ? *current : "");
                }),
          &c));
}

value
buffer_text (const widget_cell &c)
{
  auto *buffer = gtk_text_view_get_buffer (GTK_TEXT_VIEW (c.widget));
  GtkTextIter start, end;
  gtk_text_buffer_get_bounds (buffer, &start, &end);
  g_autofree char *content
      = gtk_text_buffer_get_text (buffer, &start, &end, false);
  return std::string (content);
}

const std::vector<widget_property> &
common ()
{
  static const std::vector<widget_property> properties{
    { "tooltip", nullptr,
      [] (widget_cell &c, const value &v)
        {
          gtk_widget_set_tooltip_text (
              c.widget, v.as<std::nullptr_t> () ? nullptr : text (v).c_str ());
        } },
    { "name", nullptr,
      [] (widget_cell &c, const value &v)
        {
          gtk_widget_set_name (
              c.widget, v.as<std::nullptr_t> () ? nullptr : text (v).c_str ());
        } },
    { "visible", true, [] (widget_cell &c, const value &v)
        { gtk_widget_set_visible (c.widget, flag (v)); },
      [] (const widget_cell &c) -> value
        { return bool (gtk_widget_get_visible (c.widget)); } },
    { "sensitive", true, [] (widget_cell &c, const value &v)
        { gtk_widget_set_sensitive (c.widget, flag (v)); },
      [] (const widget_cell &c) -> value
        { return bool (gtk_widget_get_sensitive (c.widget)); } }
  };
  return properties;
}

const widget_property *
find_property (const widget_kind &kind, const std::string &name)
{
  for (const auto *list : { &kind.properties, &common () })
    for (const auto &p : *list)
      if (name == p.name)
        return &p;
  return nullptr;
}
}

std::span<const widget_kind>
widget_kinds ()
{
  using cell = widget_cell;
  static const auto plain_label = [] (cell &c, const value &v)
    { gtk_label_set_text (GTK_LABEL (c.widget), text (v).c_str ()); };
  static const std::vector<widget_kind> kinds{
    { "box",
      [] (cell &c) { c.widget = gtk_box_new (GTK_ORIENTATION_VERTICAL, 0); },
      { { "orientation", "vertical", repack },
        { "expand", nullptr, repack },
        { "fill", nullptr, repack },
        { "padding", std::int64_t (0), repack } },
      {},
      true },
    { "button",
      build_button,
      { { "label", "",
          [] (cell &c, const value &v)
            {
              gtk_label_set_text (GTK_LABEL (c.part ("label")),
                                  text (v).c_str ());
            } },
        { "ellipsize", "end", [] (cell &c, const value &v)
            { set_ellipsize (GTK_LABEL (c.part ("label")), v); } },
        { "halign", "fill",
          [] (cell &c, const value &v) { set_halign (c.part ("box"), v); } },
        { "image", nullptr,
          [] (cell &c, const value &v)
            {
              const auto *file = v.as<std::string> ();
              gtk_image_set_from_file (GTK_IMAGE (c.part ("image")),
                                       file ? file->c_str () : nullptr);
              gtk_widget_set_visible (c.part ("image"), file != nullptr);
            } },
        { "image_position", "left",
          [] (cell &c, const value &v)
            {
              const auto side = pick<int> (v, { { "left", 0 },
                                                { "right", 1 },
                                                { "top", 2 },
                                                { "bottom", 3 } });
              auto *box = c.part ("box");
              gtk_orientable_set_orientation (
                  GTK_ORIENTABLE (box), side < 2 ? GTK_ORIENTATION_HORIZONTAL
                                                 : GTK_ORIENTATION_VERTICAL);
              gtk_box_reorder_child_after (GTK_BOX (box), c.part ("image"),
                                           side % 2 ? c.part ("label")
                                                    : nullptr);
            } } },
      { "clicked" } },
    { "check_button",
      [] (cell &c)
        {
          c.widget = gtk_check_button_new ();
          c.connect (c.widget, "toggled", "clicked");
        },
      { { "label", "",
          [] (cell &c, const value &v)
            {
              gtk_check_button_set_label (GTK_CHECK_BUTTON (c.widget),
                                          text (v).c_str ());
            } },
        { "value", false,
          [] (cell &c, const value &v)
            {
              gtk_check_button_set_active (GTK_CHECK_BUTTON (c.widget),
                                           flag (v));
            },
          [] (const cell &c) -> value
            {
              return bool (
                  gtk_check_button_get_active (GTK_CHECK_BUTTON (c.widget)));
            } } },
      { "clicked" } },
    { "combobox",
      build_combobox,
      { { "label", "",
          [] (cell &c, const value &v)
            {
              gtk_label_set_text (GTK_LABEL (c.part ("label")),
                                  text (v).c_str ());
            } },
        { "editable", false, [] (cell &c, const value &v)
            { gtk_widget_set_visible (c.part ("entry"), flag (v)); } },
        { "value", nullptr, set_combobox_value, combobox_value },
        { "selected", nullptr, select, selected } },
      { "changed" } },
    { "entry",
      build_entry,
      { { "text", "",
          [] (cell &c, const value &v)
            {
              gtk_editable_set_text (GTK_EDITABLE (c.widget),
                                     text (v).c_str ());
            },
          [] (const cell &c) -> value
            {
              return std::string (
                  gtk_editable_get_text (GTK_EDITABLE (c.widget)));
            } },
        { "is_password", false, [] (cell &c, const value &v)
            { gtk_entry_set_visibility (GTK_ENTRY (c.widget), !flag (v)); } },
        { "placeholder", "",
          [] (cell &c, const value &v)
            {
              gtk_entry_set_placeholder_text (GTK_ENTRY (c.widget),
                                              text (v).c_str ());
            } },
        { "editable", true,
          [] (cell &c, const value &v)
            {
              gtk_editable_set_editable (GTK_EDITABLE (c.widget), flag (v));
            } },
        { "completion", list{},
          [] (cell &, const value &v)
            {
              const auto *words = v.as<list> ();
              if (!words
                  || !std::ranges::all_of (*words, [] (const value &w)
                                             { return w.as<std::string> (); }))
                throw std::invalid_argument ("expected a list of texts");
            } } },
      { "changed", "activate" } },
    { "file_chooser_button",
      build_file_chooser,
      { { "title", "", show_file },
        { "value", nullptr,
          [] (cell &c, const value &v)
            {
              if (!v.as<std::nullptr_t> ())
                text (v);
              show_file (c, v);
            } },
        { "is_directory", false, [] (cell &, const value &v) { flag (v); } } },
      { "changed" } },
    { "label",
      [] (cell &c)
        {
          c.widget = gtk_label_new (nullptr);
          gtk_label_set_ellipsize (GTK_LABEL (c.widget), PANGO_ELLIPSIZE_END);
        },
      { { "label", "", plain_label },
        { "selectable", false, [] (cell &c, const value &v)
            { gtk_label_set_selectable (GTK_LABEL (c.widget), flag (v)); } },
        { "ellipsize", "end", [] (cell &c, const value &v)
            { set_ellipsize (GTK_LABEL (c.widget), v); } },
        { "halign", "fill",
          [] (cell &c, const value &v) { set_halign (c.widget, v); } } } },
    { "section_label",
      [] (cell &c)
        {
          c.widget = gtk_label_new (nullptr);
          gtk_label_set_ellipsize (GTK_LABEL (c.widget), PANGO_ELLIPSIZE_END);
          gtk_label_set_xalign (GTK_LABEL (c.widget), 0);
          gtk_widget_add_css_class (c.widget, "heading");
        },
      { { "label", "", plain_label } } },
    { "separator",
      [] (cell &c)
        { c.widget = gtk_separator_new (GTK_ORIENTATION_HORIZONTAL); },
      { { "orientation", "horizontal",
          [] (cell &c, const value &v)
            {
              gtk_orientable_set_orientation (GTK_ORIENTABLE (c.widget),
                                              orientation (v));
            } } } },
    { "slider",
      [] (cell &c) { c.widget = gtk_box_new (GTK_ORIENTATION_VERTICAL, 0); },
      { { "label", "", rebuild_slider },
        { "digits", std::int64_t (3), rebuild_slider },
        { "step", 1., rebuild_slider },
        { "hard_min", -1e9, rebuild_slider },
        { "hard_max", 1e9, rebuild_slider },
        { "soft_min", -1e9, rebuild_slider },
        { "soft_max", 1e9, rebuild_slider },
        { "value", 0.,
          [] (cell &c, const value &v)
            {
              const auto low = real (c.state.at ("hard_min")),
                         high = real (c.state.at ("hard_max"));
              const auto x
                  = low < high ? std::clamp (real (v), low, high) : real (v);
              c.state["value"] = x;
              if (c.part ("slider"))
                bauhaus::set_value (c.part ("slider"), x);
              else
                rebuild_slider (c, v);
            } } } },
    { "stack",
      [] (cell &c) { c.widget = gtk_stack_new (); },
      { { "h_size_fixed", true, [] (cell &c, const value &v)
            { gtk_stack_set_hhomogeneous (GTK_STACK (c.widget), flag (v)); } },
        { "v_size_fixed", true,
          [] (cell &c, const value &v)
            {
              gtk_stack_set_vhomogeneous (GTK_STACK (c.widget), flag (v));
            } } },
      {},
      true },
    { "text_view",
      [] (cell &c)
        {
          c.widget = gtk_text_view_new ();
          gtk_text_view_set_wrap_mode (GTK_TEXT_VIEW (c.widget),
                                       GTK_WRAP_WORD_CHAR);
        },
      { { "text", "",
          [] (cell &c, const value &v)
            {
              gtk_text_buffer_set_text (
                  gtk_text_view_get_buffer (GTK_TEXT_VIEW (c.widget)),
                  text (v).data (), text (v).size ());
            },
          buffer_text },
        { "editable", true,
          [] (cell &c, const value &v)
            {
              gtk_text_view_set_editable (GTK_TEXT_VIEW (c.widget), flag (v));
            } } } }
  };
  return kinds;
}

widget_cell::widget_cell (const widget_kind &kind,
                          std::function<void (const char *)> fire)
    : kind (kind), fire (std::move (fire))
{
  for (const auto &p : kind.properties)
    state.emplace (p.name, p.initial);
  for (const auto &p : common ())
    state.emplace (p.name, p.initial);
  kind.build (*this);
  g_object_ref_sink (widget);
  if (std::string_view (kind.name) == "slider")
    rebuild_slider (*this, nullptr);
}

void
widget_cell::release ()
{
  if (!widget)
    return;
  for (const auto &[instance, id] : std::exchange (signals, {}))
    g_signal_handler_disconnect (instance, id);
  // the shared slider reports to this cell through its own callback
  if (auto *slider = part ("slider"))
    bauhaus::set_change (slider, {});
  g_object_unref (std::exchange (widget, nullptr));
}

void
widget_cell::connect (gpointer instance, const char *gtk_signal,
                      const char *name)
{
  struct slot
  {
    widget_cell *cell;
    const char *name;
  };
  const auto id = g_signal_connect_data (
      instance, gtk_signal,
      G_CALLBACK (+[] (slot *s) { s->cell->fire (s->name); }),
      new slot{ this, name }, [] (gpointer p, GClosure *)
        { delete static_cast<slot *> (p); }, G_CONNECT_SWAPPED);
  signals.emplace_back (G_OBJECT (instance), id);
}

GtkWidget *
widget_cell::add_part (const char *name, GtkWidget *child)
{
  g_object_set_data (G_OBJECT (widget), name, child);
  return child;
}

value
widget_cell::get (const std::string &name) const
{
  if (!widget)
    throw std::runtime_error ("the view is closed");
  const auto *p = find_property (kind, name);
  if (!p)
    throw std::invalid_argument (std::string ("a ") + kind.name
                                 + " has no property " + name);
  return p->read ? p->read (*this) : state.at (name);
}

void
widget_cell::set (const std::string &name, const value &v)
{
  if (!widget)
    throw std::runtime_error ("the view is closed");
  const auto *p = find_property (kind, name);
  if (!p)
    throw std::invalid_argument (std::string ("a ") + kind.name
                                 + " has no property " + name);
  auto previous = std::exchange (state.at (name), v);
  try
    {
      p->apply (*this, v);
    }
  catch (...)
    {
      state.at (name) = std::move (previous);
      throw;
    }
}

void
widget_cell::set_items (const std::vector<std::string> &items)
{
  if (!widget)
    throw std::runtime_error ("the view is closed");
  if (!part ("drop"))
    throw std::invalid_argument ("only a combobox has choices");
  auto *model = choices (*this);
  std::vector<const char *> names;
  for (const auto &item : items)
    names.push_back (item.c_str ());
  names.push_back (nullptr);
  // unchanged leading choices keep the selection
  const auto n = g_list_model_get_n_items (G_LIST_MODEL (model));
  guint same = 0;
  while (same < n && same < items.size ()
         && items[same] == gtk_string_list_get_string (model, same))
    ++same;
  gtk_string_list_splice (model, same, n - same, names.data () + same);
}

void
widget_cell::insert (widget_cell &child)
{
  if (!widget || !child.widget)
    throw std::runtime_error ("the view is closed");
  if (!kind.container)
    throw std::invalid_argument (std::string ("a ") + kind.name
                                 + " has no children");
  if (gtk_widget_get_parent (child.widget))
    throw std::invalid_argument ("the widget already has a parent");
  if (gtk_widget_is_ancestor (widget, child.widget) || &child == this)
    throw std::invalid_argument ("a widget cannot contain itself");
  if (GTK_IS_STACK (widget))
    gtk_stack_add_child (GTK_STACK (widget), child.widget);
  else
    {
      gtk_box_append (GTK_BOX (widget), child.widget);
      pack (*this);
    }
}

void
widget_cell::remove (widget_cell &child)
{
  if (!widget || !child.widget)
    throw std::runtime_error ("the view is closed");
  if (gtk_widget_get_parent (child.widget) != widget)
    throw std::invalid_argument ("not a child of this widget");
  if (GTK_IS_STACK (widget))
    gtk_stack_remove (GTK_STACK (widget), child.widget);
  else
    gtk_box_remove (GTK_BOX (widget), child.widget);
}

void
widget_cell::show (widget_cell &child)
{
  if (!widget || !child.widget)
    throw std::runtime_error ("the view is closed");
  if (!GTK_IS_STACK (widget) || gtk_widget_get_parent (child.widget) != widget)
    throw std::invalid_argument ("not a page of this stack");
  gtk_stack_set_visible_child (GTK_STACK (widget), child.widget);
}
}
