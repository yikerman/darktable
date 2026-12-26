/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "catalog/activity.h"
#include "codecs/icc.h"
#include "codecs/input.h"
#include "ops/exposure/settings.h"
#include "session/cups_print.hpp"
#include "session/prepare_import.h"
#include "tests/unit/INPUT/fixtures.h"
#include "tests/unit/support/edits.h"
#include "tests/unit/support/press.h"
#include "tests/unit/support/profile.h"

#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <source_location>
#include <thread>

using namespace dt;
using namespace dt::printing;

static void
_check (bool ok, std::source_location at = std::source_location::current ())
{
  if (!ok)
    {
      std::fprintf (stderr, "print check at line %d\n", int (at.line ()));
      std::abort ();
    }
}

static bool
_rejects (auto action)
{
  try
    {
      action ();
    }
  catch (const std::invalid_argument &)
    {
      return true;
    }
  return false;
}

static bool
_near (double x, double y)
{
  return std::abs (x - y) < .0001;
}

static void
_geometry ()
{
  const page portrait{
    { "paper", 100, 200, { 2, 3, 4, 5 } }, false, { 1, 2, 10, 20 }, 72
  };
  const auto a = measure (portrait);
  _check (a.width == 100 && a.height == 200 && a.limited
          && a.printable == rect{ 20, 2, 77, 188 });
  auto p = portrait;
  p.landscape = true;
  const auto b = measure (p);
  _check (b.width == 200 && b.height == 100 && b.limited
          && b.printable == rect{ 20, 3, 176, 87 });
  p.inset.left = 199;
  _check (_rejects ([&] { measure (p); }));
  _check (_rejects ([&] { physical (a, { .9, .2, .5, .8 }); }));
  const geometry square{ 100, 100, { 0, 0, 100, 100 }, false };
  for (int i = 0; i < 9; ++i)
    {
      box item{ {}, { 0, 0, 1, 1 }, alignment (i) };
      auto framed = place (square, item, { 41, 25, 4, 2 });
      _check (framed.clip == square.printable
              && framed.image == rect{ 0, 25. * (i / 3), 100, 50 });
      item.fill = true;
      framed = place (square, item, { 41, 25, 4, 2 });
      _check (framed.clip == square.printable
              && framed.image == rect{ -50. * (i % 3), 0, 200, 100 });
    }
  const auto grid = arrange (std::array<version_info, 6>{}, b);
  _check (grid.size () == 6 && _near (grid[0].area.width, 1. / 3)
          && _near (grid[3].area.y, .5));
}

static void
_papers ()
{
  // 4x6 inch, once with a border and once without, beside a sheet with a
  // single variant
  const stock framed{
    "na_index-4x6_4x6in", 101.6, 152.4, { 3, 4, 5, 6 }, "4x6"
  };
  auto bleed = framed;
  bleed.hardware = {};
  const stock single{ "iso_a4_210x297mm", 210, 297, { 3, 3, 3, 3 }, "A4" };
  printer device{ "queue",
                  { framed, bleed, single },
                  { { "glossy", "Glossy" } } };
  layout plan;
  plan.setup.paper = bleed;
  plan.setup.landscape = true;
  auto t = make_ticket (device, plan, { "glossy", "title", true }).options;
  _check (!t.contains ("media") && t.at ("Borderless") == "true"
          && t.at ("landscape") == "true");
  _check (
      t.at ("media-col")
      == "{media-size={x-dimension=10160 y-dimension=15240} media-top-margin=0"
         " media-right-margin=0 media-bottom-margin=0 media-left-margin=0 "
         "media-type=glossy}");
  plan.setup.paper = framed;
  t = make_ticket (device, plan, {}).options;
  _check (t.at ("media-col")
          == "{media-size={x-dimension=10160 y-dimension=15240} "
             "media-top-margin=300"
             " media-right-margin=400 media-bottom-margin=500 "
             "media-left-margin=600}");
  _check (!t.contains ("Borderless") && !t.contains ("landscape")
          && !t.contains ("media-type"));
  plan.setup.paper = single;
  device.media_option = "CNIJMediaType";
  t = make_ticket (device, plan, { "glossy" }).options;
  _check (t.at ("media") == single.name && !t.contains ("media-col")
          && t.at ("CNIJMediaType") == "glossy");
  plan.setup.paper.width = 200;
  _check (_rejects ([&] { make_ticket (device, plan, {}); }));
}

