/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ir/revision_refs.h"
#include "ops/exposure/settings.h"
#include "ops/overlay/settings.h"

#include <stdexcept>

using namespace dt;

static bool
_rejects (auto test)
{
  try
    {
      test ();
    }
  catch (const std::invalid_argument &)
    {
      return true;
    }
  return false;
}

int
main ()
{
  const pinned_source a (std::array<std::uint8_t, 1>{ 1 }),
      b (std::array<std::uint8_t, 1>{ 2 });
  const pinned_asset matte (std::array<std::uint8_t, 1>{ 3 });
  constexpr revision_id other{ 24 }, third{ 42 };
  constexpr instance_id first{ 1 }, last{ 9 };
  constexpr mask_id shape{ 13 };
  edit nested{};
  nested.source = b.id ();
  nested.stack = { { first, exposure_settings{} },
                   { last, exposure_settings{}, true, shape } };
  nested.masks = { { shape, { first, matte.id () } } };
  edit main{};
  main.source = a.id ();
  main.stack = { { first, exposure_settings{} },
                 { last, overlay_settings{ { other, {} } } } };
  revision_resources all{ { { other, std::make_shared<const edit> (nested) } },
                          { { matte.id (), matte } },
                          { { a.id (), a }, { b.id (), b } } };
  auto root = std::make_shared<const edit> (main);
  auto captured = resolve_render (root, all);
  root.reset ();
  if (captured.order.size () != 2
      || captured.order.front () != revision_stage{ other, {} }
      || captured.order.back () != revision_stage{})
    return 1;
  main.stack.back ().enabled = false;
  root = std::make_shared<const edit> (main);
  all.originals.at (b.id ()).reset ();
  const auto saved = resolve_authored (root, all);
  if (saved.resources.originals.at (b.id ())
      || !saved.resources.assets.contains (matte.id ()))
    return 2;
  if (!resolve_render (root, all).resources.revisions.empty ())
    return 3;
  if (!_rejects ([&] { resolve_render (captured.root, all); }))
    return 4;

  main.stack.back () = { last, overlay_settings{ { other, first } } };
  root = std::make_shared<const edit> (main);
  all.originals.at (b.id ()) = b;
  all.assets.clear ();
  if (!resolve_render (root, all).resources.assets.empty ())
    return 5;
  if (!_rejects ([&] { resolve_authored (root, all); }))
    return 6;

  nested.stack = { { first, overlay_settings{ { third, {} } } } };
  nested.masks.clear ();
  all.revisions[other] = std::make_shared<const edit> (nested);
  nested.stack = { { last, overlay_settings{ { other, first } } } };
  all.revisions[third] = std::make_shared<const edit> (nested);
  if (!_rejects ([&] { resolve_render (root, all); }))
    return 7;
  main.stack.back () = { last, overlay_settings{ { {}, first } } };
  all.revisions.clear ();
  if (resolve_render (std::make_shared<const edit> (main), all).order.size ()
      != 2)
    return 8;

  all = {};
  const auto &retained = captured.resources;
  if (retained.assets.at (matte.id ()).bytes ().front () != 3
      || retained.originals.at (b.id ())->bytes ().front () != 2
      || retained.revisions.at (other)->stack.back ().coverage != shape)
    return 9;
}
