/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "codecs/input.h"
#include "tests/unit/DESK/steps.h"
#include "tests/unit/INPUT/fixtures.h"
#include "tests/unit/support/edits.h"
#include "tests/unit/support/gtk_x11.h"
#include "tests/unit/support/press.h"
#include "tests/unit/support/profile.h"
#include "ui/gui/guides.hpp"
#include "ui/libs/file_jobs.hpp"
#include "ui/views/inspection.hpp"
#include "ui/views/preview.hpp"
#include <algorithm>

#include <format>
#include <fstream>
#include <latch>
using namespace dt;
using namespace dt::cases;

namespace fs = std::filesystem;

static std::string
_at (desk &d, GtkWidget *widget)
{
  auto *host = GTK_WIDGET (d.window ());
  auto *pane = gtk_widget_get_ancestor (widget, GTK_TYPE_SCROLLED_WINDOW);
  graphene_rect_t r;
  gtk_test_widget_wait_for_draw (widget);
  // scroll_to_header can move a newly expanded module on the next frame
  wait (
      [&]
        {
          check (gtk_widget_compute_bounds (widget, host, &r));
          if (!pane)
            return true;
          graphene_rect_t box;
          check (gtk_widget_compute_bounds (pane, host, &box));
          const auto center = r.origin.y + .5 * r.size.height - box.origin.y;
          if (center >= 0 && center < box.size.height)
            return true;
          auto *scroll = gtk_scrolled_window_get_vadjustment (
              GTK_SCROLLED_WINDOW (pane));
          gtk_adjustment_set_value (scroll, gtk_adjustment_get_value (scroll)
                                                + center
                                                - .5 * box.size.height);
          gtk_test_widget_wait_for_draw (widget);
          return false;
        });
  const auto scale = gtk_widget_get_scale_factor (widget);
  return std::format ("mousemove --window %1 {} {} ",
                      int ((r.origin.x + r.size.width / 2) * scale),
                      int ((r.origin.y + r.size.height / 2) * scale));
}

static void
_wait (desk &d)
{
  wait ([&] { return !d.busy (); });
}

static void
_block (desk &d, auto run)
{
  std::latch ready{ 3 }, release{ 1 }, done{ 3 };
  for (int i = 0; i < 3; ++i)
    check (d.workers ()
               .submit (
                   [&] (std::stop_token)
                     {
                       ready.count_down ();
                       release.wait ();
                       done.count_down ();
                       return 0;
                     })
               .has_value ());
  ready.wait ();
  run ();
  release.count_down ();
  done.wait ();
  _wait (d);
}

static void
_gestures (desk &d)
{
  auto &room = *d.editor ();
  const auto image = room.current ();
  auto &editor = image->document.editor;
  check (d.run ("add_exposure"));
  _wait (d);
  const auto id = editor.current ()->stack.back ().id;
  auto *slider = room.exposure_slider (id);
  auto *track = bauhaus::track (slider);
  auto *spin = GTK_WIDGET (bauhaus::entry (slider));
  const auto position = _at (d, track);
  const auto ev = [&]
    {
      return editor.current ()
          ->stack.back ()
          .params.as<exposure_settings> ()
          .ev;
    };
  const auto start = editor.current ();
  const auto count = editor.revisions ().size ();
  const auto open = [&]
    {
      send (position + "click 3");
      wait ([&]
              { return editor.dragging () && gtk_widget_get_mapped (spin); });
    };
  open ();
  send ("key ctrl+s l 3 Escape");
  wait ([&] { return !editor.dragging (); });
  check (d.editor () == &room && !room.proofing ()
         && editor.current () == start
         && editor.revisions ().size () == count);

  for (bool delayed : { false, true })
    for (bool pause : { false, true })
      {
        const auto sequence = [&]
          {
            open ();
            send ("key 1 period 2 5 Return");
            wait ([&] { return !editor.dragging () && ev () == 1.25f; });
            check (editor.revisions ().size () == count + 1);
            const auto typed = editor.current ();
            if (!delayed)
              _wait (d);
            if (pause)
              {
                send ("mousemove 1260 950");
                run_for (10.5);
              }
            send (position + "click 4");
            wait ([&] { return ev () == 1.30f; });
            check (editor.revisions ().size () == count + 2);
            if (!delayed)
              _wait (d);
            send ("key ctrl+z");
            wait ([&] { return editor.current () == typed; });
            send ("key ctrl+y");
            wait ([&] { return ev () == 1.30f; });
            send ("key ctrl+z ctrl+z");
            wait ([&] { return editor.current () == start; });
          };
        if (delayed)
          _block (d, sequence);
        else
          sequence ();
        _wait (d);
        check (room.view ()->accepted ()->request->closure.root == start);
      }
}

