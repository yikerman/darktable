/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

// what the output of a document means for a delivery. the same colors are
// expected whether our own matrices or LittleCMS convert them

#include "codecs/input.h"
#include "ops/exposure/settings.h"
#include "runtime/delivery.h"
#include "runtime/photo.h"
#include "runtime/point.h"
#include "session/edit_switch.h"
#include "session/edited_export.h"
#include "session/printing.hpp"
#include "tests/unit/COLOR_BOUNDARY/check.h"
#include "tests/unit/INPUT/fixtures.h"
#include "tests/unit/support/edits.h"
#include "tests/unit/support/press.h"
#include "tests/unit/support/profile.h"
#include "tests/unit/support/render.h"

#include <cstring>

using namespace dt;
using cases::check, cases::close;

static bound_target
_target (dt_colorspaces_color_profile_type_t type,
         std::optional<pinned_asset> profile = {})
{
  return bind_target ({ type, "", DT_INTENT_RELATIVE_COLORIMETRIC, 0, 203 },
                      std::move (profile));
}

// every combination of dark, light, too bright and negative channels
static image_buffer
_colors ()
{
  constexpr float levels[]{ -.2f, 0, .002f, .02f, .18f, .5f, .9f, 1, 1.4f };
  auto image = image_buffer::allocate (
      { 0, 0, 81, 9 }, { color_model::rgb, channel_role::alpha });
  for (int y = 0; y < 9; ++y)
    for (int x = 0; x < 81; ++x)
      {
        const int index[]{ y, x / 9, x % 9 };
        for (int c = 0; c < 3; ++c)
          image (x, y, c) = levels[index[c]];
        image (x, y, 3) = .5f;
      }
  return image;
}

// darktable has a switch to use LittleCMS for every output, force_lcms2. here
// a built-in space goes through matrices, and the same space as an ICC file
// through LittleCMS. there is nothing to choose if both agree
static void
_paths ()
{
  // a sixth of an 8-bit code. an ICC file rounds its matrix to 1/65536, which
  // the steep start of the curves and the inverse matrix make larger
  constexpr double tolerance = 1. / (6 * 255);
  const auto image = _colors ();
  for (const auto working :
       { DT_COLORSPACE_LIN_REC709, DT_COLORSPACE_LIN_REC2020,
         DT_COLORSPACE_PROPHOTO_RGB })
    for (const auto type :
         { DT_COLORSPACE_SRGB, DT_COLORSPACE_BRG, DT_COLORSPACE_DISPLAY_P3,
           DT_COLORSPACE_REC709, DT_COLORSPACE_ADOBERGB,
           DT_COLORSPACE_SRGB_TRC_REC2020, DT_COLORSPACE_LIN_REC709,
           DT_COLORSPACE_LIN_REC2020, DT_COLORSPACE_PROPHOTO_RGB })
      {
        const auto profile = builtin_icc (type);
        edit document{};
        document.working = working;
        const pinned_source source (std::array<std::uint8_t, 1>{ 1 });
        document.source = source.id ();
        revision_resources available;
        available.originals.emplace (source.id (), source);
        const auto original
            = cases::rgb_original (source.id (), image, working);
        const auto deliver = [&] (const bound_target &target)
          {
            const auto request
                = capture_request (cases::valid (document), available,
                                   { image.bounds () }, target);
            return std::get<image_buffer> (
                deliver_pixels (*request, evaluate_photo (request, original))
                    .pixels);
          };
        const auto own = deliver (_target (type)),
                   forced = deliver (_target (DT_COLORSPACE_FILE, profile));

        // in double precision, without any of our code
        const auto from_bytes = linear_icc (working);
        const auto open = [] (const pinned_asset &icc)
          {
            return cmsOpenProfileFromMem (
                icc.bytes ().data (), cmsUInt32Number (icc.bytes ().size ()));
          };
        auto *from = open (from_bytes), *to = open (profile);
        auto *transform = cmsCreateTransform (
            from, TYPE_RGB_DBL, to, TYPE_RGB_DBL, INTENT_RELATIVE_COLORIMETRIC,
            cmsFLAGS_NOOPTIMIZE);
        check (transform);
        const bool linear = linear_working (type);
        for (int y = 0; y < 9; ++y)
          for (int x = 0; x < 81; ++x)
            {
              const double in[]{ image (x, y, 0), image (x, y, 1),
                                 image (x, y, 2) };
              double out[3];
              cmsDoTransform (transform, in, out, 1);
              for (int c = 0; c < 3; ++c)
                {
                  // codes end at one. linear light does not
                  const double expected
                      = linear ? out[c] : std::clamp (out[c], 0., 1.);
                  close (own (x, y, c), expected, tolerance);
                  close (forced (x, y, c), expected, tolerance);
                  close (own (x, y, c), forced (x, y, c), tolerance);
                }
              check (own (x, y, 3) == .5f && forced (x, y, 3) == .5f);
            }
        cmsDeleteTransform (transform);
        cmsCloseProfile (from);
        cmsCloseProfile (to);
      }
}