static bound_target
_printer (const pinned_asset &profile)
{
  return bind_target ({ DT_COLORSPACE_FILE, "print.icc",
                        DT_INTENT_RELATIVE_COLORIMETRIC, 1, 203 },
                      profile);
}

template <typename T>
static void
_color (const pinned_asset &press)
{
  constexpr auto depth = sizeof (T) == 1 ? precision::u8 : precision::u16;
  const auto linear
      = bind_target ({ DT_COLORSPACE_LIN_REC709, "",
                       DT_INTENT_RELATIVE_COLORIMETRIC, 0, 203 });
  const auto extent = pixel_rect{ 7, 13, 3, 1 };
  auto scene = image_buffer::allocate (
      extent, { color_model::rgb, channel_role::alpha });
  constexpr float values[]{ -2.f, 10.f, .9f, 0.f, 0.f,  1.f,
                            0.f,  .5f,  1.f, 0.f, .25f, 1.f };
  for (int i = 0; i < 12; ++i)
    scene (7 + i / 4, 13, i % 4) = values[i];
  const pinned_source source (
      { reinterpret_cast<const std::uint8_t *> (values), sizeof (values) });
  edit image{};
  image.working = DT_COLORSPACE_LIN_REC709;
  image.source = source.id ();
  revision_resources inputs;
  inputs.originals.emplace (source.id (), source);
  render_options options{ extent };
  options.depth = depth;
  auto req = capture_request (cases::valid (image), inputs, options, linear);
  const color_settings driver{ linear, {}, depth };
  const auto rgb = print_pixels (*req, { scene, {} }, driver);
  const auto &pixels = std::get<sample_buffer<T>> (rgb.pixels);
  constexpr int full = std::numeric_limits<T>::max ();
  constexpr T expected[]{ full,           full, full,           full,
                          (full + 1) / 2, full, (full + 1) / 2, full,
                          full,           0,    (full + 1) / 4, full };
  for (int i = 0; i < 12; ++i)
    _check (expected[i] == pixels (7 + i / 4, 13, i % 4));
  const auto before = print_proof (*req, rgb, driver, linear);
  _check (before.pixels (7, 13, 3) == 1
          && _near (before.pixels (8, 13, 0), expected[4] / double (full)));

  for (const auto &output : { press, builtin_icc (DT_COLORSPACE_SRGB) })
    {
      color_settings colors{ linear, _printer (output), depth };
      const bool ink = colors.printer->model == color_model::cmyk;
      const auto codes = print_pixels (*req, { scene, {} }, colors);
      const auto &paper = std::get<sample_buffer<T>> (codes.pixels);
      _check (codes.icc->id () == output.id () && codes.depth == depth);
      _check (paper.format ().role
              == (ink ? channel_role::ink : channel_role::alpha));
      const auto original = icc::open (*rgb.icc), device = icc::open (output);
      const int source_type = sizeof (T) == 1 ? TYPE_RGBA_8 : TYPE_RGBA_16;
      const int out_type
          = ink ? (sizeof (T) == 1 ? TYPE_CMYK_8 : TYPE_CMYK_16) : source_type;
      auto transform = cmsCreateTransform (
          original.get (), source_type, device.get (), out_type,
          INTENT_RELATIVE_COLORIMETRIC,
          cmsFLAGS_NOCACHE | cmsFLAGS_BLACKPOINTCOMPENSATION
              | (ink ? 0 : cmsFLAGS_COPY_ALPHA));
      _check (transform);
      T sent[12]{};
      cmsDoTransform (transform, expected, sent, 3);
      cmsDeleteTransform (transform);
      for (int i = 0; i < 12; ++i)
        _check (paper (7 + i / 4, 13, i % 4) == sent[i]);
      for (bool simulate : { false, true })
        {
          if (simulate
              && cmsGetDeviceClass (device.get ()) != cmsSigOutputClass)
            continue;
          colors.paper = simulate;
          const auto frame = print_proof (*req, codes, colors, linear);
          auto reverse = cmsCreateTransform (
              device.get (), out_type, original.get (), TYPE_RGB_FLT,
              simulate ? INTENT_ABSOLUTE_COLORIMETRIC
                       : INTENT_RELATIVE_COLORIMETRIC,
              cmsFLAGS_NOCACHE
                  | (simulate ? 0 : cmsFLAGS_BLACKPOINTCOMPENSATION));
          _check (reverse);
          float measured[9]{};
          cmsDoTransform (reverse, sent, measured, 3);
          cmsDeleteTransform (reverse);
          for (int i = 0; i < 9; ++i)
            _check (_near (frame.pixels (7 + i / 3, 13, i % 3), measured[i]));
          _check (frame.pixels (7, 13, 3) == 1
                  && frame.pixels (9, 13, 3) == 1);
          const auto again = print_pixels (*req, { scene, {} }, colors);
          const auto &same = std::get<sample_buffer<T>> (again.pixels);
          for (int i = 0; i < 12; ++i)
            _check (same (7 + i / 4, 13, i % 4) == sent[i]);
        }
    }

  // a wide printer loses colors behind sRGB. the reverse and an equal gamut do
  // not
  const auto narrow = bind_target (
      { DT_COLORSPACE_SRGB, "", DT_INTENT_RELATIVE_COLORIMETRIC, 0, 203 });
  const auto wide = bind_target ({ DT_COLORSPACE_LIN_REC2020, "",
                                   DT_INTENT_RELATIVE_COLORIMETRIC, 0, 203 });
  _check (printer_exceeds (narrow,
                           _printer (builtin_icc (DT_COLORSPACE_ADOBERGB))));
  _check (
      !printer_exceeds (wide, _printer (builtin_icc (DT_COLORSPACE_SRGB))));
  _check (
      !printer_exceeds (narrow, _printer (builtin_icc (DT_COLORSPACE_SRGB)))
      && !printer_exceeds (narrow, _printer (press)));

  color_settings one_way{ linear, _printer (cases::press (false)), depth };
  const auto send = print_pixels (*req, { scene, {} }, one_way);
  _check (_rejects ([&] { print_proof (*req, send, one_way, linear); }));
  _check (_rejects ([&] { validate_color (_printer (press), driver); }));
  _check (_rejects (
      [&]
        {
          validate_color (bind_target ({ DT_COLORSPACE_PQ_P3, "",
                                         DT_INTENT_PERCEPTUAL, 0, 1000 }),
                          driver);
        }));
  _check (_rejects (
      [&] { validate_color (linear, { linear, {}, depth, true }); }));
  _check (_rejects (
      [&] { validate_color (linear, { linear, {}, precision::f32 }); }));
}

