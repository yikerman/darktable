/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "catalog/browse.h"
#include "catalog/map_regions.h"
#include "catalog/photo_groups.h"
#include "catalog/revision.h"
#include "ops/exposure/settings.h"
#include "tests/unit/RECORDS/state.h"
#include "tests/unit/support/edits.h"

#include <algorithm>
#include <fstream>
#include <iostream>

using namespace dt;
using cases::check;
using p = collection_property;
using op = comparison;
namespace fs = std::filesystem;

int
main ()
{
  cases::profile paths;
  catalog_store db (paths.database);
  edit_events events;
  std::string name = "O'Brien_%";
  std::vector<std::uint8_t> blob{ 7, 8, 9 };
  std::vector<statement::value> args{ std::string_view (name),
                                      std::span<const std::uint8_t> (blob) };
  statement bound (db, "SELECT ?1,?2",
                   std::span<const statement::value> (args));
  args.clear ();
  name.assign (20, 'x');
  blob.assign (3, 1);
  check (bound.step () && bound.text (0) == "O'Brien_%"
         && std::ranges::equal (bound.blob (1), std::array{ 7, 8, 9 }));
  check (!bound.step ());

  const auto folder = paths.output / "O'Brien_%", other = paths.output / "OX";
  fs::create_directory (folder);
  fs::create_directory (other);
  auto add = [&] (const fs::path &file)
    {
      std::ofstream (file) << file.filename ();
      return import_source (db, events, file);
    };
  const auto a = add (folder / "z_%.jpg"), b = add (other / "b.jpg"),
             c = add (folder / "a.jpg");
  using ids = std::vector<version_id>;
  const auto av = *find_version (db, a);
  change_facts (db, events, std::array{ a },
                { .rating = 4,
                  .labels = { { 1, true }, { 3, true } },
                  .tags = { { "O'Brien_%|x", true }, { "extra", true } },
                  .metadata = { { "make", "Nikon" },
                                { "model", "D5" },
                                { "lens", "Nikkor" },
                                { "aperture", "2.81" },
                                { "exposure", "0.008" },
                                { "iso", "400" },
                                { "focal_length", "35.2" },
                                { "capture_time", "2024-06-02T11:34:56.789" },
                                { "white_balance", "sun" },
                                { "flash", "off" },
                                { "exposure_program", "manual" },
                                { "metering_mode", "spot" },
                                { "width", "600" },
                                { "height", "400" },
                                { "gps", "1,2" },
                                { "exposure_bias", "0.33333" },
                                { "title", "Z_%" },
                                { "description", "alpha" } } });
  change_facts (db, events, std::array{ b },
                { .rating = 3,
                  .rejected = true,
                  .labels = { { 2, true } },
                  .tags = { { "O'BrienXX|x", true } },
                  .metadata = { { "capture_time", "2023-03-22T10:00:00" },
                                { "iso", "100" },
                                { "title", "A" },
                                { "description", "zeta" },
                                { "width", "300" },
                                { "height", "400" } } });
  define_tags (
      db, events,
      std::array{ tag_definition{ "extra", false, false, { "synonym" } } });
  const auto area = geo::save_region (
      db, events, { "place", geo::shape::rectangle, { { 0, 0 }, { 2, 4 } } });
  edit image;
  image.source = av.source;
  image.stack = { { { 1 }, exposure_settings{ 1 } } };
  const auto head = save_revision (
      db, events, av, cases::valid (image),
      { {}, {}, { { av.source, pinned_source::read (folder / "z_%.jpg") } } });
  check (bool (head));
  {
    catalog_write tx (db);
    statement (tx, "INSERT INTO locations(source,path,offline) VALUES(?,?,1)",
               av.source.bytes, (paths.output / "offline").native ())
        .run ();
    statement (tx, "UPDATE versions SET imported=NULL,changed=NULL").run ();
    statement (
        tx,
        "UPDATE versions SET imported=1704067200000, changed=1704067200000, "
        "printed=1704067200000,exported=1704067200000 WHERE id=?",
        a.value)
        .run ();
    tx.commit ();
  }
  const auto run = [&] (const browse_query &q)
    {
      ids result;
      for (const auto &row : collect (db, q, decode_edit))
        result.push_back (row.id);
      return result;
    };
  const auto test
      = [&] (collection_test t, ids expected,
             std::source_location line = std::source_location::current ())
    {
      const auto q = browse_query{ .rules = { { t } } };
      const auto got = run (q);
      if (got != expected)
        std::cerr << "property " << int (t.property) << " : " << rule_text (t)
                  << '\n';
      check (got == expected, line);
      check (q == decode_collection (encode_collection (q)), line);
    };
  test ({ p::film_roll, op::equal, folder.string () }, { a, c });
  test ({ p::folder, op::subtree, paths.output.string () }, { a, b, c });
  test ({ p::folder, op::descendants, paths.output.string () }, { a, b, c });
  test ({ p::filename, op::contains, "_%" }, { a });
  test (parse_rule (p::filename, "b,a/jpg"), { b, c });
  test (parse_rule (p::filename, "/jpg"), { a, b, c });
  test (parse_rule (p::search, R"("b.jpg")"), { b });
  test (parse_rule (p::search, "ynony"), { a });
  test ({ p::camera, op::equal, "Nikon D5" }, { a });
  test ({ p::lens, op::equal, "Nikkor" }, { a });
  test ({ p::aperture, op::equal, "2.8" }, { a });
  test (parse_rule (p::exposure, "1/125"), { a });
  test ({ p::focal_length, op::equal, "35" }, { a });
  test ({ p::day, op::equal, "2024:06" }, { a });
  test (parse_rule (p::day, "<>2023"), {});
  test ({ p::time, op::equal, "2024:06:02 11:34:56.789" }, { a });
  for (auto prop : { p::changed, p::imported, p::exported, p::printed })
    {
      test ({ prop, op::equal, "2024:01:01" }, { a });
      test ({ prop, op::missing }, { b, c });
    }
  test ({ p::geotagging, op::subtree, "tagged" }, { a });
  test ({ p::geotagging, op::equal, "tagged|place" }, { a });
  check (run ({ .region = area.id }) == ids{ a });
  test ({ p::aspect_ratio, op::equal, "1.50" }, { a });
  test ({ p::tag, op::subtree, "O'Brien_%" }, { a });
  test ({ p::tag, op::missing }, { c });
  test ({ p::color, op::equal, "3" }, { a });
  test ({ p::color, op::equal, "0x8000000a" }, { a });
  test ({ p::color, op::equal, "0x6" }, { a, b });
  test ({ p::color, op::equal, "0x4000" }, { a, c });
  test ({ p::month, op::equal, "3,6" }, { a, b });
  test ({ p::metadata, op::equal, "Z_%", "", "title" }, { a });
  test ({ p::grouping, op::equal, "leader" }, { a, b, c });
  test ({ p::local_copy, op::equal, "copied locally" }, { a });
  test ({ p::history, op::equal, "altered" }, { a });
  test ({ p::module, op::equal, "exposure" }, { a });
  test ({ p::order, op::equal, "v5.0" }, { a });
  test (parse_rule (p::rating_range, "[0;4]"), { a, c });
  test ({ p::rating, op::equal, "-1" }, { b });
  test ({ p::search, op::contains, "synonym" }, { a });
  test ({ p::search, op::contains, "O'Brien_%" }, { a, c });
  test ({ p::white_balance, op::equal, "sun" }, { a });
  test ({ p::flash, op::equal, "off" }, { a });
  test ({ p::exposure_program, op::equal, "manual" }, { a });
  test ({ p::metering_mode, op::equal, "spot" }, { a });
  test ({ p::group_id, op::equal, std::to_string (a.value) }, { a });
  test ({ p::exposure_bias, op::equal, "0.33" }, { a });
  test ({ p::month, op::equal, "6" }, { a });
  test ({ p::dimensions, op::equal, "600x400" }, { a });
  test ({ p::iso, op::equal, "100" }, { b });
  test ({ p::iso, op::different, "100" }, { a });
  test ({ p::iso, op::less, "400" }, { b });
  test ({ p::iso, op::at_most, "100" }, { b });
  test ({ p::iso, op::greater, "100" }, { a });
  test ({ p::iso, op::at_least, "400" }, { a });
  test ({ p::iso, op::between, "100", "400" }, { a, b });
  test ({ p::iso, op::missing }, { c });
  test ({ p::iso, op::present }, { a, b });
  const collection_test one{ p::rating, op::equal, "4" },
      two{ p::rating, op::equal, "-1" }, both{ p::iso, op::present };
  using list = std::vector<collection_rule>;
  using enum rule_join;
  for (const auto &outer : list{ { list{ { one }, { two, unite } } },
                                 { list{ { two }, { one, unite } } } })
    {
      check (run ({ .rules = { outer, { one, exclude } } }) == ids{ b });
      check (run ({ .rules = { { one, exclude }, { outer.condition } } })
             == ids{ b });
      check (run ({ .rules = { outer, { both } } }) == ids{ a, b });
    }
  check (run ({ .rules = { { one }, { two, unite }, { one } } }) == ids{ a });
  check (run ({ .rules = { { both } }, .filters = { { one, exclude } } })
         == ids{ b });
  check (count_values (db, {}, p::film_roll).at (folder.string ()) == 2);
  check (count_values (db, {}, p::tag).at ("O'Brien_%|x") == 1);
  check (count_values (db, {}, p::module).at ("exposure") == 1);
  using s = browse_sort;
  const auto sorted = [&] (s key) { return run ({ .sort = key }); };
  check (sorted (s::filename) == ids{ c, b, a });
  check (sorted (s::capture_time) == ids{ c, b, a });
  for (auto key : { s::changed, s::imported, s::printed, s::exported })
    check (sorted (key) == ids{ c, b, a });
  check (sorted (s::rating) == ids{ b, c, a });
  for (auto key : { s::id, s::group, s::custom })
    check (sorted (key) == ids{ a, b, c });
  check (sorted (s::color) == ids{ a, b, c });
  check (sorted (s::path) == ids{ c, a, b });
  check (sorted (s::title) == ids{ c, b, a });
  check (sorted (s::description) == ids{ c, a, b });
  check (sorted (s::aspect_ratio) == ids{ c, b, a });
  check (run ({ .sort = s::changed, .then = { { s::rating } } })
         == ids{ b, c, a });
  const browse_query ties{ .sort = s::changed,
                           .previous = sort_key{ s::capture_time, true } };
  check (run (ties) == ids{ b, c, a });
  check (decode_collection (encode_collection (ties)) == ties);
  check (sorted (s::shuffle) == sorted (s::shuffle));
  bool changes = false;
  for (unsigned seed = 1; seed <= 8; ++seed)
    changes
        |= run ({ .sort = s::shuffle, .seed = seed }) != sorted (s::shuffle);
  check (changes);

  browse_session browse;
  browse.use_edits (decode_edit);
  const browse_query original{ .sort = s::filename,
                               .rules = { { both } },
                               .then = { { s::rating, true } } };
  browse.refresh (db, original);
  check (browse.select ({ browse.generation (), a }));
  const auto frozen = browse.freeze ();
  browse.refresh (db, { .rules = { { two } } });
  check (browse.anchor () == b && frozen.versions == ids{ a });
  check (browse.back (db) && browse.filter () == original
         && browse.anchor () == a);

  {
    catalog_write tx (db);
    statement (
        tx,
        "UPDATE versions SET exported=CASE WHEN id=? THEN unixepoch('now','-2 "
        "hours')*1000 ELSE unixepoch('now','-2 days')*1000 END",
        a.value)
        .run ();
    tx.commit ();
  }
  test (parse_rule (p::exported, "[-0000:00:01 00:00:00;now]"), { a });
  test (parse_rule (p::exported, "[-0000:00:30 00:00:00;now]"), { a, b, c });
  const browse_query shuffled{ .sort = s::shuffle, .seed = 42 };
  browse.refresh (db, shuffled);
  const auto order = browse.page (0, 3);
  browse.refresh (db, { .rules = { { one } } });
  check (browse.back (db) && browse.filter () == shuffled);
  for (std::size_t index = 0; index < 3; ++index)
    check (browse.page (index, 1).cell (0).id == order.cell (index).id);
  check (browse.back (db) && browse.filter () == original);
  save_setting (db, "collections", "quoted _%", encode_collection (original));
  check (
      decode_collection (saved_settings (db, "collections").at ("quoted _%"))
      == original);
  const auto copy = duplicate_version (db, events, a);
  test (parse_rule (p::rating_range, "[-1;1]"), { c });
  test (parse_rule (p::rating_range, "[-1;3]"), { b, c });
  change_facts (db, events, std::array{ c },
                { .metadata = { { "width", "4000" }, { "height", "3000" } } });
  const auto ratios = count_values (db, {}, p::aspect_ratio);
  check (ratios.contains ("1.33"));
  for (const auto &[ratio, count] : ratios)
    check (
        run ({ .rules = { { parse_rule (p::aspect_ratio, ratio) } } }).size ()
        == count);
  const auto separate = add (other / "z_%.jpg");
  check (separate != a && separate != copy
         && find_version (db, separate)->source == av.source
         && version_location (db, separate) == other / "z_%.jpg");
  test ({ p::duplicates, op::equal, "images with duplicates" }, { a, copy });
  test ({ p::duplicates, op::equal, "duplicates only" }, { copy });
  check (count_values (db, {}, p::film_roll).at (other.string ()) == 2);
  const auto other_roll = read_roll (db, other);
  check (other_roll.versions == ids{ b, separate });
  check (read_roll (db, paths.output).versions.empty ());
  const auto parent = read_roll (db, paths.output, true);
  check (parent.versions == ids{ a, b, c, copy, separate });
  check (parent.files.size () == 4);
  const auto moved = paths.output / "New";
  fs::rename (folder, moved);
  const auto roll = read_roll (db, folder);
  check (roll.versions == ids{ a, c, copy });
  check (!relink_roll (db, events, roll, other)
         && read_roll (db, folder) == roll);
  check (relink_roll (db, events, roll, moved));
  check (find_version (db, a)->head == head
         && find_version (db, copy)->head == head);
  check (read_roll (db, moved).versions == roll.versions
         && read_roll (db, folder).files.empty ());
  check (!remove_roll (db, events, roll));
  check (remove_roll (db, events, other_roll));
  check (run ({}) == ids{ a, c, copy } && find_version (db, a)->head == head
         && find_version (db, copy)->head == head
         && !find_version (db, separate)
         && version_location (db, a) == moved / "z_%.jpg"
         && fs::exists (other / "b.jpg") && fs::exists (other / "z_%.jpg"));
  const auto trip = paths.output / "Trip_%", next = paths.output / "Next",
             sibling = paths.output / "Trip_%2";
  fs::create_directories (trip / "Day1");
  fs::create_directories (trip / "Day2");
  fs::create_directory (sibling);
  const auto d = add (trip / "Day1" / "d.jpg"),
             e = add (trip / "Day2" / "e.jpg"), f = add (sibling / "f.jpg");
  const auto days = read_roll (db, trip, true);
  check (days.versions == ids{ d, e });
  fs::rename (trip, next);
  check (relink_roll (db, events, days, next));
  check (read_roll (db, next / "Day1").versions == ids{ d });
  check (read_roll (db, next / "Day2").versions == ids{ e });
  check (remove_roll (db, events, read_roll (db, next, true)));
  check (fs::exists (next / "Day1" / "d.jpg")
         && fs::exists (next / "Day2" / "e.jpg"));
  check (remove_roll (db, events, read_roll (db, moved)));
  check (fs::exists (moved / "a.jpg") && fs::exists (moved / "z_%.jpg")
         && run ({}) == ids{ f });

  const auto g = add (sibling / "g.jpg");
  change_facts (db, events, std::array{ f },
                { .tags = { { "Trips|Boat", true }, { "House", true } } });
  change_facts (db, events, std::array{ g },
                { .tags = { { "trips|boat", true }, { "house", true } } });
  test ({ p::tag, op::equal, "Trips|Boat", {}, "sensitive" }, { f });
  test ({ p::tag, op::equal, "Trips|Boat", {}, "insensitive" }, { f, g });
  test ({ p::tag, op::subtree, "Trips", {}, "sensitive" }, { f });
  test ({ p::tag, op::subtree, "Trips", {}, "insensitive" }, { f, g });
  test ({ p::tag, op::descendants, "Trips", {}, "sensitive" }, { f });
  test ({ p::tag, op::pattern, "Tr%", {}, "sensitive" }, { f });
  test ({ p::tag, op::equal, "Trips|Boat" }, { f });
  check (count_values (db, {}, p::tag, "insensitive")
         == collection_counts{ { "house", 2 }, { "trips|boat", 2 } });
  check (count_values (db, {}, p::tag, "sensitive").size () == 4);
}