static void
_proofs ()
{
  const auto pixels = _colors ();
  edit document{};
  document.working = DT_COLORSPACE_LIN_REC709;
  const pinned_source source (std::array<std::uint8_t, 1>{ 1 });
  document.source = source.id ();
  revision_resources available;
  available.originals.emplace (source.id (), source);
  const auto monitor = _target (DT_COLORSPACE_LIN_REC709);
  const auto frame = [&] (const bound_target &delivery,
                          const bound_target &device, bool paper = false)
    {
      render_options options{ pixels.bounds () };
      options.display = display_targets{ monitor, device, paper };
      const auto request = capture_request (cases::valid (document), available,
                                            options, delivery);
      return make_frame (*request, { pixels, {} });
    };
  const auto file = [] (const pinned_asset &icc, float peak)
    {
      return bind_proof (
          { DT_COLORSPACE_FILE, "", DT_INTENT_RELATIVE_COLORIMETRIC, 1, peak },
          icc);
    };
  const auto linear = builtin_icc (DT_COLORSPACE_LIN_REC709);
  const auto encoded = builtin_icc (DT_COLORSPACE_SRGB);
  const auto sdr = _target (DT_COLORSPACE_FILE, encoded);
  const auto hdr = _target (DT_COLORSPACE_FILE, linear);
  for (const auto peak : { 203.f, 406.f })
    for (const auto &device :
         { bind_proof ({ DT_COLORSPACE_SRGB, "",
                         DT_INTENT_RELATIVE_COLORIMETRIC, 1, peak }),
           file (encoded, peak), file (linear, peak) })
      for (const auto &delivery : { sdr, hdr, monitor })
        {
          const auto shown = frame (delivery, device);
          check (shown.delivery == delivery && shown.display->proof == device);
          const auto limit = delivery.linear_rgb ? peak / 203.f : 1.f;
          for (int x = 0; x < 81; ++x)
            for (int c = 0; c < 3; ++c)
              close (shown.pixels (x, 8, c),
                     std::clamp (pixels (x, 8, c), 0.f, limit), .0004);
          check (shown.pixels (0, 8, 3) == .5f);
        }
  const auto xyz = _target (DT_COLORSPACE_XYZ);
  const auto shown = frame (xyz, monitor);
  check (shown.delivery == xyz && shown.encoding == DT_COLORSPACE_LIN_REC709);
  for (int c = 0; c < 3; ++c)
    close (shown.pixels (40, 4, c), .18, 1e-6);
  const auto printer = file (cases::press (true), 406);
  check (printer.device == device_kind::printer
         && printer.settings.peak == 203);
  check (cases::refuses ([&] { file (cases::press (false), 406); }));
  const auto relative = frame (monitor, printer);
  // bounded RGB codes are sent to the press. channels beyond either
  // endpoint have exactly the same codes as the endpoint
  for (int c = 0; c < 3; ++c)
    {
      check (relative.pixels (49, 7, c) == relative.pixels (49, 8, c));
      check (relative.pixels (49, 0, c) == relative.pixels (49, 1, c));
    }
  const auto paper = frame (monitor, printer, true);
  check (relative.pixels (70, 7, 0) != paper.pixels (70, 7, 0));
  check (paper.pixels (70, 7, 3) == .5f);
  const auto same = frame (printer, printer, true);
  close (same.pixels (70, 7, 0), paper.pixels (70, 7, 0), .0001);
}

