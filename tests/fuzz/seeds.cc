/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

// writes a small corpus for each fuzz target below a directory

#include "catalog/portable.h"
#include "codecs/render_assets.h"
#include "ir/edit_codec.h"
#include "ops/exposure/settings.h"
#include "tests/laws/edits.hpp"
#include "tests/laws/pictures.hpp"
#include "tests/unit/COLOR_BOUNDARY/camera.h"
#include "tests/unit/support/profile.h"

#include <fstream>
#include <iterator>

using namespace dt;
namespace fs = std::filesystem;

static std::vector<std::uint8_t>
_contents (const fs::path &path)
{
  std::ifstream in (path, std::ios::binary);
  return { std::istreambuf_iterator<char> (in), {} };
}

struct corpus
{
  fs::path directory;
  int count = 0;

  explicit corpus (fs::path path) : directory (std::move (path))
  {
    fs::create_directories (directory);
  }

  void
  add (std::span<const std::uint8_t> bytes, std::optional<char> kind = {})
  {
    std::ofstream out (directory / std::to_string (count++), std::ios::binary);
    if (kind)
      out.put (*kind);
    out.write (reinterpret_cast<const char *> (bytes.data ()),
               std::streamsize (bytes.size ()));
    if (!out)
      throw std::runtime_error ("cannot write a seed");
  }

  void
  add (std::string_view text, char kind)
  {
    add (std::span (reinterpret_cast<const std::uint8_t *> (text.data ()),
                    text.size ()),
         kind);
  }
};

static void
_edits (const fs::path &root)
{
  corpus saved (root / "edit"), drawn (root / "order");
  for (const auto &file : fs::directory_iterator (DT_SAVED_EDITS))
    if (const auto bytes = _contents (file.path ()); bytes.size () < 8192)
      saved.add (bytes);
  for (std::uint64_t seed = 1; seed <= 40; ++seed)
    {
      laws::dice d (seed);
      const auto image = laws::any_edit (d, laws::any_photograph (d));
      saved.add (encode_edit (image));
      saved.add (encode_colors (
          { .input = image->color, .working = image->working }));
      saved.add (encode_colors (
          { .output = output_color{ image->output, image->output_profile } }));
      std::vector<std::uint8_t> bytes (std::size_t (d.from (100, 4000)));
      for (auto &byte : bytes)
        byte = std::uint8_t (d.below (256));
      // most of an original is noise, which follows the end of the bytes
      drawn.add (bytes);
    }
  saved.add (encode_settings ({ exposure_settings{ 1 }, { "ev" } }));
}

static void
_documents (const fs::path &root, const fs::path &work)
{
  corpus documents (root / "portable");
  for (const auto kind :
       { portable_originals::reference, portable_originals::embed })
    for (std::uint64_t seed = 1; seed <= 4; ++seed)
      {
        laws::dice d (seed);
        const auto photo = laws::any_photograph (d);
        const auto image = laws::any_edit (d, photo);
        const auto path = work / "document";
        export_portable (path, resolve_authored (image, photo.available),
                         kind);
        documents.add (_contents (path));
        fs::remove (path);
      }
}

