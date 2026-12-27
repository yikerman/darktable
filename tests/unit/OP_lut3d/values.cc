/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "catalog/edit_style.h"
#include "codecs/input.h"
#include "ops/lut3d/settings.h"
#include "runtime/tiles.h"
#include "session/edit_switch.h"
#include "tests/unit/INPUT/fixtures.h"
#include "tests/unit/support/edits.h"
#include "tests/unit/support/operations.h"
#include "tests/unit/support/profile.h"

#include <fstream>
#include <png.h>
#include <source_location>

using namespace dt;

namespace
{
using lut = ops::lut3d_settings;
using enum lut::space;
using enum lut::method;
using rgb = std::array<float, 3>;

void
_check (bool ok, std::source_location at = std::source_location::current ())
{
  if (!ok)
    throw std::runtime_error ("failed at line " + std::to_string (at.line ()));
}

// on the eight vertices, (.25r+.75rg, .5g+.5gb, .75b+.25br)
constexpr auto cube
    = "TITLE \"test\"\r\nLUT_3D_SIZE 2\nDOMAIN_MIN 0 0 0\nDOMAIN_MAX 1 1 1\n"
      "0 0 0\n.25 0 0\n0 .5 0\n1 .5 0\n0 0 .75\n.25 0 1\n0 1 .75\n1 1 1 # "
      "white";

void
_interpolation (backend target, const ops::lut3d_table &table)
{
  std::vector<rgb> points;
  for (float r : { 0.f, .25f, .5f, .75f, 1.f })
    for (float g : { 0.f, .25f, .5f, .75f, 1.f })
      for (float b : { 0.f, .25f, .5f, .75f, 1.f })
        points.push_back ({ r, g, b });
  points.insert (
      points.end (),
      { { .4999f, .5f, .125f }, { .5001f, .5f, .125f }, { -1, 2, .5f } });
  const pixel_rect bounds{ -9, 7, int (points.size ()), 1 };
  auto input = image_buffer::allocate (
      bounds, { color_model::rgb, channel_role::alpha }, { .5 });
  for (int i = 0; i < bounds.width; ++i)
    {
      for (int c = 0; c < 3; ++c)
        input (i - 9, 7, c) = points[i][c];
      input (i - 9, 7, 3) = float (i) / bounds.width;
    }
  const auto bypass
      = cases::apply (lut{}, input, target, memory_budget (1 << 20));
  _check (bypass.pixels.raw () == input.raw ());
  auto context = cases::context_of (input);
  const std::map assets{ std::pair{ table.cube.id (), table.cube } };
  context.assets = &assets;
  for (auto method : { tetrahedral, trilinear, pyramid })
    {
      const lut p{ linear709, method, table.cube.id (), table.level };
      _check (cases::scratch (p, bounds.width, bounds) == 24 * sizeof (float));
      auto out = run_operation (input, present (bind_operation (p)), context,
                                target, memory_budget (1 << 20));
      _check (out.stats.target == target && !out.stats.retry_code
              && out.pixels.grid () == input.grid ());
      for (int i = 0; i < bounds.width; ++i)
        {
          auto sample = points[i];
          for (auto &v : sample)
            v = std::clamp (v, 0.f, 1.f);
          const int axis = sample[0] < std::min (sample[1], sample[2])   ? 0
                           : sample[1] < std::min (sample[0], sample[2]) ? 1
                                                                         : 2;
          for (int c = 0; c < 3; ++c)
            {
              const int next = (c + 1) % 3;
              const float x = sample[c], y = sample[next];
              // a binary product integrates to min on a sorted simplex.
              // on a pyramid only the base face is bilinear
              const float product
                  = method == tetrahedral ? std::min (x, y)
                    : method == pyramid && (c == axis || next == axis)
                        ? sample[axis]
                        : x * y;
              const float expected = std::lerp (product, x, .25f * (c + 1));
              _check (std::abs (out.pixels (i - 9, 7, c) - expected) < 2e-6);
            }
          _check (out.pixels (i - 9, 7, 3) == input (i - 9, 7, 3));
        }
    }
}

void
_files (const std::filesystem::path &dir)
{
  const auto file = dir / "film.cube";
  for (const auto *s :
       { "LUT_1D_SIZE 2\n0 0 0\n1 1 1", "LUT_3D_SIZE 257",
         "LUT_3D_SIZE 1\n0 0 0", "LUT_3D_SIZE 2\n0 0 0", "0 0 0",
         "DOMAIN_MIN 0 1 0\n", "DOMAIN_MAX 1 1 2\n",
         "LUT_3D_SIZE 2\nnan 0 0\n", "LUT_3D_SIZE 2\nLUT_3D_SIZE 2\n" })
    {
      std::ofstream (file) << s << '\n' << cube;
      try
        {
          ops::read_lut3d (file);
        }
      catch (const std::invalid_argument &)
        {
          continue;
        }
      throw std::runtime_error (s);
    }

  const auto shaper = dir / "blue.3dl";
  std::ofstream file3 (shaper);
  file3 << "3DMESH\nMesh 2 8\n0 85 170 255\n";
  for (int r = 0; r < 4; ++r)
    for (int g = 0; g < 4; ++g)
      for (int b = 0; b < 4; ++b)
        file3 << r * 85 << ' ' << g * 85 << ' ' << b * 85 << '\n';
  file3.close ();
  const auto table = ops::read_lut3d (shaper);
  _check (table.level == 4);
  std::array<float, 192> values;
  ops::unpack_lut3d (table.cube, values);
  _check (values[3] == 1.f / 3 && values[3 * 4 + 1] == 1.f / 3
          && values[3 * 16 + 2] == 1.f / 3);

  const auto hald = dir / "chart.PNG";
  std::array<unsigned char, 192> codes{};
  for (unsigned i = 0; i < codes.size (); ++i)
    codes[i] = static_cast<unsigned char> (std::round (values[i] * 255));
  png_image image{};
  image.version = PNG_IMAGE_VERSION;
  image.width = image.height = 8;
  image.format = PNG_FORMAT_RGB;
  _check (png_image_write_to_file (&image, hald.c_str (), 0, codes.data (), 0,
                                   nullptr));
  _check (ops::read_lut3d (hald).cube == table.cube);
  std::array<unsigned short, 192> wide{};
  for (unsigned i = 0; i < codes.size (); ++i)
    wide[i] = 257 * codes[i];
  image.format = PNG_FORMAT_LINEAR_RGB;
  _check (png_image_write_to_file (&image, hald.c_str (), 0, wide.data (), 0,
                                   nullptr));
  _check (ops::read_lut3d (hald).cube == table.cube);
  image.height = 7;
  _check (png_image_write_to_file (&image, hald.c_str (), 0, wide.data (), 0,
                                   nullptr));
  try
    {
      ops::read_lut3d (hald);
    }
  catch (const std::invalid_argument &)
    {
      return;
    }
  throw std::runtime_error ("non-square hald");
}

// multi.gmz stores the eight RGB corners as identity, inverse and a
// constant 127 gray. the fourth plane of the last entry supplies all outputs
void
_archive (const std::filesystem::path &dir)
{
  const auto file = dir / "film $ {choice}.gmz";
  std::filesystem::copy_file (DT_GMZ_FIXTURE, file);
  _check (ops::lut3d_gmic () == bool (DT_EXPECT_GMIC));
  _check (ops::lut3d_supported (file) == ops::lut3d_gmic ());
  if (!ops::lut3d_gmic ())
    {
      try
        {
          ops::read_lut3d (file);
        }
      catch (const std::invalid_argument &e)
        {
          _check (std::string_view (e.what ()).contains ("G'MIC"));
          return;
        }
      throw std::runtime_error ("expected unavailable GMZ decoder");
    }
  const std::vector<std::string> names{ "identity", "invert", "gray2" };
  for (const auto &name : names)
    {
      const auto table = ops::read_lut3d (
          file, name == "identity" ? "previous choice" : name);
      _check (table.level == 48 && table.names == names && table.name == name);
      std::vector<float> values (3 * 48 * 48 * 48);
      ops::unpack_lut3d (table.cube, values);
      for (int i = 0; i < 8; ++i)
        for (int c = 0; c < 3; ++c)
          {
            const float v = (i >> c) & 1;
            const auto expected = name == "gray2"      ? 127.f / 255
                                  : name == "identity" ? v
                                                       : 1 - v;
            const int k
                = 47 * ((i & 1) + 48 * ((i >> 1) & 1) + 48 * 48 * (i >> 2));
            _check (std::abs (values[k * 3 + c] - expected) < 1e-5f);
          }
    }
}

void
_primaries (const std::filesystem::path &dir, backend target)
{
  const auto file = dir / "red.cube";
  {
    std::ofstream stream (file);
    stream << "LUT_3D_SIZE 2\n";
    for (int i = 0; i < 8; ++i)
      stream << "1 0 0\n";
  }
  const auto table = ops::read_lut3d (file);
  const std::map assets{ std::pair{ table.cube.id (), table.cube } };
  auto red = image_buffer::allocate (
      { 0, 0, 1, 1 }, { color_model::rgb, channel_role::alpha });
  red (0, 0, 0) = 1;
  red (0, 0, 1) = red (0, 0, 2) = 0;
  red (0, 0, 3) = .5f;
  constexpr std::array spaces{
    DT_COLORSPACE_SRGB,        DT_COLORSPACE_ADOBERGB,
    DT_COLORSPACE_REC709,      DT_COLORSPACE_LIN_REC709,
    DT_COLORSPACE_LIN_REC2020, DT_COLORSPACE_PROPHOTO_RGB
  };
  for (auto working : { DT_COLORSPACE_LIN_REC709, DT_COLORSPACE_LIN_REC2020,
                        DT_COLORSPACE_PROPHOTO_RGB })
    for (auto space : { srgb, adobe, rec709, linear709, linear2020, prophoto })
      {
        const lut p{ .colorspace = space,
                     .cube = table.cube.id (),
                     .level = 2 };
        auto context = cases::context_of (red, {}, working);
        context.assets = &assets;
        auto result = run_operation (red, present (bind_operation (p)),
                                     context, target, memory_budget (1 << 20));
        const auto expected
            = transformed (rgb_transform (builtin_icc (spaces[int (space)]),
                                          linear_icc (working)),
                           red);
        // ICC colorants are signed 16.16 while the pipe uses unquantized
        // matrices
        for (int c = 0; c < 3; ++c)
          _check (std::abs (result.pixels (0, 0, c) - expected (0, 0, c))
                  < 1e-4f);
      }
}

void
_profiles (const cases::profile &paths, backend target)
{
  const auto file = paths.output / "negative.cube";
  std::ofstream (file) << "LUT_3D_SIZE 2\n1 1 1\n0 1 1\n1 0 1\n0 0 1\n1 1 "
                          "0\n0 1 0\n1 0 0\n0 0 0";
  const auto table = ops::read_lut3d (file);
  const auto source = paths.output / "photo.tif";
  cases::write_chart (source);
  edit_events events;
  catalog_store store (paths.database);
  const auto version = import_source (store, events, source);
  bound_image binding (store, version, events);
  auto &doc = binding.document;
  const auto asset = doc.own (table.cube);
  std::filesystem::remove (file);
  constexpr instance_id id{ 1 };
  const auto send = [&] (edit_command command)
    {
      _check (binding.actions.send (doc.editor.id (), std::move (command))
              == action_result::changed);
    };
  send (set_colors{ { .working = DT_COLORSPACE_LIN_REC709 } });
  send (add_default{ { id, lut{} } });
  save_preset (
      store, "linear",
      { lut{ linear709, trilinear }, { "colorspace", "interpolation" } });
  const auto preset = load_preset (store, "lut3d", "linear");

  for (auto space : { srgb, adobe, rec709, linear709, linear2020, prophoto })
    for (auto method : { tetrahedral, trilinear, pyramid })
      {
        const lut p{ space, method, asset, 2, "negative.cube" };
        const auto before = doc.editor.current ();
        send (replace_settings{ id, p });
        send (undo{});
        _check (*doc.editor.current () == *before);
        send (redo{});
        _check (doc.save (store, events));
        const auto saved = read_document (store, version);
        _check (saved.resources.assets.at (asset) == table.cube
                && saved.root->stack.back ().params == operation_values (p));
        const auto choice = present (apply_preset (*saved.root, id, preset));
        _check (choice->stack.back ().params
                == operation_values (
                    lut{ linear709, trilinear, asset, 2, "negative.cube" }));

        constexpr pixel_rect rect{ 0, 0, 5, 3 };
        const auto req = capture_request (saved.root, saved.resources,
                                          render_options{ rect });
        const auto input = decode_original (*saved.root, saved.resources);
        const auto full = evaluate_photo (req, input);
        const auto tiled
            = evaluate_tiled (req, input, memory_budget (1 << 20),
                              { .width = 2, .height = 1, .device = target });
        for (int y = 0; y < 3; ++y)
          for (int x = 0; x < 5; ++x)
            for (int c = 0; c < 4; ++c)
              _check (std::abs (full.pixels (x, y, c) - tiled.pixels (x, y, c))
                      < 5e-6);
        const double half
            = space == srgb     ? 1.055 * std::pow (.5, 1 / 2.4) - .055
              : space == rec709 ? 1.099 * std::pow (.5, .45) - .099
              : space == adobe  ? std::pow (.5, 1 / 2.19921875)
                                : .5;
        const double expected
            = space == srgb     ? std::pow ((1 - half + .055) / 1.055, 2.4)
              : space == rec709 ? std::pow ((1 - half + .099) / 1.099, 1 / .45)
              : space == adobe  ? std::pow (1 - half, 2.19921875)
                                : .5;
        for (int c = 0; c < 3; ++c)
          _check (std::abs (full.pixels (3, 0, c) - expected) < 2e-6);
        _check (full.pixels (3, 0, 3) == .875f);
      }
}
}

