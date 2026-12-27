/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once
#include "ops/spektrafilm/pack.h"
#include <bit>
#include <format>
#include <fstream>
#include <source_location>
#include <stdexcept>
namespace dt::cases
{
inline void
require_film (bool pass,
              std::source_location at = std::source_location::current ())
{
  if (!pass)
    throw std::runtime_error (std::format ("film check failed at {}:{}",
                                           at.file_name (), at.line ()));
}
inline void
write_film (const std::filesystem::path &path)
{
  std::filesystem::create_directories (path / "profiles");
  auto rows = [] (int count, auto row)
    {
      std::string result = "[";
      for (int i = 0; i < count; ++i)
        {
          if (i)
            result += ",";
          result += row (i);
        }
      return result + "]";
    };
  auto wavelengths
      = rows (81, [] (int i) { return std::to_string (380 + 5 * i); });
  auto grid
      = rows (256, [] (int i) { return std::to_string ((i - 127.5) / 32); });
  auto light = rows (81, [] (int) { return "1"; });
  auto flat = rows (81, [] (int) { return "[1,1,1]"; });
  auto white = rows (81, [] (int) { return "[0.9643,1,0.8251]"; });
  const auto axes
      = R"("wavelengths":)" + wavelengths + R"(,"log_exposure":)" + grid;
  std::ofstream (path / "pack.json")
      << R"({"pack_format":3,"pack_hash":"feed0001","spektrafilm_version":"fixture",)"
      << axes << R"(,"cmfs":)" << white
      << R"(,"spectral_locus_xy":[[0,0],[1,0],[1,1],[0,1],[0,0]],"illuminants":{"D50":)"
      << light << R"(,"TH-KG3":)" << light
      << R"(},"dichroic_filters":{"custom":)" << flat
      << R"(},"spectral_upsampling":[{"identifier":"surface","kind":"reflectance","file":"surface.bin","scene_illuminant":"D50"},{"identifier":"hanatos2025","kind":"irradiance","file":"spectra_lut.f32","default":true}]})";
  for (auto hash : { 1, 2 })
    {
      std::ofstream out (path
                             / (hash == 1 ? "surface.bin" : "spectra_lut.f32"),
                         std::ios::binary);
      auto word = [&] (auto v)
        {
          for (char byte : std::bit_cast<std::array<char, 4>> (v))
            out.put (byte);
        };
      out << "SFS2";
      for (auto v : { 2, 4, 4, 81, 0, hash, 0 })
        word (v);
      for (int i = 0; i < 4 * 4 * 81; ++i)
        word (1.f / 81);
    }
  auto profile = [&] (std::string id, bool print, bool positive)
    {
      auto curves = rows (256,
                          [&] (int i)
                            {
                              const auto d = (positive ? 255 - i : i) / 128.;
                              return std::format ("[{0},{0},{0}]", d);
                            });
      std::ofstream (path / "profiles" / (id + ".json"))
          << R"({"info":{"stock":")" << id << R"(","name":")" << id
          << R"(","stage":")" << (print ? "printing" : "filming")
          << R"(","type":")" << (positive ? "positive" : "negative")
          << R"(","channel_model":"color","reference_illuminant":"D50","viewing_illuminant":"D50","target_print":"paper"},"data":{)"
          << axes << R"(,"log_sensitivity":)"
          << rows (81, [] (int) { return "[0,0,0]"; })
          << R"(,"channel_density":)"
          << rows (81, [] (int)
                     { return "[0.333333333,0.333333333,0.333333333]"; })
          << R"(,"base_density":)" << rows (81, [] (int) { return "0"; })
          << R"(,"density_curves":)" << curves << "}}";
    };
  profile ("kodak_gold_200", false, false);
  profile ("paper", true, false);
  profile ("slide", false, true);
}
}