struct saved_photo
{
  catalog_store store;
  edit_events events;
  version_id version;
  bound_image image;

  explicit saved_photo (const cases::profile &paths)
      : store (paths.database),
        version (import_source (store, events, _file (paths))),
        image (store, version, events)
  {
  }

  static std::filesystem::path
  _file (const cases::profile &paths)
  {
    cases::write_chart (paths.home / "chart.tif");
    return paths.home / "chart.tif";
  }

  // as the user chooses it, saved and read again
  revision_closure
  with_output (output_color output, const std::optional<pinned_asset> &profile)
  {
    auto &document = image.document;
    if (profile)
      output.profile = document.own (*profile);
    check (image.actions.send (document.editor.id (),
                               set_colors{ { .output = output } })
           == action_result::changed);
    check (document.save (store, events));
    const auto again = document_session::open (store, version);
    check (again.editor.current ()->output == output.target);
    return { again.editor.current (), again.resources, {}, {} };
  }
};

static pinned_source
_export (const revision_closure &photo, const std::filesystem::path &path,
         export_format format, precision depth, bool ink = false)
{
  render_options options{ { 0, 0, 5, 3 } };
  options.depth = depth;
  if (ink)
    options.format = { color_model::cmyk, channel_role::ink };
  if (photo.root->output.type == DT_COLORSPACE_XYZ)
    options.format = { color_model::xyz, channel_role::alpha };
  const auto job
      = pin_export (photo.root, photo.resources, options,
                    { .path = path,
                      .format = format,
                      .collision = collision_policy::replace,
                      .discard_alpha = format == export_format::jpeg });
  const auto result = deliver_file (job);
  if (result.status != file_status::delivered)
    std::fprintf (stderr, "%s\n", result.message.c_str ());
  check (result.status == file_status::delivered);
  return pinned_source::read (path).value ();
}

// patches that every target here can hold
static bool
_common (const cases::rgba &patch)
{
  return std::ranges::min (patch) >= 0 && std::ranges::max (patch) <= 1;
}