int
main (int argc, char **argv)
{
  cases::profile paths;
  const auto target = argc == 1 ? backend::cpu
                      : std::string_view (argv[1]) == "vulkan"
                          ? backend::vulkan
                          : backend::opencl;
  _files (paths.output);
  _archive (paths.output);
  const auto file = paths.output / "sample.cube";
  std::ofstream (file) << cube;
  const auto table = ops::read_lut3d (file);
  for (const auto *path : { "../file.cube", "/root/file.cube",
                            "a/../file.cube", "a\\..\\file.cube" })
    _check (!valid_operation (
        lut{ .cube = table.cube.id (), .level = 2, .filepath = path }));
  _check (!valid_operation (lut{ .level = 2 }));
  _check (!valid_operation (lut{ .cube = table.cube.id (), .level = 1 }));
  for (int offset : { 0, 7 })
    {
      const auto bytes = table.cube.bytes ();
      std::vector<std::uint8_t> bad (bytes.begin (), bytes.end ());
      if (offset)
        {
          bad[6] = 192;
          bad[7] = 127;
        }
      else
        bad[0] = 0;
      std::array<float, 24> values;
      try
        {
          ops::unpack_lut3d (pinned_asset (bad), values);
        }
      catch (const std::invalid_argument &)
        {
          continue;
        }
      return 2;
    }
  _interpolation (target, table);
  _primaries (paths.output, target);
  _profiles (paths, target);
}