static void
_patch (const fs::path &file)
{
  const auto t = create_tiff (file);
  TIFFSetField (t.get (), TIFFTAG_IMAGEWIDTH, 1);
  TIFFSetField (t.get (), TIFFTAG_IMAGELENGTH, 1);
  TIFFSetField (t.get (), TIFFTAG_PHOTOMETRIC, PHOTOMETRIC_RGB);
  TIFFSetField (t.get (), TIFFTAG_SAMPLEFORMAT, SAMPLEFORMAT_IEEEFP);
  TIFFSetField (t.get (), TIFFTAG_BITSPERSAMPLE, 32);
  TIFFSetField (t.get (), TIFFTAG_SAMPLESPERPIXEL, 3);
  TIFFSetField (t.get (), TIFFTAG_PLANARCONFIG, PLANARCONFIG_CONTIG);
  std::array<float, 3> patch{ 1.5f, .25f, .1f };
  check (TIFFWriteScanline (t.get (), patch.data (), 0) >= 0);
}

static void
_files (desk &d, const cases::profile &paths)
{
  auto &browse = d.browse ();
  const auto page = browse.page (0, 3);
  const auto folder = paths.home / "darktable_exported";
  fs::create_directory (folder);
  const auto occupied = folder / "a.jpg";
  std::ofstream (occupied) << "earlier";
  std::ofstream (paths.home / "blocked" / "darktable_exported") << "file";
  check (browse.select (page.cell (0))
         && browse.select (page.cell (2), selection_mode::toggle));
  check (d.run ("export"));
  check (browse.select (page.cell (1)));
  _wait (d);
  check (fs::file_size (occupied) == 7 && posted (d, "1 / 2 delivered")
         && posted (d, "failed - ") && !fs::exists (folder / "b.jpg"));
  const auto first = pinned_source::read (folder / "a_01.jpg");
  check (first.has_value ());
  const auto reference = decode_source (*first);
  check (reference.facts.full.width == 1);
  check (browse.hover (browse.page (0, 3).cell (0)));
  send ("key d");
  wait ([&] { return d.editor () && !d.busy () && d.editor ()->current (); });
  auto &room = *d.editor ();
  check (room.current ()->document.version ().id == page.cell (0).id);
  check (browse.hover (browse.page (0, 3).cell (1)));
  check (d.targets ().versions == std::vector{ page.cell (1).id }
         && d.run ("export"));
  check (browse.hover ({}));
  _wait (d);
  const auto other = pinned_source::read (folder / "b.jpg");
  check (other && decode_source (*other).facts.full.width == 3);
  const auto device
      = bind_target ({ DT_COLORSPACE_LIN_REC709, "",
                       DT_INTENT_RELATIVE_COLORIMETRIC, 0, 406 });
  d.set_monitor (device);
  room.set_proof (device);
  _wait (d);
  const auto frame = room.view ()->accepted ()->frame;
  check (frame->delivery.settings.type == DT_COLORSPACE_SRGB);
  // the output clips at 1 before the device limit of 2
  check (frame->pixels (0, 0, 0) == 1.f
         && std::abs (frame->pixels (0, 0, 1) - .25f) < 5e-5f);
  auto &settings = d.settings ();
  const auto color = settings.get (guide_color);
  const auto original = room.current ()->document.editor.current ();
  send ("key g ctrl+o o shift+o ctrl+b ctrl+shift+f");
  wait (
      [&]
        {
          return settings.get (show_guides)
                 && settings.get (guide_color) != color
                 && settings.get (inspection::gamut)
                 && settings.get (inspection::sensor)
                 && settings.get (inspection::assess) && settings.get (peaking)
                 && !d.busy ();
        });
  check (room.view ()->accepted ()->frame->warnings.has_value ());
  send ("key ctrl+e");
  wait ([&] { return !d.busy () && fs::exists (folder / "a_02.jpg"); });
  send ("key ctrl+g shift+o g ctrl+b ctrl+shift+f");
  wait (
      [&]
        {
          return !settings.get (show_guides)
                 && !settings.get (inspection::gamut)
                 && !settings.get (inspection::sensor)
                 && !settings.get (inspection::assess)
                 && !settings.get (peaking) && !d.busy ();
        });
  check (room.current ()->document.editor.current () == original
         && !room.view ()->accepted ()->frame->warnings);
  check (d.run ("proof") && d.run ("export"));
  _wait (d);
  check (d.run ("add_exposure"));
  _wait (d);
  auto &edits = room.current ()->document.editor;
  const auto accepted = edits.accepted ();
  auto *track
      = bauhaus::track (room.exposure_slider (accepted->stack.back ().id));
  const auto start = _at (d, track);
  graphene_rect_t track_bounds;
  auto *host = GTK_WIDGET (d.window ());
  check (gtk_widget_compute_bounds (track, host, &track_bounds));
  auto *hit = gtk_widget_pick (
      host, track_bounds.origin.x + .5 * track_bounds.size.width,
      track_bounds.origin.y + .5 * track_bounds.size.height, GTK_PICK_DEFAULT);
  check (hit && (hit == track || gtk_widget_is_ancestor (hit, track)));
  _block (
      d,
      [&]
        {
          send (start + "mousedown 1 mousemove_relative -- -35 0");
          wait (
              [&]
                { return edits.dragging () && edits.current () != accepted; });
          send ("key ctrl+e");
          wait ([&] { return d.jobs ().busy (); });
          send ("key Escape mouseup 1");
          wait ([&] { return !edits.dragging (); });
          check (edits.current () == accepted);
        });
  check (d.run ("undo"));
  _wait (d);
  for (const auto *file : { "a_02.jpg", "a_03.jpg", "a_04.jpg" })
    {
      const auto image = pinned_source::read (folder / file);
      check (image.has_value ());
      const auto decoded = decode_source (*image);
      for (int c = 0; c < 3; ++c)
        check (decoded.rgb () (0, 0, c) == reference.rgb () (0, 0, c));
    }
  check (d.show ("lighttable"));
  wait ([&] { return !d.editor (); });
  auto doc = document_session::open (d.store (), page.cell (0).id);
  auto image = *doc.editor.current ();
  image.output = device.settings;
  doc.editor.apply (cases::valid (image));
  check (doc.save (d.store (), d.events ()));
  check (d.open (page.cell (0).id));
  _wait (d);
  check (std::abs (d.editor ()->view ()->accepted ()->frame->pixels (0, 0, 0)
                   - 1.5f)
         < 5e-5f);
  fs::rename (folder, paths.home / "earlier-exports");
  send ("key ctrl+e");
  wait ([&] { return !d.busy () && posted (d, "0 / 1 delivered"); });
  check (!fs::exists (folder)
         && posted (
             d, "target peak above 203 nits needs a floating point format"));
}

