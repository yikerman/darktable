/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "session/map_tiles.hpp"
#include "core/work_queue.h"

#include <cstring>
#include <curl/curl.h>
#include <fstream>
#include <glib.h>

namespace dt::geo
{
namespace
{
std::string
_file (const std::filesystem::path &path, std::size_t limit)
{
  if (!std::filesystem::is_regular_file (path))
    throw std::invalid_argument ("map file is unavailable");
  const auto n = std::filesystem::file_size (path);
  if (n > limit)
    throw std::length_error ("map file is too large");
  std::string bytes (n, '\0');
  if (!std::ifstream (path, std::ios::binary).read (bytes.data (), n))
    throw std::runtime_error ("cannot read map file");
  return bytes;
}

constexpr std::size_t maximum = 4 * 1024 * 1024;

std::size_t
_receive (char *p, std::size_t size, std::size_t count, void *context)
{
  auto &bytes = *static_cast<std::string *> (context);
  if (size != 1 || count > maximum - bytes.size ())
    return 0;
  try
    {
      bytes.append (p, count);
    }
  catch (...)
    {
      return 0;
    }
  return count;
}

int
_progress (void *context, curl_off_t, curl_off_t, curl_off_t, curl_off_t)
{
  return static_cast<std::stop_token *> (context)->stop_requested ();
}

std::string
_download (const std::string &url, std::stop_token stop)
{
  check_canceled (stop);
  std::unique_ptr<CURL, decltype (&curl_easy_cleanup)> curl (
      curl_easy_init (), curl_easy_cleanup);
  if (!curl)
    throw std::runtime_error ("map service unavailable");
  std::string data;
  curl_easy_setopt (curl.get (), CURLOPT_URL, url.c_str ());
  curl_easy_setopt (curl.get (), CURLOPT_USERAGENT,
                    "darktable/gtk4 (https://www.darktable.org/)");
  curl_easy_setopt (curl.get (), CURLOPT_NOSIGNAL, 1L);
  curl_easy_setopt (curl.get (), CURLOPT_CONNECTTIMEOUT, 4L);
  curl_easy_setopt (curl.get (), CURLOPT_TIMEOUT, 12L);
  curl_easy_setopt (curl.get (), CURLOPT_FAILONERROR, 1L);
  curl_easy_setopt (curl.get (), CURLOPT_WRITEFUNCTION, _receive);
  curl_easy_setopt (curl.get (), CURLOPT_WRITEDATA, &data);
  curl_easy_setopt (curl.get (), CURLOPT_NOPROGRESS, 0L);
  curl_easy_setopt (curl.get (), CURLOPT_XFERINFOFUNCTION, _progress);
  curl_easy_setopt (curl.get (), CURLOPT_XFERINFODATA, &stop);
  const auto error = curl_easy_perform (curl.get ());
  check_canceled (stop);
  if (error)
    throw std::runtime_error (curl_easy_strerror (error));
  return data;
}
}

std::string
load_tile (const tile_layer &source, tile_id id, std::stop_token stop)
{
  check_canceled (stop);
  const auto tile = std::to_string (id.zoom) + "/" + std::to_string (id.x)
                    + "/" + std::to_string (id.y) + ".png";
  std::string data;
  if (std::holds_alternative<openstreetmap> (source))
    data = _download ("https://tile.openstreetmap.org/" + tile, stop);
  else if (const auto *root = std::get_if<std::filesystem::path> (&source))
    data = _file (*root / tile, maximum);
  else
    throw std::invalid_argument ("no map source selected");
  check_canceled (stop);
  if (data.size () < 24 || !data.starts_with ("\x89PNG\r\n\x1a\n"))
    throw std::invalid_argument ("expected a PNG map tile");
  const auto dimension = [&] (int index)
    {
      std::uint32_t n;
      std::memcpy (&n, data.data () + index, 4);
      return GUINT32_FROM_BE (n);
    };
  if (dimension (16) != dimension (20)
      || (dimension (16) != 256 && dimension (16) != 512))
    throw std::invalid_argument ("expected a 256 or 512 pixel map tile");
  return data;
}

std::vector<place>
search_places (const std::string &name, std::stop_token stop,
               std::size_t limit)
{
  const std::unique_ptr<char, decltype (&g_free)> escaped (
      g_uri_escape_string (name.c_str (), nullptr, false), g_free);
  return parse_places (
      _download (
          std::string (
              "https://nominatim.openstreetmap.org/search?format=xml&limit=5"
              "&polygon_text=1&q=")
              + escaped.get (),
          stop),
      limit);
}

std::vector<segment>
read_gpx (const std::filesystem::path &path, std::stop_token stop)
{
  check_canceled (stop);
  auto text = _file (path, 32 * 1024 * 1024);
  check_canceled (stop);
  return parse_gpx (text);
}
}
