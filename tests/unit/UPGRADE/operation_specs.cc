/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

// stands in for the generated list of operations, at a version chosen by the
// test
#include "tests/unit/UPGRADE/sample.h"

namespace dt::ops
{
extern const operation_spec exposure_spec, overlay_spec;
}

namespace dt
{
std::uint32_t cases::sample_version = last_sample;

// new edits start balanced, but saved ones never were
static void
_add_balance (operation_fields &fields)
{
  fields.emplace ("balance", 0.f);
}

static void
_rename_amount (operation_fields &fields)
{
  rename_field (fields, "amount", "strength");
  std::get<float> (fields.at ("strength")) /= 100;
}

// the hard mode was a full balance
static void
_remove_mode (operation_fields &fields)
{
  if (std::get<std::int32_t> (fields.at ("mode")) == 1)
    fields.at ("balance") = 1.f;
  fields.erase ("mode");
}

static operation_spec
_sample (std::uint32_t version)
{
  // no struct fits all versions, so the settings are the fields themselves
  operation_spec spec;
  spec.name = spec.label = "sample";
  spec.model = color_model::rgb;
  spec.read = [] (const operation_fields &saved)
    { return std::optional (typed_settings (saved)); };
  spec.write
      = [] (const typed_settings &x) { return x.as<operation_fields> (); };
  spec.fields = {
    { .key = "clip", .label = "clip", .initial = false },
    { .key = "curve",
      .label = "curve",
      .initial = std::vector<float>{ 0, 1 } },
    { .key = "lut", .label = "lut", .initial = std::optional<asset_id>{} },
    { .key = "note", .label = "note", .initial = std::string ("plain") }
  };
  if (version < 3)
    spec.fields.push_back (
        { .key = "amount", .label = "amount", .initial = 10.f, .max = 100 });
  else
    spec.fields.push_back (
        { .key = "strength", .label = "strength", .initial = .1f });
  if (version >= 2)
    spec.fields.push_back (
        { .key = "balance", .label = "balance", .initial = .5f });
  if (version < 4)
    spec.fields.push_back ({ .key = "mode",
                             .label = "mode",
                             .initial = 0,
                             .choices = { "soft", "hard" } });
  spec.upgrades = { _add_balance, _rename_amount, _remove_mode };
  spec.upgrades.resize (version - 1);
  return spec;
}

std::span<const operation_spec *const>
operations ()
{
  static const operation_spec versions[]{ _sample (1), _sample (2),
                                          _sample (3), _sample (4) };
  static std::array entries{ &versions[0], &ops::exposure_spec,
                             &ops::overlay_spec };
  entries[0] = &versions[cases::sample_version - 1];
  return entries;
}
}