static GtkWidget *
_proof_button (desk &d)
{
  return find (GTK_WIDGET (d.window ()),
               [] (GtkWidget *w)
                 {
                   const auto *tip = gtk_widget_get_tooltip_text (w);
                   return GTK_IS_TOGGLE_BUTTON (w) && tip
                          && std::strstr (tip, "softproofing");
                 });
}

static GtkWidget *
_popup (GtkWidget *button)
{
  return find (button, [] (GtkWidget *w)
                 { return GTK_IS_POPOVER (w) && gtk_widget_get_mapped (w); });
}

static GtkWidget *
_device_menu (GtkWidget *options)
{
  auto *menu
      = find (options, [] (GtkWidget *w) { return GTK_IS_MENU_BUTTON (w); });
  check (menu);
  return menu;
}

static void
_check_tooltip (GtkWidget *control, const char *text)
{
  check (control);
  const auto *tip = gtk_widget_get_tooltip_text (control);
  check (tip && std::strstr (tip, text));
}

static void
_warning_tooltips (desk &d)
{
  const auto check_options
      = [&] (const char *action, std::initializer_list<const char *> tips)
    {
      d.show_options (action);
      auto *window = GTK_WIDGET (d.window ());
      wait ([&] { return _popup (window); });
      auto *popup = GTK_POPOVER (_popup (window));
      auto *control
          = gtk_widget_get_first_child (gtk_popover_get_child (popup));
      for (const auto *tip : tips)
        {
          _check_tooltip (control, tip);
          control = gtk_widget_get_next_sibling (control);
        }
      send ("key Escape");
      wait ([&] { return !_popup (window); });
    };
  check_options ("rawoverexposed",
                 { "mark the clipped pixels", "mode = mark with solid color",
                   "1.0 - white level\n0.0 - black level" });
  check_options ("overexposed", { "too bright, too dark and too saturated",
                                  "in EV, relatively to white (0 EV)",
                                  "100% is peak medium luminance" });
}

