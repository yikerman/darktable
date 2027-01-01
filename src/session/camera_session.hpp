/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "session/camera_control.hpp"
#include "session/jobs/export_batch.h"
#include "session/jobs/film_jobs.hpp"

#include <chrono>
#include <map>
#include <memory>
#include <set>

namespace dt::camera
{
struct destination
{
  std::filesystem::path directory;
  std::string jobcode = "capture job";
  std::string pattern = "{jobcode}_{sequence}";
  import_options defaults{ .subdirectory = "$(JOBCODE)" };
  std::filesystem::path subfolder () const;
  void validate () const;
};

struct sequence
{
  std::string key;
  int count = 1;
  std::chrono::milliseconds delay{};
  int brackets = 0, step = 1;

  int
  total () const
  {
    return count * (2 * brackets + 1);
  }
};

struct arrival
{
  object remote;
  std::filesystem::path path;
  std::optional<version_id>
      version; // absent for an already imported file or a skipped JPEG
};

using notification = std::function<void (arrival)>;

class session
{
public:
  session (address id, std::unique_ptr<device> camera);
  session (address id, std::unique_ptr<device> camera, destination settings);
  ~session ();
  session (const session &) = delete;
  capabilities
  supports () const
  {
    return camera->supports ();
  }
  std::vector<property> settings (std::stop_token stop);
  void set (const std::string &key, const value &next, std::stop_token stop);
  void prepare_capture (destination settings);
  void start (destination settings, std::stop_token stop = {});
  // mounting a card does not require a capture destination
  std::shared_ptr<const destination>
  target () const
  {
    return active;
  }
  void
  restart_sequence ()
  {
    counter = 0;
    last_stem.clear ();
    extensions.clear ();
  }

  std::vector<card_file>
  files (std::stop_token stop)
  {
    return camera->files (stop);
  }
  pinned_source
  thumbnail (const object &file, std::stop_token stop)
  {
    return camera->download (file, true, stop);
  }
  void live (bool enabled, std::stop_token stop);
  pinned_source preview (std::stop_token stop);
  event
  listen (std::stop_token stop)
  {
    return camera->listen (stop);
  }

  // imported originals are committed by this worker. forward notices to the
  // desktop event bus only on its owning thread
  arrival receive (catalog_store &store, const object &file,
                   std::stop_token stop);
  arrival receive (catalog_store &store, const card_file &file,
                   download_batch &batch, std::stop_token stop);
  void capture (catalog_store &store, const sequence &shots,
                const notification &report, std::stop_token stop);

private:
  void ensure_folder ();

  address id;
  std::unique_ptr<device> camera;
  std::shared_ptr<const destination> active;
  std::filesystem::path folder;
  std::optional<property> viewfinder;
  bool streaming = false;
  unsigned counter = 0;
  std::string last_stem;
  std::set<std::string> extensions;
  // reset the numbering on reentry, but keep failed imports for this
  // destination
  std::map<source_id, std::filesystem::path> unregistered;
};
}
