/*
    This file is part of darktable,
    Copyright (C) 2012-2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ui/panels/variables.hpp"
#include "codecs/variable_fields.h"
#include "core/contract.hpp"
#include "ui/gtk_ffi.hpp"
#include "ui/gui/desktop/input.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <glib/gi18n.h>

namespace dt
{
namespace
{
struct suggestion
{
  const char *name, *description;
};

constexpr auto names = std::to_array<suggestion> ({
    { "ROLL.NAME[]",
      N_ ("$(ROLL.NAME[n]) - roll of the input image, n: levels used") },
    { "FILE.FOLDER",
      N_ ("$(FILE.FOLDER) - folder containing the input image") },
    { "FILE.NAME", N_ ("$(FILE.NAME) - basename of the input image") },
    { "FILE.BASE_NAME", N_ ("$(FILE.BASE_NAME) - basename of the input image "
                            "without extension") },
    { "FILE.EXTENSION",
      N_ ("$(FILE.EXTENSION) - extension of the input image") },
    { "EXPORT.EXTENSION",
      N_ ("$(EXPORT.EXTENSION) - extension of the export format") },
    { "VERSION", N_ ("$(VERSION) - duplicate version") },
    { "VERSION.IF_MULTI", N_ ("$(VERSION.IF_MULTI) - same as $(VERSION) but "
                              "null string if only one version exists") },
    { "VERSION.NAME", N_ ("$(VERSION.NAME) - version name from metadata") },
    { "JOBCODE", N_ ("$(JOBCODE) - job code for import") },
    { "SEQUENCE[4,1]", N_ ("$(SEQUENCE[n,m]) - sequence number, n: number of "
                           "digits, m: start number") },
    { "CONFLICT[2]",
      N_ ("$(CONFLICT[n]) - import filename conflict number, null string if "
          "there is no conflict, n: number of digits") },
    { "WIDTH.MAX", N_ ("$(WIDTH.MAX) - maximum image export width") },
    { "WIDTH.SENSOR", N_ ("$(WIDTH.SENSOR) - image sensor width") },
    { "WIDTH.RAW", N_ ("$(WIDTH.RAW) - RAW image width") },
    { "WIDTH.CROP", N_ ("$(WIDTH.CROP) - image width after crop") },
    { "WIDTH.EXPORT", N_ ("$(WIDTH.EXPORT) - exported image width") },
    { "HEIGHT.MAX", N_ ("$(HEIGHT.MAX) - maximum image export height") },
    { "HEIGHT.SENSOR", N_ ("$(HEIGHT.SENSOR) - image sensor height") },
    { "HEIGHT.RAW", N_ ("$(HEIGHT.RAW) - RAW image height") },
    { "HEIGHT.CROP", N_ ("$(HEIGHT.CROP) - image height after crop") },
    { "HEIGHT.EXPORT", N_ ("$(HEIGHT.EXPORT) - exported image height") },
    { "YEAR", N_ ("$(YEAR) - year") },
    { "YEAR.SHORT", N_ ("$(YEAR.SHORT) - year without century") },
    { "MONTH", N_ ("$(MONTH) - month") },
    { "MONTH.SHORT",
      N_ ("$(MONTH.SHORT) - abbreviated month name according to "
          "the current locale") },
    { "MONTH.LONG",
      N_ ("$(MONTH.LONG) - full month name according to the current locale") },
    { "DAY", N_ ("$(DAY) - day") },
    { "HOUR", N_ ("$(HOUR) - hour") },
    { "HOUR.AMPM", N_ ("$(HOUR.AMPM) - hour, 12-hour clock") },
    { "MINUTE", N_ ("$(MINUTE) - minute") },
    { "SECOND", N_ ("$(SECOND) - second") },
    { "MSEC", N_ ("$(MSEC) - millisecond") },
    { "EXIF.DATE.REGIONAL",
      N_ ("$(EXIF.DATE.REGIONAL) - localized EXIF date") },
    { "EXIF.TIME.REGIONAL",
      N_ ("$(EXIF.TIME.REGIONAL) - localized EXIF time") },
    { "EXIF.YEAR", N_ ("$(EXIF.YEAR) - EXIF year") },
    { "EXIF.YEAR.SHORT",
      N_ ("$(EXIF.YEAR.SHORT) - EXIF year without century") },
    { "EXIF.MONTH", N_ ("$(EXIF.MONTH) - EXIF month") },
    { "EXIF.MONTH.SHORT", N_ ("$(EXIF.MONTH.SHORT) - abbreviated EXIF month "
                              "name according to the current locale") },
    { "EXIF.MONTH.LONG", N_ ("$(EXIF.MONTH.LONG) - full EXIF month name "
                             "according to the current locale") },
    { "EXIF.DAY", N_ ("$(EXIF.DAY) - EXIF day") },
    { "EXIF.HOUR", N_ ("$(EXIF.HOUR) - EXIF hour") },
    { "EXIF.HOUR.AMPM", N_ ("$(EXIF.HOUR.AMPM) - EXIF hour, 12-hour clock") },
    { "EXIF.MINUTE", N_ ("$(EXIF.MINUTE) - EXIF minute") },
    { "EXIF.SECOND", N_ ("$(EXIF.SECOND) - EXIF second") },
    { "EXIF.MSEC", N_ ("$(EXIF.MSEC) - EXIF millisecond") },
    { "EXIF.ISO", N_ ("$(EXIF.ISO) - ISO value") },
    { "EXIF.EXPOSURE.BIAS",
      N_ ("$(EXIF.EXPOSURE.BIAS) - EXIF exposure bias") },
    { "EXIF.EXPOSURE.PROGRAM",
      N_ ("$(EXIF.EXPOSURE.PROGRAM) - EXIF exposure program") },
    { "EXIF.EXPOSURE", N_ ("$(EXIF.EXPOSURE) - EXIF exposure") },
    { "EXIF.APERTURE", N_ ("$(EXIF.APERTURE) - EXIF aperture") },
    { "EXIF.CROP_FACTOR", N_ ("$(EXIF.CROP_FACTOR) - EXIF crop factor") },
    { "EXIF.FOCAL.LENGTH", N_ ("$(EXIF.FOCAL.LENGTH) - EXIF focal length") },
    { "EXIF.FOCAL.LENGTH.EQUIV",
      N_ ("$(EXIF.FOCAL.LENGTH.EQUIV) - EXIF 35 mm equivalent focal length") },
    { "EXIF.FOCUS.DISTANCE",
      N_ ("$(EXIF.FOCUS.DISTANCE) - EXIF focal distance") },
    { "EXIF.MAKER", N_ ("$(EXIF.MAKER) - camera maker") },
    { "EXIF.MODEL", N_ ("$(EXIF.MODEL) - camera model") },
    { "EXIF.WHITEBALANCE",
      N_ ("$(EXIF.WHITEBALANCE) - EXIF selected white balance") },
    { "EXIF.METERING", N_ ("$(EXIF.METERING) - EXIF exposure metering mode") },
    { "EXIF.LENS", N_ ("$(EXIF.LENS) - lens") },
    { "EXIF.FLASH.ICON",
      N_ ("$(EXIF.FLASH.ICON) - icon indicating whether flash was used") },
    { "EXIF.FLASH", N_ ("$(EXIF.FLASH) - was flash used (yes/no/--)") },
    { "GPS.LONGITUDE", N_ ("$(GPS.LONGITUDE) - longitude") },
    { "GPS.LATITUDE", N_ ("$(GPS.LATITUDE) - latitude") },
    { "GPS.ELEVATION", N_ ("$(GPS.ELEVATION) - elevation") },
    { "GPS.LOCATION.ICON",
      N_ ("$(GPS.LOCATION.ICON) - icon indicating whether "
          "GPS location is known") },
    { "LONGITUDE", N_ ("$(LONGITUDE) - longitude") },
    { "LATITUDE", N_ ("$(LATITUDE) - latitude") },
    { "ELEVATION", N_ ("$(ELEVATION) - elevation") },
    { "STARS", N_ ("$(STARS) - star rating as number (-1 for rejected)") },
    { "RATING.ICONS",
      N_ ("$(RATING.ICONS) - star/reject rating in icon form") },
    { "LABELS", N_ ("$(LABELS) - color labels as text") },
    { "LABELS.ICONS", N_ ("$(LABELS.ICONS) - color labels as icons") },
    { "IMAGE.TAGS.HIERARCHY", N_ ("$(IMAGE.TAGS.HIERARCHY) - tags as set in "
                                  "metadata settings, preserving hierarchy") },
    { "IMAGE.TAGS",
      N_ ("$(IMAGE.TAGS) - tags as set in metadata settings, flattened") },
    { "IMAGE.ID", N_ ("$(IMAGE.ID) - image ID") },
    { "IMAGE.ID.NEXT",
      N_ ("$(IMAGE.ID.NEXT) - next image ID to be assigned on import") },
    { "ID", N_ ("$(ID) - image ID") },
    { "USERNAME", N_ ("$(USERNAME) - login name") },
    { "FOLDER.PICTURES", N_ ("$(FOLDER.PICTURES) - pictures folder") },
    { "FOLDER.HOME", N_ ("$(FOLDER.HOME) - home folder") },
    { "FOLDER.DESKTOP", N_ ("$(FOLDER.DESKTOP) - desktop folder") },
    { "OPENCL.ACTIVATED",
      N_ ("$(OPENCL.ACTIVATED) - whether OpenCL is activated") },
    { "CATEGORY[,]", N_ ("$(CATEGORY[n,category]) - subtag of level n in "
                         "hierarchical tags") },
    { "CATEGORY_EACH[,]",
      N_ ("$(CATEGORY_EACH[n,category]) - level-n subtag of "
          "each matching tag, one path per tag") },
    { "TAGS", N_ ("$(TAGS) - tags as set in metadata settings") },
    { "DARKTABLE.NAME", N_ ("$(DARKTABLE.NAME) - darktable name") },
    { "DARKTABLE.VERSION",
      N_ ("$(DARKTABLE.VERSION) - current darktable version") },
    { "SIDECAR_TXT",
      N_ ("$(SIDECAR_TXT) - contents of .txt sidecar file, if present") },
    { "WORKSPACE.LABEL",
      N_ ("$(WORKSPACE.LABEL) - label of the current workspace") },
    { "PICTURES_FOLDER", N_ ("$(PICTURES_FOLDER) - pictures folder") },
    { "FILE_EXTENSION",
      N_ ("$(FILE_EXTENSION) - extension of the input image") },
    { "FILE_NAME", N_ ("$(FILE_NAME) - basename of the input image") },
    { "FILE_FOLDER",
      N_ ("$(FILE_FOLDER) - folder containing the input image") },
    { "NL", N_ ("$(NL) - line break") },
});

struct completion
{
  GtkEditable *field;
  gtk::owned<GtkWidget> popup = gtk::hold (gtk_scrolled_window_new ());
  GtkListBox *choices = GTK_LIST_BOX (gtk_list_box_new ());
  GtkScrolledWindow *scroller = GTK_SCROLLED_WINDOW (popup.get ());
  int begin = 0;
  std::vector<std::string> matches{};
  gtk::owned<GtkStringList> metadata{};
  gtk::connection changed{};
  gtk::connections layout{};
  bool changing = false;

  void
  hide ()
  {
    layout.clear ();
    if (auto *parent = gtk_widget_get_parent (popup.get ()))
      gtk_overlay_remove_overlay (GTK_OVERLAY (parent), popup.get ());
  }

  bool
  place (GtkOverlay *overlay, GtkWidget *child, GdkRectangle *box) const
  {
    if (child != popup.get ())
      return false;
    auto *area = GTK_WIDGET (overlay);
    graphene_rect_t anchor;
    if (!gtk_widget_compute_bounds (GTK_WIDGET (field), area, &anchor))
      return false;
    const int width = gtk_widget_get_width (area),
              height = gtk_widget_get_height (area);
    box->width = std::min (width, std::max (320, int (anchor.size.width)));
    box->x = std::clamp (int (anchor.origin.x), 0, width - box->width);
    const int top = std::clamp (int (anchor.origin.y), 0, height);
    const int bottom = std::clamp (
        int (std::ceil (anchor.origin.y + anchor.size.height)), 0, height);
    int natural;
    gtk_widget_measure (child, GTK_ORIENTATION_VERTICAL, box->width, nullptr,
                        &natural, nullptr, nullptr);
    box->height = std::min (natural, std::max (top, height - bottom));
    box->y = height - bottom >= box->height ? bottom : top - box->height;
    return true;
  }

  void
  map (GtkWidget *widget)
  {
    auto *window = GTK_WINDOW (gtk_widget_get_root (widget));
    while (auto *parent = gtk_window_get_transient_for (window))
      window = parent;
    metadata = gtk::hold (metadata_variables (window));
    changed = gtk::connect (metadata.get (), "items-changed",
                            [this] { update (); });
    update ();
  }

  void
  unmap ()
  {
    hide ();
    changed = {};
    metadata.reset ();
  }

  void
  scrolled (GtkWidget *port)
  {
    graphene_rect_t bounds;
    if (gtk_widget_compute_bounds (GTK_WIDGET (field), port, &bounds)
        && bounds.origin.y < gtk_widget_get_height (port)
        && bounds.origin.y + bounds.size.height > 0)
      gtk_widget_queue_allocate (gtk_widget_get_parent (popup.get ()));
    else
      hide ();
  }

  void
  show ()
  {
    if (gtk_widget_get_parent (popup.get ()))
      return;
    // on GTK 4.24 a layout change can send a press through a nonmodal
    // popover to the control beneath it
    GtkOverlay *overlay = nullptr;
    for (auto *p = gtk_widget_get_parent (GTK_WIDGET (field)); p;
         p = gtk_widget_get_parent (p))
      {
        if (GTK_IS_OVERLAY (p))
          overlay = GTK_OVERLAY (p);
        if (GTK_IS_SCROLLED_WINDOW (p))
          layout.push_back (gtk::connect (
              gtk_scrolled_window_get_vadjustment (GTK_SCROLLED_WINDOW (p)),
              "value-changed", [this, p] { scrolled (p); }));
      }
    pre (overlay);
    layout.push_back (gtk::connect (
        overlay, "get-child-position",
        [this] (GtkOverlay *host, GtkWidget *child, GdkRectangle *area)
          { return place (host, child, area); }));
    gtk_overlay_add_overlay (overlay, popup.get ());
  }

  void
  insert (int i)
  {
    std::string name = matches.at (i);
    name += ')';
    const auto cursor = gtk_editable_get_position (field);
    int position = begin;
    changing = true;
    hide ();
    gtk_editable_delete_text (field, begin, cursor);
    gtk_editable_insert_text (field, name.c_str (), -1, &position);
    gtk_editable_set_position (field, position);
    changing = false;
  }

  bool
  key (guint code)
  {
    if (matches.empty () || !gtk_widget_get_mapped (popup.get ()))
      return false;
    auto *row = gtk_list_box_get_selected_row (choices);
    int index = row ? gtk_list_box_row_get_index (row) : -1;
    if (code == GDK_KEY_Escape)
      hide ();
    else if ((code == GDK_KEY_Return || code == GDK_KEY_KP_Enter) && row)
      insert (index);
    else if (code == GDK_KEY_Down || code == GDK_KEY_Up)
      {
        index = std::clamp (index + (code == GDK_KEY_Down ? 1 : -1), 0,
                            int (matches.size ()) - 1);
        row = gtk_list_box_get_row_at_index (choices, index);
        gtk_list_box_select_row (choices, row);
        graphene_rect_t area;
        if (gtk_widget_compute_bounds (GTK_WIDGET (row), GTK_WIDGET (choices),
                                       &area))
          gtk_adjustment_clamp_page (
              gtk_scrolled_window_get_vadjustment (scroller), area.origin.y,
              area.origin.y + area.size.height);
      }
    else
      return false;
    return true;
  }

  void
  update ()
  {
    if (changing || !metadata)
      return;
    int cursor = gtk_editable_get_position (field);
    g_autofree char *start = gtk_editable_get_chars (field, 0, cursor);
    std::string_view prefix (start);
    const auto token = prefix.rfind ("$(");
    if (token == prefix.npos
        || !gtk_widget_has_focus (
            GTK_WIDGET (gtk_editable_get_delegate (field))))
      {
        hide ();
        return;
      }
    prefix.remove_prefix (token + 2);
    begin = cursor - g_utf8_strlen (prefix.data (), prefix.size ());
    matches.clear ();
    gtk_list_box_remove_all (choices);
    auto append = [&] (const char *name, const char *description)
      {
        auto *label = gtk_label_new (description);
        gtk_label_set_xalign (GTK_LABEL (label), 0);
        gtk_label_set_ellipsize (GTK_LABEL (label), PANGO_ELLIPSIZE_END);
        gtk_widget_set_tooltip_text (label, description);
        gtk_list_box_append (choices, label);
        matches.emplace_back (name);
      };
    for (const auto &[name, description] : names)
      if (!g_ascii_strncasecmp (name, prefix.data (), prefix.size ()))
        append (name, _ (description));
    for (guint i = 0;
         const auto *name = gtk_string_list_get_string (metadata.get (), i);
         ++i)
      if (!g_ascii_strncasecmp (name, prefix.data (), prefix.size ()))
        {
          g_autofree char *description
              = g_strdup_printf (_ ("$(%s) - from metadata"), name);
          append (name, description);
        }
    if (matches.empty ())
      hide ();
    else
      {
        gtk_adjustment_set_value (
            gtk_scrolled_window_get_vadjustment (scroller), 0);
        // a scrollbar's minimum height would add blank space below one row
        gtk_scrolled_window_set_policy (
            scroller, GTK_POLICY_NEVER,
            matches.size () == 1 ? GTK_POLICY_NEVER : GTK_POLICY_AUTOMATIC);
        show ();
      }
  }
};
}

GtkStringList *
metadata_variables (GtkWindow *window)
{
  struct metadata_model
  {
    gtk::owned<GtkStringList> names{ gtk_string_list_new (nullptr) };
  };
  if (auto *current = gtk::attached<metadata_model> (window))
    return current->names.get ();
  auto *list = gtk::attach<metadata_model> (window).names.get ();
  for (const auto &field : variable_fields)
    if (field.xmp ())
      gtk_string_list_append (list, field.name);
  return list;
}

void
complete_variables (GtkEntry *entry)
{
  auto state = std::make_shared<completion> (GTK_EDITABLE (entry));
  auto *scroll = state->scroller;
  gtk_widget_set_name (GTK_WIDGET (state->choices), "variable-completion");
  gtk_widget_set_can_focus (state->popup.get (), false);
  gtk_scrolled_window_set_max_content_height (scroll, 260);
  gtk_scrolled_window_set_propagate_natural_height (scroll, true);
  gtk_scrolled_window_set_child (scroll, GTK_WIDGET (state->choices));
  gtk::on (entry, "notify::cursor-position", [state] { state->update (); });
  gtk::on (entry, "notify::text", [state] { state->update (); });
  gtk::on (entry, "map", [state] (GtkWidget *w) { state->map (w); });
  gtk::on (entry, "unmap", [state] { state->unmap (); });
  gtk::on (gtk_editable_get_delegate (GTK_EDITABLE (entry)),
           "notify::has-focus",
           [weak = std::weak_ptr (state)]
             {
               if (auto held = weak.lock ())
                 held->update ();
             });
  gtk::on (state->choices, "row-activated",
           [weak = std::weak_ptr (state)] (GtkListBox *, GtkListBoxRow *row)
             {
               if (auto held = weak.lock ())
                 held->insert (gtk_list_box_row_get_index (row));
             });
  bind_input (GTK_WIDGET (entry),
              { .key = [state] (guint code, GdkModifierType)
                  { return state->key (code); },
                .capture = true });
}
}
