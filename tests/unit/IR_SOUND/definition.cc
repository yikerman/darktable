/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ir/operation_definition.hpp"

#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <source_location>
#include <sys/wait.h>
#include <unistd.h>

using namespace dt;

namespace
{
enum class mode
{
  soft,
  hard
};

struct entry
{
  float size = 1;
  mask_point place{ 0, 0 };
  bool operator== (const entry &) const = default;
};

struct sample_settings
{
  static constexpr auto name = "sample";
  float amount = 2;
  std::int32_t count = 3;
  mode kind = mode::hard;
  bool on = true;
  std::string note = "plain";
  std::array<float, 3> color{ 1, 2, 3 };
  std::vector<entry> entries{};
  std::optional<asset_id> file{};
  drawn_shape shape = ellipse{ { .5f, .5f }, .1f, .1f };
  float low = 0, high = 1;
  bool operator== (const sample_settings &) const = default;
};

struct other_settings
{
  [[maybe_unused]] static constexpr auto name = "other";
};

using s = sample_settings;

std::vector<field<s>>
_fields ()
{
  const std::vector<field<entry>> entries{
    { "size", &entry::size, "size", 0, 9 },
    { "y", [] (auto &e) -> auto & { return e.place.y; }, "y" }
  };
  return { { "amount", &s::amount, "amount", 0, 5 },
           { "count", &s::count, "count", 1, 4 },
           { .key = "kind",
             .value = &s::kind,
             .label = "kind",
             .choices = { "soft", "hard" } },
           { "on", &s::on, "on" },
           { "note", &s::note, "note" },
           { "color", &s::color, "color" },
           { .key = "entries",
             .value = { &s::entries, entries },
             .label = "entries" },
           { "file", &s::file, "file" },
           { "shape", &s::shape, "shape" },
           { "low", &s::low, "low" },
           { "high", &s::high, "high" } };
}

const operation_spec &
_spec ()
{
  static const operation_spec spec
      = operation_definition<s>{ .label = "sample",
                                 .model = color_model::rgb,
                                 .fields = _fields (),
                                 .valid
                                 = [] (const s &x) { return x.low < x.high; },
                                 .order = 1,
                                 .presets = { { "more", { .amount = 4 } } } };
  return spec;
}

void
_check (bool good, std::source_location at = std::source_location::current ())
{
  if (good)
    return;
  std::fprintf (stderr, "line %u failed\n", at.line ());
  std::exit (1);
}

// a broken contract ends the process
bool
_traps (auto action)
{
  std::fflush (nullptr);
  const auto child = fork ();
  if (!child)
    {
      std::freopen ("/dev/null", "w", stderr);
      std::signal (SIGILL, SIG_DFL);
      action ();
      _exit (0);
    }
  int status = 0;
  return waitpid (child, &status, 0) == child && WIFSIGNALED (status);
}
}

namespace dt
{
std::span<const operation_spec *const>
operations ()
{
  static const operation_spec *const entries[]{ &_spec () };
  return entries;
}
}

int
main ()
{
  const s changed{ .amount = 3,
                   .count = 1,
                   .kind = mode::soft,
                   .on = false,
                   .note = "other",
                   .color = { 4, -5, 6 },
                   .entries = { { 7, { 0, .5f } }, { 8 } },
                   .file = asset_id{},
                   .shape = gradient{ { .1f, .2f }, .3f, .4f },
                   .low = .25f };
  const operation_values saved = changed;
  _check (saved.name == "sample" && valid_operation (saved)
          && saved.as<s> () == changed);
  _check (saved.get ("amount") == 3 && saved.get<std::int32_t> ("kind") == 0
          && saved.get<std::vector<float>> ("color")
                 == std::vector<float>{ 4, -5, 6 });
  _check (defaults ("sample").as<s> () == s{});
  _check (preset ("sample", _spec ().presets[0]).as<s> () == s{ .amount = 4 });

  // a missing, additional, mistyped or unfit field is refused as a whole
  const auto refused = [&] (auto change)
    {
      auto values = saved;
      change (values.fields);
      return !bind_operation (values);
    };
  for (const auto &[key, unused] : saved.fields)
    {
      _check (refused ([&] (auto &f) { f.erase (key); }));
      _check (refused (
          [&] (auto &f)
            {
              if (key == "note")
                f.at (key) = 1.f;
              else
                f.at (key) = std::string ("text");
            }));
    }
  _check (refused ([] (auto &f) { f.emplace ("more", 1.f); }));
  for (const float bad : { -1.f, 5.5f, NAN, INFINITY })
    _check (refused ([&] (auto &f) { f.at ("amount") = bad; }));
  for (const int bad : { 0, 5 })
    _check (refused ([&] (auto &f) { f.at ("count") = bad; }));
  // the range of a choice is that of its names
  for (const int bad : { -1, 2 })
    _check (refused ([&] (auto &f) { f.at ("kind") = bad; }));
  _check (
      refused ([] (auto &f) { f.at ("color") = std::vector<float>{ 1, 2 }; }));
  _check (refused ([] (auto &f)
                     { f.at ("color") = std::vector<float>{ 1, 2, NAN }; }));
  _check (refused ([] (auto &f) { f.at ("shape") = drawn_shape (stroke{}); }));
  _check (refused (
      [] (auto &f)
        {
          std::get<std::vector<operation_record>> (f.at ("entries"))[1]
              .fields.at ("size") = 10.f;
        }));
  // and a rule between fields
  _check (refused ([] (auto &f) { f.at ("high") = .125f; }));

  // a defect of the program ends it: settings read as those of another
  // operation, or a definition that cannot work
  _check (!_traps ([&] { (void)saved.as<s> (); }));
  _check (_traps (
      [&]
        {
          auto values = saved;
          values.name = "other";
          (void)values.as<s> ();
        }));
  _check (_traps ([&] { (void)typed_settings (s{}).as<other_settings> (); }));
  const auto define = [] (operation_definition<s> definition)
    {
      definition.order = 1;
      (void)operation_spec (definition);
    };
  _check (_traps (
      [&]
        {
          const operation_definition<s> unplaced{ "a", color_model::rgb,
                                                  _fields () };
          (void)operation_spec (unplaced);
        }));
  _check (!_traps ([&] { define ({ "a", color_model::rgb, _fields () }); }));
  _check (_traps (
      [&]
        {
          auto fields = _fields ();
          fields[2].choices.clear ();
          define ({ "a", color_model::rgb, fields });
        }));
  _check (_traps (
      [&]
        {
          auto fields = _fields ();
          fields[0].max = 1; // below its default
          define ({ "a", color_model::rgb, fields });
        }));
  _check (_traps (
      [&]
        {
          define ({ .label = "a",
                    .model = color_model::rgb,
                    .fields = _fields (),
                    .presets = { { "bad", { .amount = 9 } } } });
        }));
  _check (_traps (
      [&]
        {
          define ({ .label = "a",
                    .model = color_model::rgb,
                    .fields = _fields (),
                    .geometry = [] (const s &, const operation_frame &in)
                      { return unchanged (in.bounds); } });
        }));
}
