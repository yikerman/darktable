/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "catalog/catalog_schema/sql.h"
#include "catalog/edit_style.h"
#include "catalog/portable.h"
#include "ir/edit_codec.h"
#include "ops/exposure/settings.h"
#include "ops/overlay/settings.h"
#include "session/session_store.h"
#include "tests/unit/UPGRADE/stored.h"
#include "tests/unit/support/edits.h"
#include "tests/unit/support/profile.h"

#include <algorithm>

using namespace dt;
namespace fs = std::filesystem;

// the same two instances as authored at each version of the operation
static edit
_authored (std::uint32_t version)
{
  switch (version)
    {
    case 1:
      return cases::sample_edit ({ { "amount", 40.f }, { "mode", 1 } },
                                 { { "amount", 60.f }, { "mode", 0 } });
    case 2:
      return cases::sample_edit (
          { { "amount", 40.f }, { "mode", 1 }, { "balance", .25f } },
          { { "amount", 60.f }, { "mode", 0 }, { "balance", .75f } });
    case 3:
      return cases::sample_edit (
          { { "strength", .3f }, { "mode", 1 }, { "balance", .25f } },
          { { "strength", .2f }, { "mode", 0 }, { "balance", .75f } });
    default:
      return cases::sample_edit ({ { "strength", .3f }, { "balance", .25f } },
                                 { { "strength", .2f }, { "balance", .75f } });
    }
}

static edit
_current (float first, float balance, float second, float other)
{
  return cases::sample_edit ({ { "strength", first }, { "balance", balance } },
                             { { "strength", second }, { "balance", other } });
}

static std::string
_failure (auto action)
{
  try
    {
      action ();
    }
  catch (const std::invalid_argument &e)
    {
      return e.what ();
    }
  return {};
}

static auto
_rows (catalog_store &store)
{
  std::vector<std::vector<std::uint8_t>> result;
  statement rows (store, "SELECT edit FROM revisions WHERE id<=2 UNION ALL "
                         "SELECT edit FROM styles WHERE id<=2");
  while (rows.step ())
    result.emplace_back (rows.blob (0).begin (), rows.blob (0).end ());
  return result;
}

static int
_decode ()
{
  const fs::path dir = DT_FIXTURES;
  const edit expected[]{ _current (.4f, 1, .6f, 0),
                         _current (.4f, 1, .6f, .75f),
                         _current (.3f, 1, .2f, .75f),
                         _current (.3f, .25f, .2f, .75f) };
  for (std::uint32_t encoding = oldest_encoding; encoding <= edit_encoding;
       ++encoding)
    for (std::uint32_t version = 1; version <= cases::last_sample; ++version)
      {
        const auto stored = cases::read_bytes (
            dir / ("encoding-" + std::to_string (encoding))
            / ("sample-" + std::to_string (version) + ".edit"));
        const auto image = decode_edit (stored);
        if (*image != expected[version - 1])
          return 2;
        const auto saved = encode_edit (image);
        if (*decode_edit (saved) != *image
            || encode_edit (decode_edit (saved)) != saved)
          return 3;

        // the build that stored it reads its own values, an earlier one reads
        // nothing
        cases::sample_version = version;
        if (*decode_edit (stored) != _authored (version)
            || (encoding == edit_encoding
                && encode_edit (cases::valid (_authored (version))) != stored))
          return 4;
        if (version > 1)
          {
            --cases::sample_version;
            if (_failure ([&] { decode_edit (stored); }).find ("newer version")
                == std::string::npos)
              return 5;
          }
        cases::sample_version = cases::last_sample;
      }

  // a damaged field is an invalid edit in every step that meets it
  auto damaged = cases::read_bytes (
      dir / ("encoding-" + std::to_string (edit_encoding)) / "sample-1.edit");
  *std::ranges::search (damaged, std::string_view ("amount")).begin () = 'b';
  if (_failure ([&] { decode_edit (damaged); }).empty ())
    return 6;
  auto values = cases::sample_values (
      { { "strength", 1.f }, { "balance", 0.f }, { "mode", 1.f } });
  if (_failure ([&] { upgrade_operation (values, 3); }).empty ())
    return 7;
  values = cases::sample_values (
      { { "amount", 1.f }, { "strength", 1.f }, { "mode", 1 } });
  if (_failure ([&] { upgrade_operation (values, 1); }).empty ())
    return 8;
  if (defaults ("sample").get ("balance") != .5f)
    return 9;
  return 0;
}