static void
_choose (desk &d, const char *name)
{
  auto *options = _popup (_proof_button (d));
  gtk_menu_button_popup (GTK_MENU_BUTTON (_device_menu (options)));
  wait ([&] { return button (options, name); });
  click (options, name);
  _wait (d);
}

static GtkWidget *
_toggle (GtkWidget *options, const char *name)
{
  return find (options,
               [name] (GtkWidget *w)
                 {
                   return GTK_IS_CHECK_BUTTON (w)
                          && !g_strcmp0 (name, gtk_check_button_get_label (
                                                   GTK_CHECK_BUTTON (w)));
                 });
}

static void
_profiles (desk &d)
{
  auto &room = *d.editor ();
  auto *control = _proof_button (d);
  send (_at (d, control) + "click 3 mousemove 480 410");
  wait ([&] { return _popup (control); });
  auto *options = _popup (control);
  auto *intent = GTK_DROP_DOWN (
      find (options, [] (GtkWidget *w) { return GTK_IS_DROP_DOWN (w); }));
  auto *bpc = _toggle (options, "black point compensation");
  auto *paper = _toggle (options, "simulate paper");
  auto *peak
      = find (options, [] (GtkWidget *w)
                { return gtk_widget_has_css_class (w, "bauhaus-slider"); });
  check (intent && bpc && paper && peak);
  check (!gtk_widget_get_mapped (paper) && gtk_widget_get_mapped (peak));
  _check_tooltip (GTK_WIDGET (intent), "image to the softproof profile");
  _check_tooltip (paper, "paper white and black");
  _check_tooltip (peak, "203 nits - SDR white");
  auto *menu = _device_menu (options);
  const auto device = [&] { return d.settings ().text ("proof", "device"); };
  const auto prior = device ();
  const bool enabled = room.proofing ();
  gtk_menu_button_popup (GTK_MENU_BUTTON (menu));
  wait ([&] { return _popup (menu); });
  check (device () == prior && room.proofing () == enabled);
  send ("key Home Down");
  wait ([&] { return device () == std::to_string (DT_COLORSPACE_ADOBERGB); });
  send ("key End");
  wait ([&] { return gtk_widget_get_mapped (bpc); });
  check (room.proofing () && _popup (menu));
  send ("key Escape");
  wait ([&] { return !_popup (menu); });
  check (room.proofing () && gtk_widget_get_mapped (bpc));

  gtk_menu_button_popup (GTK_MENU_BUTTON (menu));
  wait ([&] { return _popup (menu); });
  send ("key Home End Return");
  wait ([&] { return !_popup (menu) && gtk_widget_get_mapped (bpc); });
  _wait (d);
  check (room.proofing () && !gtk_widget_get_mapped (peak));
  check (gtk_drop_down_get_selected (intent) == DT_INTENT_RELATIVE_COLORIMETRIC
         && gtk_check_button_get_active (GTK_CHECK_BUTTON (bpc))
         && !gtk_check_button_get_active (GTK_CHECK_BUTTON (paper)));
  check (d.run ("proof") && !room.proofing ());
  gtk_check_button_set_active (GTK_CHECK_BUTTON (paper), true);
  _wait (d);
  check (room.proofing () && room.view ()->accepted ()->frame->display->paper);
  gtk_drop_down_set_selected (intent, DT_INTENT_PERCEPTUAL);
  check (!gtk_widget_get_visible (bpc));
  _choose (d, "sRGB (web-safe)");
  const auto display = room.view ()->accepted ()->frame->display;
  check (!display->paper && display->proof->settings.peak == 406
         && !gtk_widget_get_mapped (paper));
  _choose (d, "press.icc");
  check (gtk_drop_down_get_selected (intent) == DT_INTENT_PERCEPTUAL
         && !gtk_widget_get_visible (bpc)
         && room.view ()->accepted ()->frame->display->paper);
  gtk_drop_down_set_selected (intent, DT_INTENT_RELATIVE_COLORIMETRIC);
  check (gtk_widget_get_visible (bpc)
         && gtk_check_button_get_active (GTK_CHECK_BUTTON (bpc)));
  gtk_check_button_set_active (GTK_CHECK_BUTTON (bpc), false);
  _wait (d);
  check (!room.view ()->accepted ()->frame->display->proof->settings.bpc);
  send ("key Escape");
  wait ([&] { return !_popup (control); });
}

