/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ops/exposure/settings.h"
#include "runtime/photo.h"
#include "session/jobs/export_batch.h"
#include "session/prepare_import.h"
#include "tests/unit/INPUT/fixtures.h"
#include "tests/unit/RECORDS/state.h"

#include <exiv2/exiv2.hpp>
#include <fstream>

using namespace dt;
using cases::check;
namespace fs = std::filesystem;

static void
_sizes ()
{
  const auto print_size
      = convert_export_size ({ size_unit::pixels, 300, 150 }, size_unit::cm);
  check (std::abs (print_size.width - 2.54) < 1e-6);
  const auto pixels = convert_export_size (print_size, size_unit::pixels);
  check (pixels.width == 300 && pixels.height == 150);
  photo_delivery d;
  set_export_size (d, { size_unit::cm, 2.54, 1.27, 300 });
  check (d.max_width == 300 && d.max_height == 150);
  set_export_size (d, { size_unit::inch, 1.251, 0, 300 });
  check (d.max_width == 376 && d.max_height == 0);
  set_export_size (d, { .unit = size_unit::scale, .factor = "1/2" });
  check (d.scale == .5 && !d.max_width);
  set_export_size (d, { .unit = size_unit::scale, .factor = "/4" });
  check (d.scale == .25);
  for (auto bad : { "-1", "nan", "2/3/4", "1x" })
    check (cases::rejected (
        [&]
          {
            set_export_size (d, { .unit = size_unit::scale, .factor = bad });
          }));
}

static auto
_read (const fs::path &path)
{
  auto image = Exiv2::ImageFactory::open (path.string ());
  image->readMetadata ();
  return image;
}

