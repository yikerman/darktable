/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ui/views/print.hpp"
#include "ops/exposure/settings.h"
#include "session/prepare_import.h"
#include "tests/unit/DESK/steps.h"
#include "tests/unit/INPUT/fixtures.h"
#include "tests/unit/support/edits.h"
#include "tests/unit/support/profile.h"

using namespace dt;
using cases::check;
using enum handoff_status;

static void
_style (const cases::profile &paths, catalog_store &db, edit_events &events)
{
  auto path = paths.output / "print.tif";
  cases::write_chart (path);
  auto photo = prepare_import (path);
  auto image = *photo.defaults;
  constexpr instance_id owner{ 10 };
  constexpr mask_id part{ 15 };
  image.stack = { { owner, exposure_settings{ 1.f }, true, part } };
  image.stack.front ().mask_locked = true;
  image.masks.emplace (part, mask{ owner, .25f });
  photo.defaults = cases::valid (image);
  const auto id = import_photos (db, events, std::array{ photo }).front ();
  const auto version = find_version (db, id).value ();
  edit fragment{};
  fragment.stack = { { { 1 }, exposure_settings{ 2.f } } };
  save_style (db, "raise", cases::fragment (fragment));
  printing::layout layout;
  layout.boxes = { { version } };
  layout.style = "raise";
  for (const bool append : { true, false })
    {
      layout.append = append;
      const auto sheet = printing::capture (db, layout);
      const auto &proof = *sheet.photos.at (id).root;
      check (proof.stack.size () == 1);
      const auto &item = proof.stack.front ();
      check (item.params == exposure_settings{ 2.f });
      check (item.mask_locked && item.coverage == part);
      check (std::get<float> (proof.masks.at (part).value) == .25f);
      check (find_version (db, id)->head == version.head
             && *load_owned_revision (db, *version.head).root == image);
    }
}

int
main (int argc, char **)
{
  cases::profile paths;
  catalog_store db (paths.database);
  edit_events events;
  if (argc > 1)
    {
      _style (paths, db, events);
      return 0;
    }

  gtk_init ();
  work_queue workers{ 2 };
  browse_session browse;
  browse.refresh (db);
  unsigned copies = 0;
  const handoff_destination service{
    "cups:studio", false,
    [&] (const handoff_request &, std::stop_token) -> handoff_status
      {
        ++copies;
        throw std::runtime_error ("receipt lost after spooling");
      }
  };
  auto submit = [&] (const char *id)
    {
      check (deliver_handoff (db, { id, service.id, { 42 } }, service)
             == unknown);
    };
  submit ("first");
  submit ("second");
  auto *window = GTK_WINDOW (gtk_window_new ());
  auto *root = GTK_WIDGET (window);
  auto mount = [&]
    {
      auto mounted = std::make_unique<print_view> (
          paths.database, browse, events, workers,
          std::make_shared<render_dispatch> (),
          bind_target ({ DT_COLORSPACE_LIN_REC709, "",
                         DT_INTENT_RELATIVE_COLORIMETRIC, 0, 203 }),
          printing::service{});
      gtk_window_set_child (window, mounted->widget ());
      gtk_window_present (window);
      cases::wait ([&] { return cases::button (root, "it was printed"); });
      return mounted;
    };
  {
    auto view = mount ();
    submit ("another");
    cases::click (root, "it was printed");
    check (find_handoff (db, "first")->status == delivered);
    check (find_handoff (db, "second")->status == unknown);
    check (find_handoff (db, "another")->status == unknown);
    gtk_window_set_child (window, nullptr);
  }
  {
    auto view = mount ();
    check (copies == 3);
    cases::click (root, "it was not printed");
    check (find_handoff (db, "another")->status == undelivered);
    check (find_handoff (db, "second")->status == unknown);
    cases::click (root, "it was printed");
    check (unresolved_handoffs (db).size () == 1);
    check (find_handoff (db, "second")->status == delivered);
    check (!cases::button (root, "it was printed"));
    gtk_window_set_child (window, nullptr);
  }
  gtk_window_destroy (window);
  auto reopened = catalog_store::existing (paths.database);
  check (retry_handoff (reopened, "first", service) == delivered
         && copies == 3);
}