static void
_restart (GtkApplication *app, const cases::profile &paths,
          dt_colorspaces_color_profile_type_t expected)
{
  cases::desktop d (app, paths.database);
  check (d.open (d.browse ().page (0, 1).cell (0).id));
  _wait (d);
  check (!d.editor ()->proofing () && d.run ("proof"));
  _wait (d);
  if (expected == DT_COLORSPACE_NONE)
    {
      check (posted (d, "softproof profile unavailable")
             && _popup (_proof_button (d)) && !d.editor ()->proofing ());
      _choose (d, "sRGB (web-safe)");
      const auto proof
          = d.editor ()->view ()->accepted ()->frame->display->proof;
      check (proof && proof->settings.type == DT_COLORSPACE_SRGB
             && proof->settings.peak == 406);
      return;
    }
  const auto display = d.editor ()->view ()->accepted ()->frame->display;
  if (expected == DT_COLORSPACE_SRGB)
    {
      check (display->proof
             && display->proof->settings.type == DT_COLORSPACE_SRGB
             && display->proof->settings.peak == 406);
      return;
    }
  check (display->proof && display->proof->device == device_kind::printer
         && !display->paper && !display->proof->settings.bpc);
}

static void
_keys (desk &d)
{
  auto &room = *d.editor ();
  const auto page = d.browse ().page (0, 2);
  check (gtk_widget_grab_focus (room.canvas ()));
  send ("key space");
  wait (
      [&]
        {
          return room.current ()
                 && room.current ()->document.version ().id == page.cell (1).id
                 && !d.busy ();
        });
  check (d.run ("add_exposure"));
  _wait (d);
  const auto image = room.current ();
  const auto id = image->document.editor.current ()->stack.back ().id;
  auto *slider = room.exposure_slider (id);
  auto *entry = bauhaus::entry (slider);
  const auto initial = gtk_spin_button_get_value (entry);
  gtk_spin_button_set_value (entry, initial + .5);
  check (gtk_widget_grab_focus (bauhaus::track (slider)));
  send ("key BackSpace");
  wait (
      [&]
        {
          return room.current () != image
                 || gtk_spin_button_get_value (entry) == initial;
        });
  check (room.current () == image);
  check (gtk_widget_grab_focus (room.canvas ()));
  send ("key BackSpace");
  wait (
      [&]
        {
          return room.current ()
                 && room.current ()->document.version ().id == page.cell (0).id
                 && !d.busy ();
        });
}