static void
_document (const cases::profile &paths, const pinned_asset &ink)
{
  const auto source = paths.home / "chart.tif";
  cases::write_chart (source);
  catalog_store db (paths.database);
  edit_events events;
  const auto id
      = import_photos (db, events, std::array{ prepare_import (source) })
            .front ();
  const auto other = duplicate_version (db, events, id);
  const auto a = find_version (db, id).value (),
             b = find_version (db, other).value ();
  const auto prior = load_owned_revision (db, *a.head).root;
  edit fragment{};
  fragment.stack = { { instance_id{ 1 }, exposure_settings{ 1.f } } };
  save_style (db, "raise", cases::fragment (fragment));

  layout plan;
  plan.setup = { { "test-card", 50.8, 101.6 }, true, {}, 25 };
  plan.boxes = { { {}, { 0, 0, 1, 1 } } };
  _check (_rejects ([&] { capture (db, plan); }));
  plan.boxes = { { a, { 0, 0, .5, 1 }, alignment::left, true },
                 { {}, { .2, .2, .1, .1 } },
                 { b, { .5, 0, .5, 1 }, alignment::bottom } };
  plan.style = "raise";
  const auto images = capture (db, plan);
  _check (*images.photos.at (id).root != *prior
          && *load_owned_revision (db, *a.head).root == *prior);
  _check (find_version (db, id)->head == a.head);
  _check (images.title == "chart.tif");
  facts_patch named;
  named.metadata["title"] = "print title";
  change_facts (db, events, std::array{ id }, named);
  _check (capture (db, plan).title == "print title");
  auto replace = plan;
  replace.append = false;
  _check (capture (db, replace).photos.at (id).root->stack.size () == 1);

  render_dispatch engine;
  const auto monitor
      = bind_target ({ DT_COLORSPACE_LIN_REC709, "",
                       DT_INTENT_RELATIVE_COLORIMETRIC, 0, 203 });
  const auto frames = proof (images, monitor, 128, engine);
  _check (frames.size () == 2 && frames[0].box == 0 && frames[1].box == 2
          && frames.front ().position.clip.width == 50.8);
  _check (_near (frames.back ().position.image.y, 50.8 * .4));
  _check (frames[0].frame.pixels.bounds ().width < 55
          && frames[0].frame.pixels.bounds ().height == 50);
  const printer printer{
    "proof-queue", { plan.setup.paper }, { { "photo" } }, 25, true
  };
  auto ticket = make_ticket (printer, plan, { "photo", "test selection" });
  _check (ticket.options.at ("cm-calibration") == "false"
          && ticket.options.at ("media-type") == "photo");
  _check (
      _rejects ([&] { make_ticket (printer, plan, { "other", "test" }); }));
  plan.color.printer = _printer (ink);
  auto unsupported = printer;
  unsupported.cmyk = false;
  _check (_rejects (
      [&] { make_ticket (unsupported, plan, { "photo", "test" }); }));
  auto ticket_ink = make_ticket (printer, plan, { "photo", "test" });
  _check (ticket_ink.options.at ("cm-calibration") == "true"
          && ticket_ink.options.at ("ColorModel") == "CMYK");
  const auto color = capture (db, plan);
  std::filesystem::remove (source);
  if (!pdf_available ())
    {
      _check (_rejects ([&] { document (images, engine); }));
      return;
    }

  const auto pdf = document (images, engine);
  const auto text = std::string_view (
      reinterpret_cast<const char *> (pdf.bytes ().data ()),
      pdf.bytes ().size ());
  _check (text.starts_with ("%PDF-1.7") && text.ends_with ("%%EOF\n")
          && text.find ("/MediaBox [0 0 288.000000 144.000000]") != text.npos);
  _check (text.find ("/ColorSpace [/ICCBased") != text.npos
          && text.find ("/SMask") == text.npos);
  _check (text.find ("0.000000 0.000000 144.000000 144.000000 re W n ")
          != text.npos);
  _check (text.find ("144.000000 0.000000 144.000000 144.000000 re W n ")
          != text.npos);
  _check (
      text.find ("144.000000 0 0 86.400000 144.000000 0.000000 cm /Photo1 Do")
      != text.npos);

  std::stop_source stopped;
  stopped.request_stop ();
  int submissions = 0;
  service device{ {},
                  [&] (const printing::ticket &t, const pinned_asset &data,
                       std::stop_token) -> handoff_status
                    {
                      ++submissions;
                      const auto bytes = data.bytes ();
                      const auto body = std::string_view (
                          reinterpret_cast<const char *> (bytes.data ()),
                          bytes.size ());
                      _check (t.queue == "proof-queue"
                              && body.find ("/DeviceCMYK") != body.npos
                              && body.find ("/ICCBased") == body.npos
                              && body.find ("/SMask") == body.npos);
                      catalog_store observer (paths.database);
                      _check (find_handoff (observer, "lost")->status
                              == handoff_status::unknown);
                      catalog_write tx (observer);
                      tx.commit ();
                      throw std::runtime_error (
                          "printer accepted document but receipt was lost");
                    } };
  try
    {
      submit (db, device, "stop", ticket_ink, color, engine,
              stopped.get_token ());
      _check (false);
    }
  catch (const job_canceled &)
    {
    }
  _check (!find_handoff (db, "stop") && submissions == 0);
  _check (submit (db, device, "lost", ticket_ink, color, engine).status
          == handoff_status::unknown);
  _check (read_facts (db, id).tags.empty ());
  {
    catalog_store reopened (paths.database);
    _check (submit (reopened, device, "lost", ticket_ink, color, engine).status
            == handoff_status::unknown);
    auto call = [&] (const handoff_request &, std::stop_token)
      {
        ++submissions;
        return handoff_status::delivered;
      };
    _check (
        retry_handoff (reopened, "lost", { "cups:proof-queue", false, call })
        == handoff_status::unknown);
    _check (submissions == 1);
    auto different = ticket_ink;
    different.title = "other";
    _check (_rejects (
        [&] { submit (reopened, device, "lost", different, color, engine); }));
  }
  device.submit = [&] (const auto &, const auto &, std::stop_token)
    {
      ++submissions;
      return handoff_status::delivered;
    };
  const auto result = submit (db, device, "new", ticket, images, engine);
  _check (result.status == handoff_status::delivered
          && result.recorded.size () == 2 && submissions == 2);
  for (auto version : { id, other })
    _check (read_activity (db, version).printed
            && read_facts (db, version).tags.empty ());
}