static void
_pictures (const fs::path &root, const fs::path &work)
{
  corpus pictures (root / "picture");
  const auto path = work / "picture";
  const auto file = [&] { pictures.add (_contents (path), 1); };
  cases::write_chart (path);
  file ();
  cases::write_chart (path, 6, false);
  file ();
  cases::write_bayer (path);
  file ();
  cases::write_bayer (path, true);
  file ();
  for (const auto &layout :
       { cases::sensor_layout{ input_kind::bayer, 32, true },
         { input_kind::bayer, 16, true },
         { input_kind::four_color },
         { input_kind::monochrome } })
    {
      cases::write_sensor (path, layout);
      file ();
    }
  cases::dng_tags camera;
  camera.map = { 2, 2, 2, true,
                 std::vector<float>{ 0, 1, 1, 9, 1, 1, 0, 1, 1, -9, 1, 2,
                                     0, 1, 1, 5, 2, 1, 0, 1, 1, 0,  1, 1 } };
  cases::write_sensor (
      path, { input_kind::bayer, 16, true }, cases::sensor_signal,
      [&] (TIFF *t) { cases::write_dng_profile (t, camera, { .5, 1, .7 }); });
  file ();
  for (const bool little : { false, true })
    pictures.add (cases::dcp_file (camera, little), 2);
  using std::string_view_literals::operator""sv;
  for (const auto text :
       { "P1 3 2 1 0 1 0 1 0"sv, "P2 2 2 255 0 9 200 255"sv,
         "P3 1 2 15 1 2 3 4 5 6"sv, "P4 9 2\n\xaa\x80\x55\x00"sv,
         "P5 2 2 255\n\x01\x02\x03\xff"sv, "P6 1 1 65535\n\1\2\3\4\5\6"sv,
         "P7\nWIDTH 1\nHEIGHT 1\nDEPTH 4\nMAXVAL 255\nTUPLTYPE RGB_ALPHA\n"
         "ENDHDR\n\1\2\3\4"sv,
         "PF\n1 1\n-1.0\n\0\0\x80?\0\0\xc0\x7f\0\0\x80\x7f"sv,
         "Pf 2 1 1 ?\x80\0\0?\x80\0\0"sv,
         "#?RADIANCE\nFORMAT=32-bit_rle_rgbe\n\n-Y 1 +X 2\n"
         "\x80\x40\x20\x81\x10\x20\x30\x7f"sv,
         "qoif\0\0\0\2\0\0\0\1\4\0\xfe\1\2\3\xc0\0\0\0\0\0\0\0\1"sv })
    pictures.add (text, 1);
  auto plane = image_buffer::allocate (
      { 0, 0, 5, 4 }, { color_model::none, channel_role::coverage });
  for (int i = 0; i < 20; ++i)
    plane (i % 5, i / 5) = float (i) / 20;
  pictures.add (encode_raster (plane).bytes (), 0);
}

static void
_texts (const fs::path &root, const fs::path &work)
{
  corpus texts (root / "text");
  texts.add ("name;a chart\ndescription;of two\npatch;L_source;a_source;"
             "b_source;L_reference;a_reference;b_reference\n"
             "A1;10;0;0;12;1;-1\nA2;90;2;3;95;0;0\n",
             0);
  texts.add (
      "BOXES 5\n F _ _ 0 0 20 0 20 20 0 20\n"
      " Y 1 2 A B 10 10 0 0 10 10\n D _ _ Z Z 1 1 0 0 0 0\n\n"
      "BOX_SHRINK 1\n\nEXPECTED XYZ 2\n A1 0 0 0\n B2 96.42 100 82.49\n",
      1);
  texts.add ("{\"a\":[1,2.5,true,null,\"\\u00e9\"],\"b\":{\"c\":-1}}", 2);
  texts.add ("<searchresults><place display_name=\"A\" lat=\"1.5\" "
             "lon=\"2\" geotext=\"POLYGON((1 1,2 1,2 2,1 1))\"/>"
             "</searchresults>",
             3);
  texts.add ("<gpx><trk><trkseg><trkpt lat=\"1\" lon=\"2\"><ele>3</ele><time>"
             "2020-01-01T00:00:00Z</time></trkpt><trkpt lat=\"1.1\" "
             "lon=\"2\"><time>2020-01-01T00:01:00Z</time></trkpt></trkseg>"
             "</trk></gpx>",
             6);
  texts.add ("-12.5e-3", 7);
  cases::write_bayer (work / "camera");
  for (const char reader : { 4, 5 })
    texts.add (_contents (work / "camera"), reader);
}

int
main (int argc, char **argv)
{
  if (argc != 2)
    return 2;
  const auto root = fs::absolute (argv[1]);
  const cases::profile paths;
  fs::remove_all (root);
  _edits (root);
  _documents (root, paths.home);
  _pictures (root, paths.home);
  _texts (root, paths.home);
}