static void
_secondary (desk &d)
{
  auto &room = *d.editor ();
  check (room.proofing () && d.run ("second_window"));
  _wait (d);
  const auto other = room.window (true);
  send ("search --onlyvisible --name '^second preview$' windowfocus --sync");
  wait ([&] { return gtk_window_is_active (other); });
  const auto key = [&] (const char *name)
    {
      int status;
      check (gtk_window_is_active (other));
      check (g_spawn_command_line_sync (
                 std::format ("xdotool key {}", name).c_str (), nullptr,
                 nullptr, &status, nullptr)
             && !status);
    };
  key ("ctrl+s");
  wait ([&] { return !room.proofing (); });
  _wait (d);
  key ("alt+b");
  wait (
      [&]
        {
          return d.settings ().text ("second_window", "color_assessment")
                 == "1";
        });
  key ("ctrl+s");
  wait ([&] { return room.proofing () && !d.busy (); });
  check (room.view (true)->accepted ()->frame->display->paper);
  key ("l");
  wait ([&] { return d.view () == "lighttable"; });
  check (d.show ("darkroom"));
  _wait (d);
  auto *preview = d.editor ()->window (true);
  check (preview && gtk_widget_get_visible (GTK_WIDGET (preview))
         && d.editor ()->proofing ()
         && d.editor ()->view (true)->accepted ()->frame->display->paper);
  gtk_window_close (preview);
  check (d.show ("lighttable") && d.show ("darkroom"));
  _wait (d);
  check (!d.editor ()->window (true));
}