// stand in for the vendor's option dialog
static void
_dialog (const cases::profile &paths)
{
  if (!pdf_available ())
    return;
  const auto bin = paths.home / "bin", arguments = paths.home / "arguments";
  std::filesystem::create_directory (bin);
  const auto program = bin / "turboprint";
  const auto install = [&] (const std::string &body)
    {
      std::ofstream (program) << "#!/bin/sh\n" << body;
      std::filesystem::permissions (program,
                                    std::filesystem::perms::owner_all);
    };
  const char *inherited = std::getenv ("PATH");
  const std::string search = inherited ? inherited : "/usr/bin";
  setenv ("PATH", (bin.string () + ":" + search).c_str (), 1);

  const auto source = paths.home / "dialog.tif";
  cases::write_chart (source);
  catalog_store db (paths.home / "dialog.db");
  edit_events events;
  const auto id
      = import_photos (db, events, std::array{ prepare_import (source) })
            .front ();
  layout plan;
  plan.setup = { { "test-card", 50.8, 101.6, {}, "Card" }, false, {}, 25 };
  plan.boxes = { { find_version (db, id) } };
  const printer device{
    "turbo", { plan.setup.paper }, { { "photo" } }, 25, false, "MediaType",
    true
  };
  const auto images = capture (db, plan);
  const auto settings = make_ticket (
      device, plan, { "photo", "test", false, DT_INTENT_SATURATION });
  render_dispatch engine;
  int submissions = 0;
  service queue{ {},
                 [&] (const ticket &t, const pinned_asset &, std::stop_token)
                   {
                     ++submissions;
                     _check (t.options
                             == std::map<std::string, std::string>{
                                 { "PageSize", "Card" },
                                 { "zedoNote", "two words" } });
                     return handoff_status::delivered;
                   } };

  install ("printf '%s\\n' \"$@\" > '" + arguments.string ()
           + "'\n"
             "for a; do case $a in --output=*) echo \"-o PageSize=Card -o "
             "zedoNote='two words'\" > \"${a#*=}\";; esac; done\n");
  _check (submit (db, queue, "accepted", settings, images, engine).status
              == handoff_status::delivered
          && submissions == 1);
  std::ifstream file (arguments);
  const std::string sent{ std::istreambuf_iterator<char> (file), {} };
  _check (sent.starts_with ("--printer=turbo\n--options\n--output="));
  for (const char *option :
       { "copies=1", "PageSize=Card", "InputSlot=AutoSelect",
         "zedoIntent=saturation_1", "MediaType=photo" })
    _check (sent.find (std::string ("-o\n") + option + "\n") != sent.npos);

  install ("exit 1\n");
  _check (submit (db, queue, "declined", settings, images, engine).status
          == handoff_status::undelivered);
  install ("exec sleep 20\n");
  std::stop_source stop;
  std::jthread closing (
      [&]
        {
          std::this_thread::sleep_for (std::chrono::milliseconds (100));
          stop.request_stop ();
        });
  try
    {
      submit (db, queue, "closed", settings, images, engine,
              stop.get_token ());
      _check (false);
    }
  catch (const job_canceled &)
    {
    }
  _check (submissions == 1 && !find_handoff (db, "declined")
          && !find_handoff (db, "closed"));
  setenv ("PATH", search.c_str (), 1);
}

int
main (int argc, char **argv)
{
  cases::profile paths;
  _geometry ();
  _papers ();
  const auto ink
      = argc > 1 ? pinned_asset::read (argv[1]).value () : cases::press (true);
  _color<std::uint8_t> (ink);
  _color<std::uint16_t> (ink);
  _document (paths, ink);
  _dialog (paths);
}
