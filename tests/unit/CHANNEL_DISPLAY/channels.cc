/*
    This file is part of darktable,
    Copyright (C) 2027 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ops/exposure/settings.h"
#include "runtime/frame_output.h"
#include "tests/unit/DESK/steps.h"
#include "tests/unit/INPUT/fixtures.h"
#include "tests/unit/support/edits.h"
#include "tests/unit/support/profile.h"
#include "ui/views/inspection.hpp"

#include <array>
#include <cmath>
#include <format>

using namespace dt;
using namespace dt::cases;

namespace
{
constexpr instance_id exposure{ 15 };
constexpr mask_id mask_group_id{ 1 }, red_band_id{ 2 };

std::shared_ptr<const view_frame>
_displayed (desktop &d)
{
  wait (
      [&]
        {
          auto *room = d.editor ();
          return room && room->view () && room->view ()->accepted ()
                 && gtk_widget_get_mapped (room->canvas ()) && !d.busy ();
        });
  return d.editor ()->view ()->accepted ();
}

GtkDropDown *
_preference (desktop &d, unsigned selected)
{
  check (d.run ("preferences"));
  wait ([] { return window ("preferences"); });
  auto *dialog = GTK_WIDGET (window ("preferences"));
  auto *label = find (dialog,
                      [] (GtkWidget *w)
                        {
                          return GTK_IS_LABEL (w)
                                 && !g_strcmp0 (
                                     gtk_label_get_text (GTK_LABEL (w)),
                                     "display of individual color channels");
                        });
  if (!label)
    g_error ("missing preference: display of individual color channels");
  auto *box
      = GTK_DROP_DOWN (gtk_label_get_mnemonic_widget (GTK_LABEL (label)));
  auto *model = gtk_drop_down_get_model (box);
  check (GTK_IS_STRING_LIST (model) && g_list_model_get_n_items (model) == 2);
  check (std::string_view (
             gtk_string_list_get_string (GTK_STRING_LIST (model), 0))
             == "false color"
         && std::string_view (
                gtk_string_list_get_string (GTK_STRING_LIST (model), 1))
                == "grayscale");
  check (gtk_drop_down_get_selected (box) == selected);
  return box;
}

void
_choose (desktop &d, unsigned current, unsigned next)
{
  gtk_drop_down_set_selected (_preference (d, current), next);
  click (GTK_WIDGET (window ("preferences")), "apply");
  wait ([] { return !window ("preferences"); });
}

GtkWidget *
_red_control (desktop &d)
{
  return find (GTK_WIDGET (d.window ()),
               [] (GtkWidget *w)
                 {
                   return gtk_widget_get_mapped (w)
                          && !g_strcmp0 (gtk_widget_get_name (w),
                                         "mask-channel-R");
                 });
}

void
_show_controls (desktop &d)
{
  auto *root = GTK_WIDGET (d.window ());
  const auto scale = gtk_widget_get_scale_factor (root);
  send (std::format ("windowsize %1 {} {}", 1240 * scale, 930 * scale));
  wait ([&] { return gtk_widget_get_height (root) >= 900; });
  auto &panels = *d.editor ()->panels ();
  check (panels.focus (exposure));
  panels.show (panel_page::masks);
  wait ([&] { return _red_control (d); });
}

void
_toggle_red (desktop &d)
{
  auto *root = GTK_WIDGET (d.window ());
  auto *control = _red_control (d);
  check (control && gtk_widget_grab_focus (control));
  gtk_test_widget_wait_for_draw (control);
  float x, y;
  wait (
      [&]
        {
          graphene_rect_t bounds;
          check (gtk_widget_compute_bounds (control, root, &bounds));
          x = bounds.origin.x + bounds.size.width / 2;
          y = bounds.origin.y + bounds.size.height / 2;
          auto *hit = gtk_widget_pick (root, x, y, GTK_PICK_DEFAULT);
          return hit
                 && (hit == control || gtk_widget_is_ancestor (hit, control));
        });
  const auto scale = gtk_widget_get_scale_factor (root);
  send (std::format (
      "windowfocus --sync mousemove --window %1 {} {} keydown Shift_L click 1 "
      "keyup Shift_L",
      std::lround (scale * x), std::lround (scale * y)));
}

std::array<unsigned char, 4>
_canvas_pixel (GtkWidget *canvas, int x, int y)
{
  gtk_test_widget_wait_for_draw (canvas);
  const auto map = canvas_mapping (canvas).value ();
  const auto point = map.forward ({ double (x), double (y) });
  auto *snapshot = gtk_snapshot_new ();
  GTK_WIDGET_GET_CLASS (canvas)->snapshot (canvas, snapshot);
  g_autoptr (GskRenderNode) node = gtk_snapshot_free_to_node (snapshot);
  check (node);
  const auto area
      = GRAPHENE_RECT_INIT (float (point.x), float (point.y), 1, 1);
  auto *renderer = gtk_native_get_renderer (gtk_widget_get_native (canvas));
  g_autoptr (GdkTexture) texture
      = gsk_renderer_render_texture (renderer, node, &area);
  check (gdk_texture_get_width (texture) == 1
         && gdk_texture_get_height (texture) == 1);
  auto *download = gdk_texture_downloader_new (texture);
  gdk_texture_downloader_set_format (download, GDK_MEMORY_R8G8B8A8);
  std::array<unsigned char, 4> pixel;
  gdk_texture_downloader_download_into (download, pixel.data (),
                                        pixel.size ());
  gdk_texture_downloader_free (download);
  return pixel;
}

void
_channel (desktop &d, bool color)
{
  wait (
      [&]
        {
          const auto &frame = d.editor ()->view ()->accepted ();
          return frame->request->options.channel
                 && frame->request->options.false_color == color && !d.busy ();
        });
  const auto display = _displayed (d);
  check (display->request->options.channel
         == channel_view{ exposure, guide::input, mask_channel::red });
  const auto &codes = display->frame->monitor_codes.value ();
  const auto &band = display->frame->channel.value ();
  constexpr int x = 3, y = 0;
  const auto v = band (x, y);
  check (v > .1f && v < .9f);
  const auto gray = 1.055f * std::pow (v, 1.f / 2.4f) - .055f;
  const auto canvas = d.editor ()->canvas ();
  const auto pixel = _canvas_pixel (canvas, x, y);
  for (int c = 0; c < 3; ++c)
    {
      const auto expected = color && c != 0 ? 0.f : gray;
      check (std::abs (codes (x, y, c) - expected) < .00002f);
      check (std::abs (float (pixel[c]) - 255.f * expected) <= 2.f);
    }
  check (pixel[3] == 255);
  g_print ("%dx red preview %s, canvas rgb %u %u %u\n",
           gtk_widget_get_scale_factor (canvas),
           color ? "false color" : "grayscale", unsigned (pixel[0]),
           unsigned (pixel[1]), unsigned (pixel[2]));
}

void
_same_codes (const image_buffer &a, const image_buffer &b)
{
  const auto at = a.bounds ();
  check (at == b.bounds ());
  for (int y = at.y; y < at.y + at.height; ++y)
    for (int x = at.x; x < at.x + at.width; ++x)
      for (int c = 0; c < 4; ++c)
        check (a (x, y, c) == b (x, y, c));
}
}

int
main ()
{
  profile paths;
  g_set_application_name ("darktable");
  g_autoptr (GtkApplication) app = gtk_application_new (
      "org.darktable.test.channel-display", G_APPLICATION_NON_UNIQUE);
  check (g_application_register (G_APPLICATION (app), nullptr, nullptr));
  const auto config = paths.config / "desktop-gtk4.ini";
  const auto photo = paths.home / "channels.tif";
  const auto raw = paths.home / "warning.dng";
  write_chart (photo, 1, false);
  write_bayer (raw);

  version_id photo_id{}, raw_id{};
  edit saved_edit;
  {
    desktop d (app, paths.database, config);
    // test the missing preference on a fresh profile before opening an image
    _choose (d, 0, 0);

    photo_id = import_source (d.store (), d.events (), photo);
    raw_id = import_source (d.store (), d.events (), raw);
    auto saved = document_session::open (d.store (), photo_id);
    auto value = *saved.editor.current ();
    value.working = DT_COLORSPACE_LIN_REC709;
    value.stack = { { exposure, exposure_settings{}, true, mask_group_id } };
    parametric red;
    red.component = mask_channel::red;
    value.masks
        = { { mask_group_id,
              { exposure,
                mask_group{ { red_band_id, DT_MASKS_COMBINE_MAXIMUM } } } },
            { red_band_id, { exposure, red } } };
    saved.editor.apply (cases::valid (value));
    check (saved.save (d.store (), d.events ()));
    saved_edit = *saved.editor.current ();

    wait ([&] { return d.browse ().size () == 2 && !d.busy (); });
    check (d.open (photo_id));
    const auto photo_before = _displayed (d);
    check (!photo_before->frame->channel
           && !photo_before->frame->mask_displayed);
    _show_controls (d);
    _toggle_red (d);
    _channel (d, true);
    const auto &editor = d.editor ()->current ()->document.editor;
    const auto revision = editor.accepted ();
    const auto count = editor.revisions ().size ();

    _choose (d, 0, 1);
    _channel (d, false);
    _choose (d, 1, 0);
    _channel (d, true);
    _choose (d, 0, 1);
    _channel (d, false);
    _toggle_red (d);
    wait ([&] { return !d.editor ()->view ()->accepted ()->frame->channel; });
    const auto photo_after = _displayed (d);
    check (!photo_after->frame->mask_displayed);
    _same_codes (encode_frame (*photo_before->frame),
                 encode_frame (*photo_after->frame));
    check (editor.accepted () == revision
           && editor.revisions ().size () == count);

    check (d.open (raw_id));
    wait (
        [&]
          {
            return d.editor () && d.editor ()->current ()
                   && d.editor ()->current ()->document.version ().id
                          == raw_id;
          });
    const auto raw_before = _displayed (d);
    check (!raw_before->frame->warnings);
    d.change_settings ([] (settings_store &s)
                         { s.set (inspection::threshold, .01); });
    check (d.run ("rawoverexposed"));
    const auto warned = _displayed (d);
    check (warned->frame->warnings && warned->request->options.raw);
    _choose (d, 1, 0);
    const auto warned_color = _displayed (d);
    check (warned_color->request->options.raw == warned->request->options.raw);
    _same_codes (*warned_color->frame->warnings, *warned->frame->warnings);
    _choose (d, 0, 1);
    const auto warned_gray = _displayed (d);
    _same_codes (*warned_gray->frame->warnings, *warned->frame->warnings);
    check (d.run ("rawoverexposed"));
    _same_codes (encode_frame (*raw_before->frame),
                 encode_frame (*_displayed (d)->frame));
  }
  {
    desktop reopened (app, paths.database, config);
    _choose (reopened, 1, 1);
    wait ([&]
            { return reopened.browse ().size () == 2 && !reopened.busy (); });
    check (reopened.open (photo_id));
    check (!_displayed (reopened)->frame->channel);
    check (*reopened.editor ()->current ()->document.editor.accepted ()
           == saved_edit);
    _show_controls (reopened);
    _toggle_red (reopened);
    _channel (reopened, false);
  }
}