static void
_proof (desk &d)
{
  auto &room = *d.editor ();
  auto &editor = room.current ()->document.editor;
  const auto original = editor.current ();
  const auto screen = room.view ()->accepted ();
  auto *button = _proof_button (d);
  const auto popup = [&] { return _popup (button); };
  send ("key ctrl+s");
  wait ([&] { return popup (); });
  check (!room.proofing ()
         && !gtk_toggle_button_get_active (GTK_TOGGLE_BUTTON (button)));
  auto *menu = _device_menu (popup ());
  gtk_menu_button_popup (GTK_MENU_BUTTON (menu));
  wait ([&] { return _popup (menu); });
  check (!room.proofing () && d.settings ().text ("proof", "device").empty ());
  send ("key Escape");
  wait ([&] { return !_popup (menu); });
  check (popup () && !room.proofing ());
  send ("key Escape");
  wait ([&] { return !popup (); });
  send (_at (d, button) + "click 1 mousemove 300 420");
  wait ([&] { return popup (); });
  _choose (d, "sRGB (web-safe)");
  const auto simulated = room.view ()->accepted ();
  check (simulated->frame->display->proof.has_value ());
  check (simulated->frame->pixels (0, 0, 0) == 1.f
         && std::abs (simulated->frame->pixels (0, 0, 1) - .25f) < 5e-5f);
  check (!room.window (true));
  check (simulated->frame->delivery == screen->frame->delivery
         && simulated->frame->display->proof->settings.type
                == DT_COLORSPACE_SRGB);
  check (gtk_toggle_button_get_active (GTK_TOGGLE_BUTTON (button)));
  auto *peak
      = find (popup (), [] (GtkWidget *w)
                { return gtk_widget_has_css_class (w, "bauhaus-slider"); });
  check (peak && simulated->frame->display->proof->settings.peak == 203);
  gtk_spin_button_set_value (bauhaus::entry (peak), 406);
  _wait (d);
  check (std::abs (room.view ()->accepted ()->frame->pixels (0, 0, 0) - 1.5f)
         < 5e-5f);
  _choose (d, "linear Rec2020 RGB");
  check (room.view ()->accepted ()->frame->display->proof->settings.peak
         == 203);
  check (room.view ()->accepted ()->frame->display->proof->settings.type
         == DT_COLORSPACE_LIN_REC2020);
  send ("key ctrl+s");
  wait ([&] { return !room.proofing () && popup (); });
  send ("key Escape");
  wait ([&] { return !popup (); });
  send (_at (d, button) + "click 1 mousemove 300 420");
  wait ([&] { return room.proofing () && !d.busy (); });
  check (room.view ()->accepted ()->frame->display->proof->settings.type
         == DT_COLORSPACE_LIN_REC2020);
  check (d.run ("second_window"));
  _wait (d);
  const auto other = room.view (true)->accepted ();
  check (other
         && other->frame->display->proof
                == room.view ()->accepted ()->frame->display->proof);
  const auto secondary = room.view (true);
  auto *preview = room.canvas (true);
  gtk_test_widget_wait_for_draw (preview);
  const auto scale = canvas_mapping (preview)->scale;
  check (d.run ("second_assessment")
         && canvas_mapping (preview)->scale < scale);
  check (d.run ("second_assessment")
         && canvas_mapping (preview)->scale == scale);
  _block (d,
          [&]
            {
              check (d.run ("proof"));
              room.set_proof (bind_target (
                  { DT_COLORSPACE_SRGB, "", DT_INTENT_PERCEPTUAL, 0, 203 }));
              run_for (.05);
              check (room.busy () && d.run ("proof"));
            });
  check (!room.view ()->accepted ()->frame->display->proof
         && room.view (true) == secondary
         && !secondary->accepted ()->frame->display->proof
         && secondary->accepted ()->frame->display->monitor
                == other->frame->display->monitor);
  check (editor.current () == original && !room.current ()->document.dirty ()
         && !editor.undo ());
  check (d.run ("second_window")
         && !gtk_widget_get_visible (GTK_WIDGET (room.window (true))));
  send ("windowfocus --sync");
  wait ([&] { return gtk_window_is_active (d.window ()); });
  send (_at (d, button) + "click 3 mousemove 480 410");
  wait ([&] { return popup (); });
  auto retained = gtk::hold (popup ());
  auto prior = gtk::hold (
      find (retained.get (),
            [] (GtkWidget *w)
              {
                return GTK_IS_BUTTON (w)
                       && !g_strcmp0 ("sRGB (web-safe)",
                                      gtk_button_get_label (GTK_BUTTON (w)));
              }));
  check (prior != nullptr);
  const auto rebuild
      = d.actions ().add ({ "test", "test", [] (const action_call &) {} });
  check (!gtk_widget_get_parent (retained.get ()));
  g_signal_emit_by_name (prior.get (), "clicked");
  check (d.settings ().text ("proof", "device")
         == std::to_string (DT_COLORSPACE_LIN_REC2020));
}