static void
_deliveries (const cases::profile &paths)
{
  saved_photo photo (paths);
  const auto path = paths.output / "delivered";

  // linear light keeps what is outside of the space and above white
  auto file = _export (
      photo.with_output ({ { DT_COLORSPACE_LIN_REC2020, "",
                             DT_INTENT_RELATIVE_COLORIMETRIC, 0, 203 } },
                         {}),
      path, export_format::tiff, precision::f32);
  auto decoded
      = decode_source (file, decode_quality::full, DT_COLORSPACE_LIN_REC709);
  check (decoded.facts.embedded_profile
         == linear_icc (DT_COLORSPACE_LIN_REC2020));
  for (int i = 0; i < 15; ++i)
    for (int c = 0; c < 4; ++c)
      close (decoded.rgb () (i % 5, i / 5, c), cases::chart[i][c], 1e-4);

  for (auto type : { DT_COLORSPACE_XYZ, DT_COLORSPACE_BRG })
    {
      const auto chosen = photo.with_output (
          { { type, "", DT_INTENT_PERCEPTUAL, 0, 203 } }, {});
      const auto icc = builtin_icc (type);
      check (profile_name (icc)
             == (type == DT_COLORSPACE_XYZ ? "darktable linear XYZ" : "BRG"));
      const auto signature = type == DT_COLORSPACE_XYZ ? "XYZ " : "RGB ";
      check (!std::memcmp (icc.bytes ().data () + 16, signature, 4));
      if (type == DT_COLORSPACE_XYZ)
        {
          render_options options{ { 0, 0, 5, 3 } };
          options.format = { color_model::xyz, channel_role::alpha };
          options.measurements.push_back ({ measurement_kind::picker,
                                            measurement_space::delivery,
                                            { 0, 1, 1, 1 } });
          const auto request
              = capture_request (chosen.root, chosen.resources, options);
          const auto rendered = evaluate_photo (
              request, decode_original (*chosen.root, chosen.resources));
          const auto e
              = deliver_pixels (*request, rendered, xyz_encoding::cicp_e);
          check (!e.icc && e.cicp == cicp_tags{ 10, 8, 0, 1 });
          const auto &equal = std::get<image_buffer> (e.pixels);
          for (int c = 0; c < 3; ++c)
            close (equal (3, 0, c), .5, 1e-6);
          const auto &reading = rendered.observations.at (0);
          check (reading.format == options.format);
          const auto &red = std::get<picker_values> (reading.values).mean;
          close (red[0], .43604, 1e-5);
          close (red[1], .22248, 1e-5);
          close (red[2], .01392, 1e-5);
          const auto invalid
              = pin_export (chosen.root, chosen.resources, options,
                            { path, export_format::pfm });
          check (cases::refuses ([&] { validate_export (invalid); }));
        }
      for (auto format :
           { export_format::tiff, export_format::png, export_format::jpeg })
        {
          const auto depth = format == export_format::tiff   ? precision::f32
                             : format == export_format::jpeg ? precision::u8
                                                             : precision::u16;
          const auto delivered = _export (chosen, path, format, depth);
          decoded = decode_source (delivered, decode_quality::full,
                                   DT_COLORSPACE_LIN_REC709);
          if (format == export_format::png && type == DT_COLORSPACE_XYZ)
            check (!decoded.facts.embedded_profile
                   && decoded.facts.cicp == DT_COLORSPACE_XYZ);
          else
            check (decoded.facts.embedded_profile == icc
                   && !decoded.facts.cicp);
          if (format == export_format::jpeg)
            continue;
          for (int i = 0; i < 15; ++i)
            if (_common (cases::chart[i])
                || (type == DT_COLORSPACE_XYZ && depth == precision::f32))
              for (int c = 0; c < 4; ++c)
                close (decoded.rgb () (i % 5, i / 5, c), cases::chart[i][c],
                       2e-4);
        }
    }
  for (auto type : { DT_COLORSPACE_LAB, DT_COLORSPACE_INFRARED })
    check (cases::refuses ([&] { _target (type); }));
  check (cases::refuses (
      []
        {
          bind_proof ({ DT_COLORSPACE_XYZ, "", DT_INTENT_PERCEPTUAL, 0, 203 });
        }));

  // PQ and HLG hold light above white. the peak is that of the document
  for (const auto type :
       { DT_COLORSPACE_PQ_REC2020, DT_COLORSPACE_HLG_REC2020 })
    {
      const auto chosen = photo.with_output (
          { { type, "", DT_INTENT_PERCEPTUAL, 0, 600 } }, {});
      const auto request = capture_request (chosen.root, chosen.resources,
                                            { { 0, 0, 5, 3 } });
      check (request->delivery.settings.peak
             == (type == DT_COLORSPACE_PQ_REC2020 ? 600.f
                                                  : DT_HDR_HLG_PEAK_NITS));
      decoded = decode_source (
          _export (chosen, path, export_format::png, precision::u16),
          decode_quality::full, DT_COLORSPACE_LIN_REC709);
      check (decoded.facts.cicp == type);
      for (int i = 0; i < 15; ++i)
        if (std::ranges::min (cases::chart[i]) >= 0)
          for (int c = 0; c < 3; ++c)
            close (decoded.rgb () (i % 5, i / 5, c), cases::chart[i][c], 3e-3);
    }

  // inks. the file has the profile and what LittleCMS makes of the picture
  const auto press = cases::press (true);
  for (const auto depth : { precision::u8, precision::u16 })
    {
      const auto chosen = photo.with_output (
          { { DT_COLORSPACE_FILE, "press.icc",
              depth == precision::u8 ? DT_INTENT_PERCEPTUAL
                                     : DT_INTENT_RELATIVE_COLORIMETRIC,
              0, 203 } },
          press);
      check (chosen.resources.assets.at (press.id ()) == press);
      _export (chosen, path, export_format::tiff, depth, true);
      const std::unique_ptr<TIFF, decltype (&TIFFClose)> tiff (
          TIFFOpen (path.c_str (), "r"), TIFFClose);
      check (tiff != nullptr);
      std::uint16_t photometric = 0;
      std::uint32_t size = 0;
      void *icc = nullptr;
      check (TIFFGetField (tiff.get (), TIFFTAG_PHOTOMETRIC, &photometric)
             && photometric == PHOTOMETRIC_SEPARATED);
      check (TIFFGetField (tiff.get (), TIFFTAG_ICCPROFILE, &size, &icc)
             && size == press.bytes ().size ()
             && !std::memcmp (icc, press.bytes ().data (), size));
      const auto linear = linear_icc (DT_COLORSPACE_LIN_REC709);
      auto *from = cmsOpenProfileFromMem (linear.bytes ().data (),
                                          linear.bytes ().size ()),
           *to = cmsOpenProfileFromMem (press.bytes ().data (),
                                        press.bytes ().size ());
      auto *transform = cmsCreateTransform (
          from, TYPE_RGB_DBL, to, TYPE_CMYK_DBL, chosen.root->output.intent,
          cmsFLAGS_NOOPTIMIZE);
      check (transform);
      const int full = depth == precision::u8 ? 255 : 65535;
      for (int y = 0; y < 3; ++y)
        {
          std::array<std::uint8_t, 40> row;
          check (TIFFReadScanline (tiff.get (), row.data (), y) == 1);
          for (int x = 0; x < 5; ++x)
            {
              const auto &patch = cases::chart[5 * y + x];
              if (!_common (patch))
                continue;
              const double in[]{ patch[0], patch[1], patch[2] };
              double inks[4];
              cmsDoTransform (transform, in, inks, 1);
              for (int c = 0; c < 4; ++c)
                {
                  const int i = 4 * x + c;
                  std::uint16_t code = row[i];
                  if (full > 255)
                    std::memcpy (&code, &row[2 * i], 2);
                  close (code / double (full), inks[c] / 100, 3e-3);
                }
            }
        }
      cmsDeleteTransform (transform);
      cmsCloseProfile (from);
      cmsCloseProfile (to);
    }
}

