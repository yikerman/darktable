/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "catalog/variables.hpp"
#include "tests/unit/RECORDS/state.h"

#include <fstream>

using namespace dt;
using cases::check;
using enum variable_context;

namespace
{
void
_paths ()
{
  // 568e41788a src/tests/variables.c:148-227
  output_variables v{ .path = "/home/test/Images/0023/IMG_0123.CR2",
                      .jobcode = "/home/test",
                      .export_extension = "jpg",
                      .sequence = 23 };
  const auto path = [&] (std::string_view pattern)
    { return expand_variables (pattern, v, filename); };
  check (path ("$(FILE_FOLDER)/darktable_exported/"
               "$(FILE_NAME).$(EXPORT.EXTENSION^^)")
         == "/home/test/Images/0023/darktable_exported/IMG_0123.JPG");
  check (path ("$(FILE.FOLDER#$(JOBCODE)/Images)") == "/0023");
  check (path ("$(FILE_DIRECTORY%/$(SEQUENCE))") == "/home/test/Images");
  check (path ("$(ROLL.NAME[2])/$(FILE.BASE_NAME).$(FILE_EXTENSION,,)")
         == "Images/0023/IMG_0123.cr2");
  check (path ("$(FILE_FOLDER/test/$(SEQUENCE//0/o))")
         == "/home/oo23/Images/0023");
  check (path (R"dt($(FILE_FOLDER/\/home\/test\///media/exports/))dt")
         == "/media/exports/Images/0023");
  check (path (R"dt(foo\bar\\baz\$(FILE_NAME)$(SEQUENCE2))dt")
         == R"dt(foobar\baz$(FILE_NAME)23)dt");
  check (path ("$(SEQUENCE[5,9])$(CONFLICT+_$(CONFLICT))") == "00031");
  v.conflict = 2;
  check (path ("$(FILE_NAME)$(CONFLICT+_$(CONFLICT[3]))") == "IMG_0123_002");
  check (path ("x$(TITLE-$(FILE_NAME)") == "x$(TITLE-IMG_0123");
  check (path ("$(FILE_FOLDER/home") == "$(FILE_FOLDER/home");
  check (path ("$(NONEXISTANT)$(UNKNOWN+hidden)") == "");
  v.path = "éÇa.a.jpeg";
  check (path ("$(FILE.NAME:-4:-1)") == "Ça.");
  check (path ("$(FILE.NAME:-42:2)") == "éÇ");
  check (path ("$(FILE.NAME^) $(FILE.NAME,,)") == "ÉÇa.a éça.a");
  check (path ("$(FILE.NAME/#éÇ/x) $(FILE.NAME/%a/y)") == "xa.a éÇa.y");
  check (path ("$(FILE.NAME%longer than the name)") == "éÇa.a");
  check (path ("$(FILE.NAME/a/b) $(FILE.NAME//a/b)") == "éÇb.a éÇb.b");
  check (path (R"dt($(UNKNOWN-\)$(FILE.NAME:0:1)))dt") == ")é");
  std::string deep;
  for (int i = 0; i < 5000; ++i)
    deep += "$(UNKNOWN-";
  check (path (deep + "x" + std::string (5000, ')')) == "x");
}

void
_jobcodes ()
{
  constexpr auto job = "$(JOBCODE)";
  constexpr auto with_fallback = "$(JOBCODE-$(FILE.NAME))$(JOBCODE+_set)";
  constexpr auto with_newline = "$(JOBCODE)$(NL)label";
  output_variables v{ .path = "source.jpg" };
  check (expand_filename (job, v) == "export");
  check (expand_variables (with_newline, v, text) == "infos\nlabel");
  check (expand_variables (with_newline, v, markup) == "infos\nlabel");
  check (expand_variables (job, v, svg) == "infos");

  v.jobcode = "";
  check (expand_filename ("20261230_$(JOBCODE)", v) == "20261230_");
  check (expand_filename (with_fallback, v) == "source");
  check (expand_variables (with_newline, v, text) == "label");
  check (expand_variables ("<b>$(JOBCODE)</b>", v, markup) == "<b></b>");
  check (expand_variables (job, v, svg).empty ());

  v.jobcode = "no_name";
  check (expand_filename (with_fallback, v) == "no_name_set");
  v.jobcode = "job & name";
  check (expand_filename (job, v) == "job & name");
  check (expand_variables (job, v, markup) == "job &amp; name");
  check (expand_variables (job, v, svg) == "job &amp; name");

  v.jobcode = "infos";
  check (expand_filename (job, v) == "infos");
  check (expand_variables (with_newline, v, markup) == "infos\nlabel");
  v.jobcode = "export";
  check (expand_paths (job, v) == std::vector<std::string>{ "export" });
  check (expand_variables (with_newline, v, text) == "exportlabel");
}

void
_lists ()
{
  output_variables v{ .sequence = 7,
                      .hierarchical_tags
                      = { "Person|Allen|Jane", "Person|Allen|John|Jr",
                          "Person|Allen|John|Sr", "Team|A", "Team|B" } };
  check (expand_variables ("$(CATEGORY0(Person))/$(CATEGORY_EACH[1,Person])",
                           v, text)
         == "Allen/Jane,John");
  using paths = std::vector<std::string>;
  check (
      expand_paths (
          "$(CATEGORY_EACH[1,Person])/$(CATEGORY_EACH[2,Person])/$(SEQUENCE)",
          v)
      == paths{ "Jane//0007", "John/Jr/0007", "John/Sr/0007" });
  check (
      expand_paths ("$(CATEGORY_EACH[0,Team])/$(CATEGORY_EACH[1,Person])", v)
      == paths{ "A/Jane", "B/Jane", "A/John", "B/John" });
  check (expand_paths (
             "$(CATEGORY_EACH[0,Team])/$(CATEGORY_EACH[9,None]-empty)", v)
         == paths{ "A/empty", "B/empty" });
  check (expand_paths ("$(CATEGORY[0,Team])", v) == paths{ "A,B" });
  for (int i = 0; i < 512; ++i)
    v.hierarchical_tags.insert ("N|" + std::to_string (i));
  const auto pattern = "$(CATEGORY_EACH[0,Team])/$(CATEGORY_EACH[0,N])";
  check (expand_paths (pattern, v).size () == 1024);
  v.hierarchical_tags.insert ("N|one more");
  try
    {
      expand_paths (pattern, v);
    }
  catch (const std::length_error &)
    {
      return;
    }
  check (false);
}

void
_dates ()
{
  output_variables v;
  v.environment.time = "2026-01-01T14:03:02.123+08:00";
  v.milliseconds = true;
  check (expand_variables ("$(DATE) $(EXIF.DATE)", v, text)
         == "2026:01:01 14:03:02.123 2026:01:01 14:03:02.123");
  v.metadata["capture_time"] = "2024-02-29T01:02:03.456789+09:00";
  check (expand_variables (
             "$(YEAR.SHORT) $(EXIF.YEAR)/$(EXIF_MONTH)/$(EXIF.DATE.DAY) "
             "$(EXIF.MSEC)",
             v, text)
         == "26 2024/02/29 456");
  check (
      expand_variables ("$(EXIF.DATE.REGIONAL) $(EXIF.TIME.REGIONAL)", v, text)
      == "02/29/24 01:02:03");
  v.metadata["gps"] = "-2.25,3.5,150";
  check (expand_variables ("$(GPS.LOCATION)$(GPS.LOCATION.ICON)", v, text)
         == "S 02° 15.000', E 003° 30.000', 150.00📌");
  check (expand_variables ("$(GPS.LOCATION)", v, filename)
         == "S02.250000, E003.500000, 150.00");
  v.maximum = { 200, 150 };
  v.crop = { 600, 300 };
  v.exported = { 200, 100 };
  v.html_newline = true;
  check (
      expand_variables (
          "$(WIDTH.MAX)x$(MAX_HEIGHT) "
          "$(CROP_WIDTH)x$(HEIGHT.CROP)$(NL)$(WIDTH.EXPORT)x$(EXPORT_HEIGHT)",
          v, text)
      == "200x150 600x300&#13;200x100");
  check (format_exposure (.4f) == "1/2.5");
  check (format_exposure (.7f) == "0.7″");
  check (format_exposure (1.f) == "1″");
  check (format_exposure (2.5f) == "2.5″");
}

void
_capture (const cases::profile &paths)
{
  const auto source = paths.output / "a & b.jpg";
  const auto note = paths.output / "a & b.TXT";
  std::ofstream (source) << "image";
  std::ofstream (note) << "one & two\nthird <line>";
  catalog_store store (paths.database);
  edit_events events;
  const auto id = import_source (store, events, source);
  check (
      expand_variables ("$(VERSION.IF_MULTI)$(EXIF.FLASH)$(EXIF.FLASH.ICON)",
                        capture_variables (store, id), text)
      == "no info");
  const auto copy = duplicate_version (store, events, id);
  define_tags (
      store, events,
      std::array{
          tag_definition{ "Person", true },
          tag_definition{ "Private", true, true },
          tag_definition{ "Person|Jane", false, false, { "Jane Doe" } } });
  const std::array selection{ copy };
  change_facts (store, events, selection,
                { .rating = 3,
                  .labels = { { 0, true }, { 4, true } },
                  .tags = { { "Person|Jane", true },
                            { "Private|Home", true },
                            { "Place|Park", true } },
                  .metadata = { { "title", "<a> & \"b\"" },
                                { "flash_fired", "1" },
                                { "exposure", "0.008" },
                                { "aperture", "2.8" },
                                { "iso", "200" },
                                { "focal_length", "35" },
                                { "version_name", "copy" },
                                { "capture_time", "2024-02-29T13:04:05" },
                                { "Xmp.custom.Caption", "a & b" } } });
  const auto v = capture_variables (store, copy);
  const auto private_tags = capture_variables (
      store, copy,
      { .omit_hierarchy = true, .include_private = true, .synonyms = true });
  check (expand_variables ("$(TAGS)", private_tags, text)
         == "Home, Jane, Jane Doe, Park");
  check (expand_variables ("$(TAGS)", v, text) == "Jane, Park, Place");
  check (expand_variables ("$(IMAGE.TAGS.HIERARCHY)", v, text)
         == "Person|Jane, Place|Park");
  define_tags (
      store, events,
      std::array{
          tag_definition{ "Place", false, false, { "Location" } },
          tag_definition{ "Secret", false, true, { "Do not publish" } } });
  change_facts (store, events, selection,
                { .tags = { { "Secret|Public", true } } });
  const auto filtered = capture_variables (
      store, copy, { .omit_hierarchy = true, .synonyms = true });
  check (expand_variables ("$(TAGS)", filtered, text)
         == "Jane, Jane Doe, Location, Park, Place, Public");
  check (expand_variables ("$(IMAGE.TAGS.HIERARCHY)", filtered, text)
         == "Person|Jane, Place|Park");
  check (expand_paths ("$(CATEGORY_EACH[0,Private])/$(CATEGORY[0,Secret])",
                       filtered)
         == std::vector<std::string>{ "/" });
  check (expand_paths ("$(CATEGORY_EACH[0,Private])", private_tags)
         == std::vector<std::string>{ "Home" });
  const auto local
      = capture_variables (store, copy, { .local_categories = true });
  check (expand_variables ("$(CATEGORY[0,Private])", local, markup) == "Home");
  check (
      expand_variables ("$(CATEGORY[0,Private])", filtered, markup).empty ());
  check (
      expand_variables ("$(CATEGORY[0,Private])", local, filename).empty ());
  change_facts (
      store, events, selection,
      { .rejected = true,
        .metadata = { { "title", "new" }, { "flash_fired", "0" } } });
  std::ofstream (note) << "changed";
  check (expand_variables ("$(IMAGE.ID[3])/$(IMAGE.ID.NEXT[2]) "
                           "$(VERSION.IF_MULTI) $(VERSION.NAME)",
                           v, text)
         == "002/03 1 copy");
  check (expand_variables ("$(STARS) $(RATING.ICONS) $(LABELS)", v, text)
         == "3 ★★★ red,purple");
  check (expand_variables ("$(LABELS.ICONS)", v, markup)
         == "<span foreground='#c12b2b'>⬤ </span><span foreground='#ae2dae'>⬤ "
            "</span>");
  check (expand_variables ("$(TITLE) $(Xmp.custom.Caption)", v, text)
         == "<a> & \"b\" a & b");
  check (
      expand_variables (
          "<b>$(Xmp.dc.title)</b> $(UNKNOWN-$(Xmp.custom.Caption))", v, markup)
      == "<b>&lt;a&gt; &amp; &quot;b&quot;</b> a &amp; b");
  check (expand_variables ("$(FILE_NAME) $(EXIF.EXPOSURE)$(NL)$(SIDECAR_TXT)",
                           v, filename)
         == "a & b 1_125");
  check (expand_variables ("$(IMAGE.EXIF)$(SIDECAR_TXT)", v, text)
         == "1/125 f/2.8 35mm ISO 200\none & two\nthird <line>");
  check (expand_variables (
             "$(FILE_NAME).$(FILE_EXTENSION)$(NL)<b>$(EXIF.EXPOSURE)</b> • "
             "<b>f/$(EXIF.APERTURE)</b> • <b>$(EXIF.FOCAL.LENGTH)</b>mm • ISO "
             "<b>$(EXIF.ISO)</b> $(GPS.LOCATION.ICON) $(EXIF.FLASH.ICON) "
             "$(SIDECAR_TXT)",
             v, markup)
         == "a &amp; b.jpg\n<b>1/125</b> • <b>f/2.8</b> • <b>35.0</b>mm • ISO "
            "<b>200</b>  ⚡ \none &amp; two\nthird &lt;line&gt;");
  check (expand_variables (
             "<b>$(FILE_NAME).$(FILE_EXTENSION)</b>$(NL)$(EXIF.DATE.REGIONAL) "
             "$(EXIF.TIME.REGIONAL) $(GPS.LOCATION.ICON) "
             "$(EXIF.FLASH.ICON)$(NL)<b>$(EXIF.EXPOSURE)</b> • "
             "<b>f/$(EXIF.APERTURE)</b> "
             "• <b>$(EXIF.FOCAL.LENGTH)</b>mm • ISO <b>$(EXIF.ISO)</b>",
             v, markup)
         == "<b>a &amp; b.jpg</b>\n02/29/24 13:04:05  ⚡\n<b>1/125</b> • "
            "<b>f/2.8</b> • <b>35.0</b>mm • ISO <b>200</b>");
  const auto after = capture_variables (store, copy);
  check (expand_variables ("$(RATING.ICONS) $(TITLE) "
                           "$(EXIF.FLASH)$(EXIF.FLASH.ICON)$(SIDECAR_TXT)",
                           after, text)
         == "X new no\nchanged");
}
}

int
main ()
{
  const cases::profile paths;
  _paths ();
  _jobcodes ();
  _lists ();
  _dates ();
  _capture (paths);
}