static void
_bindings (desk &d)
{
  auto &actions = d.actions ();
  const auto match = [&] (guint key, GdkModifierType mods = {})
    { return actions.match ({ key, mods }, d.view ()); };
  check (!match (GDK_KEY_o) && !match (GDK_KEY_o, GDK_CONTROL_MASK)
         && !match (GDK_KEY_s, GDK_CONTROL_MASK));
  check (match (GDK_KEY_F1) && match (GDK_KEY_F1)->name == "label/0");
  check (match (GDK_KEY_i, GdkModifierType (GDK_SHIFT_MASK | GDK_CONTROL_MASK))
             ->name
         == "import/copy");
  check (match (GDK_KEY_Return)->name == "select");
  int calls = 0;
  const auto local = actions.add ({ "local",
                                    "local",
                                    [&] (const action_call &) { ++calls; },
                                    { "lighttable" },
                                    { { GDK_KEY_d } } });
  send ("windowfocus --sync key d");
  wait ([&] { return calls == 1; });
  check (!d.editor ());
  check (d.browse ().select (d.browse ().page (0, 1).cell (0)));
  check (d.panels ().reveal ("tagging"));
  auto *panel = d.panels ().widget ("tagging");
  wait ([&] { return gtk_widget_get_mapped (panel); });
  auto *entry = find (panel, [] (GtkWidget *w) { return GTK_IS_ENTRY (w); });
  check (entry && gtk_widget_grab_focus (entry));
  send ("key d l 1 ctrl+s");
  wait (
      [&]
        {
          return std::string_view (
                     gtk_editable_get_text (GTK_EDITABLE (entry)))
                 == "dl1";
        });
  check (calls == 1 && !d.editor ());
  send ("key Tab");
  wait (
      [&]
        {
          return !gtk_widget_is_ancestor (gtk_window_get_focus (d.window ()),
                                          entry);
        });
  check (!window ("collapsing panels"));
  gtk_widget_grab_focus (d.table ()->widget ());
  send ("key ctrl+shift+i");
  wait ([] { return window ("import base directory"); });
  click (GTK_WIDGET (window ("import base directory")), "understood & done");
  wait ([] { return window ("copy & import"); });
  send ("search --onlyvisible --name '^copy & import$' windowfocus --sync key "
        "d ctrl+s");
  run_for (.1);
  check (calls == 1 && !d.editor ());
  auto *dialog = GTK_WIDGET (window ("copy & import"));
  click (dialog, "select none");
  check (!gtk_widget_get_sensitive (button (dialog, "copy & import"))
         && d.browse ().size () == 3);
  click (dialog, "cancel");
  send ("windowfocus --sync");
  wait ([&] { return gtk_window_is_active (d.window ()); });
}

int
main ()
{
  cases::profile paths;
  g_log_set_writer_func (cases::popup_log, nullptr, nullptr);
  g_set_application_name ("darktable");
  auto *app = gtk_application_new ("org.darktable.test.interactions",
                                   G_APPLICATION_NON_UNIQUE);
  check (g_application_register (G_APPLICATION (app), nullptr, nullptr));
  const auto press_file
      = paths.config / "darktable" / "color" / "out" / "press.icc";
  fs::create_directories (press_file.parent_path ());
  const auto profile = cases::press (true);
  {
    std::ofstream stream (press_file, std::ios::binary);
    std::ranges::copy (profile.bytes (),
                       std::ostreambuf_iterator<char> (stream));
    check (stream.good ());
  }
  {
    cases::desktop d (app, paths.database);
    const auto a = paths.home / "a.tif", b = paths.home / "b.tif";
    _patch (a);
    write_chart (b, 6);
    fs::create_directory (paths.home / "blocked");
    const auto c = paths.home / "blocked" / "c.tif";
    write_chart (c, 3);
    import_files (d, { a, b, c });
    _wait (d);
    _bindings (d);
    _files (d, paths);
    _keys (d);
    _warning_tooltips (d);
    _proof (d);
    _profiles (d);
    _secondary (d);
    check (d.run ("proof"));
    send ("windowfocus --sync");
    _wait (d);
    _gestures (d);
  }
  _restart (app, paths, DT_COLORSPACE_FILE);
  fs::remove (press_file);
  fs::create_symlink ("missing.icc", press_file);
  _restart (app, paths, DT_COLORSPACE_NONE);
  fs::remove (press_file);
  fs::remove (press_file.parent_path ());
  std::ofstream (press_file.parent_path ()) << "not a directory";
  _restart (app, paths, DT_COLORSPACE_SRGB);
  g_object_unref (app);
}