// a catalog and a portable document of an earlier schema, with operations at
// their first version
static int
_catalog (const cases::profile &paths)
{
  cases::restore_dump (paths.database, "catalog-5.sql");
  const auto portable = paths.output / "portable";
  cases::restore_dump (portable, "portable-5.sql");
  const auto portable_bytes = cases::read_bytes (portable);

  const revision_id first{ 1 }, head{ 2 };
  const version_id photo{ 1 };
  const auto old = _current (.4f, 1, .6f, 0);
  auto latest = old;
  latest.stack[0].params.fields["strength"] = .8f;
  latest.stack.push_back (
      { instance_id{ 9 }, overlay_settings{ { first, instance_id{ 4 } } } });

  edit_events events;
  catalog_store store (paths.database);
  const auto rows = _rows (store);
  if (rows.size () != 4)
    return 10;
  auto session = document_session::open (store, photo);
  if (session.dirty () || *session.editor.current () != latest
      || *session.resources.revisions.at (first) != old)
    return 11;

  // saving refers to a stored revision whose bytes no longer match its current
  // encoding
  auto next = latest;
  next.stack[1].enabled = true;
  if (session.editor.apply (cases::valid (next)) != edit_result::changed
      || !session.save (store, events))
    return 12;
  const auto saved = *session.version ().head;
  const auto reopened = load_owned_revision (store, saved);
  if (*reopened.root != next
      || *reopened.resources.revisions.at (first) != old)
    return 13;
  {
    statement row (store, "SELECT edit FROM revisions WHERE id=?",
                   saved.value);
    row.step ();
    if (!std::ranges::equal (row.blob (0), encode_edit (cases::valid (next))))
      return 14;
  }

  const auto style = load_style (store, "look");
  const edit_fragment fragment{ latest.stack, latest.masks };
  if (*style.fragment != fragment)
    return 15;
  const auto boost = load_preset (store, "exposure", "boost");
  if (boost.values
          != exposure_settings{ .ev = 2,
                                .black = -.5f,
                                .gain_after_black = true }
      || boost.keys != std::vector<std::string>{ "ev" })
    return 16;
  save_style (store, "again", style.fragment, style.resources);
  if (*load_style (store, "again").fragment != fragment)
    return 17;

  // return to an earlier build's revision through the version and through undo
  {
    catalog_write tx (store);
    statement (tx, "UPDATE versions SET head=? WHERE id=1", head.value).run ();
    tx.commit ();
  }
  const auto change = apply_style (
      store, events, std::array{ *find_version (store, photo) }, style);
  if (!change
      || load_owned_revision (store, change->updates[0].after)
                 .root->stack.size ()
             != 6)
    return 18;
  if (!undo_style (store, events, *change)
      || find_version (store, photo)->head != head
      || *load_owned_revision (store, head).root != latest
      || *load_owned_revision (store, first).root != old)
    return 19;

  const auto imported = import_portable (store, events, portable);
  const auto received = load_revision (store, imported.head);
  const auto link = layer_of (received.root->stack[2].params)->revision;
  layer_of (next.stack[2].params)->revision = link;
  next.stack[1].enabled = false;
  if (*received.root != next || *received.resources.revisions.at (*link) != old
      || !received.resources.originals.at (old.source))
    return 20;
  if (_rows (store) != rows || cases::read_bytes (portable) != portable_bytes)
    return 21;

  // an earlier build explains what it cannot read and leaves it alone
  const auto bytes = cases::read_bytes (paths.database);
  cases::sample_version = 3;
  if (_failure ([&] { load_owned_revision (store, saved); })
          .find ("newer version")
      == std::string::npos)
    return 22;
  if (_failure ([&] { load_style (store, "again"); }).find ("newer version")
      == std::string::npos)
    return 23;
  if (validate_fragment (fragment))
    return 24;
  load_owned_revision (store, head);
  cases::sample_version = cases::last_sample;
  if (cases::read_bytes (paths.database) != bytes)
    return 25;
  return 0;
}

int
main (int argc, char **argv)
{
  if (argc == 2)
    {
      for (cases::sample_version = 1;
           cases::sample_version <= cases::last_sample;
           ++cases::sample_version)
        cases::write_bytes (
            fs::path (argv[1])
                / ("sample-" + std::to_string (cases::sample_version)
                   + ".edit"),
            encode_edit (cases::valid (_authored (cases::sample_version))));
      return 0;
    }
  const cases::profile paths;
  if (const int failed = _decode ())
    return failed;
  return _catalog (paths);
}