// a print with "image output" is made for the output of the document
static void
_print (const cases::profile &paths)
{
  auto store = catalog_store::existing (paths.database);
  edit_events events;
  const auto id = import_source (store, events, paths.home / "chart.tif");
  bound_image image (store, id, events);
  image.actions.send (
      image.document.editor.id (),
      set_colors{ { .output = output_color{ { DT_COLORSPACE_ADOBERGB, "",
                                              DT_INTENT_RELATIVE_COLORIMETRIC,
                                              1, 203 } } } });
  check (image.document.save (store, events));
  printing::layout plan;
  plan.setup = { { "card", 50.8, 50.8 }, false, {}, 25 };
  plan.boxes = { { find_version (store, id), { 0, 0, 1, 1 } } };
  render_dispatch engine;
  const auto monitor = _target (DT_COLORSPACE_LIN_REC709);
  const auto frames
      = printing::proof (printing::capture (store, plan), monitor, 64, engine);
  check (frames.size () == 1
         && frames.front ().frame.delivery
                == bind_target (image.document.editor.current ()->output));
  plan.color.image = _target (DT_COLORSPACE_SRGB);
  check (printing::proof (printing::capture (store, plan), monitor, 64, engine)
             .front ()
             .frame.delivery
         == *plan.color.image);
}

int
main ()
{
  const cases::profile paths;
  _paths ();
  _proofs ();
  _deliveries (paths);
  _print (paths);
}
