/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ui/masks/layouts.h"
#include "ir/edit_codec.h"
#include "ops/exposure/settings.h"
#include "tests/unit/support/edits.h"
#include "tests/unit/support/profile.h"

#include <fstream>
#include <glib.h>
#include <source_location>

using namespace dt;
using namespace dt::masks;

static void
check (bool ok, std::source_location at = std::source_location::current ())
{
  if (!ok)
    g_error ("mask preset failed at %u", at.line ());
}
int
main ()
{
  cases::profile paths;
  auto lib = load_presets (paths.home);
  check (lib.presets.size () == 4);
  check (lib.initial ("drawn").front ().rule == DT_MASKS_COMBINE_SCREEN);
  const auto combined = lib.initial ("drawn_parametric");
  check (combined.size () == 3);
  check (combined[1].name == "parametric"
         && combined[1].rule == DT_MASKS_COMBINE_PRODUCT);
  check (combined[2].name == "drawn"
         && combined[2].rule == DT_MASKS_COMBINE_SCREEN);
  check (combined[1].note == "parametric/mask"
         && combined[2].note == "drawn/mask");
  const auto minus = lib.initial ("mask_intersect_subtract");
  check (minus.size () == 4 && minus[3].parent == 1
         && minus[1].note == "drawn_parametric/mask");
  check (lib.notes.at (minus[1].note).size () >= 5);
  check (lib.initial ("missing").front ().rule == DT_MASKS_COMBINE_MAXIMUM);
  constexpr instance_id id{ 1 };
  edit image{};
  image.stack = { { id, exposure_settings{} } };
  std::int64_t last = 0;
  const auto apply
      = [&] (const layout &nodes, apply_mode mode, std::string label = "")
    {
      tree t (image, image.stack.front (), last);
      const auto selected
          = apply_layout (t, row{ t.root () }, nodes, mode, label);
      image.stack.front ().coverage = t.change.coverage;
      for (const auto &[key, m] : t.change.changes)
        image.masks.insert_or_assign (key, m);
      return selected;
    };
  auto selected = apply (combined, apply_mode::replace);
  check (selected.parent == image.stack.front ().coverage
         && selected.index == 0);
  image.masks.at (selected.id).name = "clouds";
  auto saved = decode_edit (encode_edit (cases::valid (image)));
  check (std::get<mask_group> (saved->masks.at (selected.id).value).note
         == "parametric/mask");
  const auto root = *image.stack.front ().coverage;
  auto own = decode_layout (encode_layout (groups (*saved, root)));
  check (own[1].name == "clouds" && own[1].note.empty ()
         && own.front ().note.empty ());
  auto nested = apply (own, apply_mode::add, "composite");
  check (nested.parent == root
         && image.masks.at (nested.id).name == "composite");
  const auto &g = std::get<mask_group> (image.masks.at (root).value);
  check (g.members.size () == 3 && g.combine == DT_MASKS_COMBINE_PRODUCT);
  apply (minus, apply_mode::merge);
  check (g.members.size () == 4 && g.combine == DT_MASKS_COMBINE_PRODUCT);
  apply (own, apply_mode::replace);
  check (g.members.size () == 2 && g.note.empty ());
  auto file = paths.home / "masks_group_presets.json";
  std::ofstream (file) << R"({"version":1,"presets":[
   {"id":"outer","name":"O","mask":{"preset":"inner","operator":"minimum","opacity":0.3}},
   {"id":"inner","name":"I","mask":{"notes":["demo"],"groups":[{"id":"foo","name":"inside","notes":["abc"]}]}}
 ]})";
  auto alt = load_presets (paths.home);
  auto o = alt.initial ("outer");
  check (o.size () == 2 && o[0].note == "inner/mask"
         && o[1].note == "inner/foo");
  check (o[0].opacity == .3f && o[0].rule == DT_MASKS_COMBINE_MINIMUM);
  check (alt.notes.at (o[1].note)[0] == "abc");
  for (const char *bad :
       { R"({"groups":[false]})", R"({"preset":"outer"})",
         R"({"operator":"unavailable"})", R"({"notes":[[2]]})" })
    {
      try
        {
          parse_presets (
              std::string (
                  R"({"version":1,"presets":[{"id":"outer","name":"bad","mask":)")
              + bad + "}]}");
          return 1;
        }
      catch (const std::invalid_argument &)
        {
        }
    }
}