int
main ()
{
  cases::profile paths;
  _sizes ();
  catalog_store store (paths.database);
  edit_events events;
  const auto original = paths.home / "pic & me.tif";
  cases::write_chart (original);
  const auto ids
      = import_photos (store, events, std::array{ prepare_import (original) });
  define_tags (store, events,
               std::array{ tag_definition{ "secret", false, true },
                           tag_definition{ "internal", true, true },
                           tag_definition{ "team", true } });
  change_facts (store, events, ids,
                { .rating = 4,
                  .tags = { { "secret|boat", true },
                            { "internal|x", true },
                            { "team|a", true },
                            { "team|b", true } },
                  .metadata = { { "title", "red & blue" },
                                { "creator", "John" },
                                { "gps", "-2.25,3.5" },
                                { "description", "confidential" } } });
  const auto source = pinned_source::read (original).value ();
  edit image;
  image.source = source.id ();
  image.stack = { { { 1 }, exposure_settings{}, true, mask_id{ 2 } } };
  image.masks = { { mask_id{ 2 },
                    mask{ .producer = { 1 }, .value = .5f, .name = "sky" } } };
  live_export active{ ids.front (), checked (validate_order (image)), {} };
  active.resources.originals.emplace (source.id (), source);
  auto layers = default_export (export_format::tiff);
  layers.output.path = paths.output;
  layers.pattern = "$(WIDTH.CROP)-$(EXPORT_WIDTH)x$(HEIGHT.EXPORT)";
  layers.size = { size_unit::pixels, 4, 0 };
  layers.delivery.mask = "sky";
  layers.delivery.filters = { pixel_filter::lanczos2, pixel_filter::bilinear };
  layers.delivery.depth = precision::f32;
  const auto captured
      = capture_exports (store, ids, std::array{ layers }, &active);
  layers.delivery.filters = {};
  const auto options = delivery_options (
      captured.front ().delivery, image,
      decode_original (image, active.resources), color_model::rgb);
  check (options.filters
             == interpolation_filters{ pixel_filter::lanczos2,
                                       pixel_filter::bilinear }
         && options.plane == mask_id{ 2 });
  const auto masks = run_exports (captured);
  check (masks.front ().file
         && masks.front ().file->status == file_status::delivered);
  std::unique_ptr<TIFF, decltype (&TIFFClose)> tif (
      TIFFOpen ((paths.output / "5-4x2.tif").c_str (), "r"), TIFFClose);
  char *layer = nullptr;
  std::array<float, 4> row{};
  check (tif && TIFFReadDirectory (tif.get ())
         && TIFFGetField (tif.get (), TIFFTAG_PAGENAME, &layer)
         && std::string_view (layer) == "sky");
  check (TIFFReadScanline (tif.get (), row.data (), 0) >= 0
         && std::abs (row[2] - .5f) < .0001f);
  auto paper = default_export (export_format::tiff);
  paper.output.path = paths.output;
  paper.pattern = "print";
  paper.size = { size_unit::inch, .0125, 0, 320 };
  const auto print
      = run_exports (capture_exports (store, ids, std::array{ paper }));
  check (print.front ().file->status == file_status::delivered);
  auto printed = _read (paths.output / "print.tif");
  check (printed->pixelWidth () == 4 && printed->pixelHeight () == 2);
  check (printed->exifData ()["Exif.Image.XResolution"].toInt64 () == 320
         && printed->exifData ()["Exif.Image.YResolution"].toInt64 () == 320);
  check (printed->exifData ()["Exif.Image.ResolutionUnit"].toInt64 () == 2);
  auto base = default_export ();
  for (const auto &f : export_formats ())
    if (format_available (f.format))
      {
        auto json = encode_export (default_export (f.format));
        check (encode_export (decode_export (json)) == json);
      }
  for (const auto bad :
       { R"({"format":"unknown"})", R"({"profile":"lab"})",
         R"({"depth":"f16"})", R"({"private":"1"})",
         R"({"format":"ppm","tags":true})", R"({"upcale":true})" })
    check (cases::rejected ([&] { decode_export (bad); }));
  const auto target = decode_export (
      R"({"format":"tiff","depth":"f16","profile":"pq_rec2020","peak":1200,"intent":"relative","bpc":true})");
  auto override_job = capture_exports (store, ids, std::array{ target });
  const auto &icc = override_job.front ().delivery.profile->settings;
  check (icc.type == DT_COLORSPACE_PQ_REC2020 && icc.peak == 1200
         && icc.intent == DT_INTENT_RELATIVE_COLORIMETRIC && icc.bpc);
  using ops::exposure_settings;
  const auto save = [&] (float ev, const char *replace)
    {
      save_style (store, "bright",
                  checked (validate_fragment (
                      { { { { 1 }, exposure_settings{ ev } } }, {} })),
                  {}, {}, replace);
    };
  save (1, "");
  auto styled = decode_export (R"({"style":"bright","style_mode":"append"})");
  auto frozen = capture_exports (store, ids, std::array{ styled, styled });
  save (-1, "bright");
  for (auto &batch : frozen)
    check (batch.items.front ()
               .root->stack.back ()
               .params.as<exposure_settings> ()
               .ev
           == 1);

  auto styled_files = run_exports (frozen, {},
                                   [&] (std::size_t done, std::size_t)
                                     {
                                       if (done == 1)
                                         save (-2, "bright");
                                     });
  check (styled_files.size () == 2 && styled_files[0].file
         && styled_files[1].file
         && styled_files[0].file->status == file_status::delivered
         && styled_files[1].file->status == file_status::delivered);
  const auto folder = paths.home / "darktable_exported";
  check (styled_files[0].path == folder / "pic & me.jpg");
  check (styled_files[1].path == folder / "pic & me_01.jpg");
  check (pinned_source::read (styled_files[0].path)->id ()
         == pinned_source::read (styled_files[1].path)->id ());

  const auto named = capture_exports (store, ids, std::array{ base });
  check (named.front ().items.front ().output.path
         == folder / "pic & me_02.jpg");
  auto settings = base;
  settings.conflict = export_conflict::replace;
  settings.output.path = paths.output;
  settings.pattern
      = R"($(CATEGORY_EACH[0,team])/$(CATEGORY[0,secret]-public)-\$(TITLE)-$(SEQUENCE).JPG)";
  const auto visibility
      = labels::parse_fields ("[('description','description',true,true), "
                              "('publisher','publisher',false,false)]");
  settings = decode_export (encode_export (settings));
  labels::filter_metadata (visibility, settings);
  check (!settings.metadata.contains ("publisher")
         && !settings.metadata.contains ("description"));
  settings.hierarchy = true;
  settings.iptc = true;
  settings.formulas.emplace ("Xmp.photoshop.Credit",
                             "$(DESCRIPTION-anonymous) $(TITLE)");
  settings.size = { .unit = size_unit::scale, .factor = "1/2" };
  auto with_gps = settings;
  with_gps.gps = true;
  with_gps.include_private = true;
  with_gps.pattern
      = R"($(CATEGORY_EACH[0,team])/public-\$(TITLE)-$(SEQUENCE).JPG)";
  const auto job
      = capture_exports (store, ids, std::array{ settings, with_gps });
  check (job.size () == 2 && job[0].items.size () == 2
         && job[1].items.size () == 2);
  const auto &selection = *job[0].items.front ().output.selected_metadata;
  check (selection.rating == 4 && !selection.location
         && !selection.text.contains ("description"));
  check (selection.flat_tags.contains ("boat")
         && !selection.flat_tags.contains ("x"));
  check (!selection.hierarchical_tags.contains ("secret|boat"));
  const auto side
      = capture_exports (store, ids, std::array{ settings }, nullptr, true);
  change_facts (store, events, ids,
                { .rating = 1, .metadata = { { "title", "changed" } } });
  const auto outcomes = run_exports (job);
  for (const auto &file : outcomes)
    check (file.file && file.file->status == file_status::delivered);
  check (outcomes.size () == 4);
  const auto xmp = fs::path (original.string () + ".xmp");
  check (!fs::exists (xmp));
  for (const auto *team : { "a", "b" })
    {
      const auto path = paths.output / team / "public-$(TITLE)-0001.JPG";
      auto image = _read (path);
      check (image->pixelWidth () == 2 && image->pixelHeight () == 1);
      check (image->exifData ()["Exif.Image.Orientation"].toInt64 () == 1);
      check (image->iptcData ()["Iptc.Application2.ObjectName"].toString ()
             == "red & blue");
      check (image->xmpData ()["Xmp.photoshop.Credit"].toString ()
             == "anonymous red & blue");
      check (image->xmpData ()["Xmp.xmp.Rating"].toInt64 () == 4);
      check (!image->xmpPacket ().contains ("secret")
             && !image->xmpPacket ().contains ("GPS"));
      auto private_file
          = _read (path.parent_path () / "public-$(TITLE)-0001_01.JPG");
      check (private_file->xmpPacket ().contains ("secret|boat")
             && private_file->xmpPacket ().contains ("GPSLatitude"));
    }
  check (run_exports (side).front ().file->status == file_status::delivered);
  auto xml = _read (xmp);
  check (xml->xmpData ()["Xmp.xmp.Rating"].toInt64 () == 4
         && !xml->xmpPacket ().contains ("secret")
         && !xml->xmpPacket ().contains ("GPS"));
  std::ofstream (xmp) << "unrelated";
  const auto refused = run_exports (side);
  check (refused.front ().file->status == file_status::skipped
         && !refused.front ().file->message.empty ());
  std::string line;
  std::getline (std::ifstream (xmp), line);
  check (line == "unrelated");
  auto newer = base;
  newer.output.path = paths.output;
  newer.pattern = "newer";
  newer.conflict = export_conflict::newer;
  const auto updated = capture_exports (store, ids, std::array{ newer });
  check (run_exports (updated).front ().file->status
         == file_status::delivered);
  fs::last_write_time (paths.output / "newer.jpg",
                       fs::file_time_type::clock::now ()
                           + std::chrono::seconds (2));
  check (run_exports (updated).front ().file->status == file_status::skipped);
  auto copy = default_export (export_format::copy);
  copy.output.path = paths.output;
  copy.pattern = "$(FILE_NAME)";
  const auto copied
      = run_exports (capture_exports (store, ids, std::array{ copy }));
  check (pinned_source::read (copied.front ().path)->id ()
         == pinned_source::read (original)->id ());
  copy.pattern = "../outside";
  check (cases::rejected (
      [&] { capture_exports (store, ids, std::array{ copy }); }));
}
