/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "session/jobs/export_batch.h"
#include "session/printing.hpp"

namespace dt::printing
{
struct medium
{
  std::string name, label{};
};

struct printer
{
  std::string name;
  std::vector<stock> papers;
  std::vector<medium> media;
  int dpi = 300;
  bool cmyk = false;
  // vendor drivers name this option differently from IPP
  std::string media_option = "media-type";
  bool turboprint = false;
};

struct ticket
{
  std::string queue, title;
  std::map<std::string, std::string> options;
  bool turboprint = false;
};

struct service
{
  std::function<std::vector<printer> (std::stop_token)> discover;
  std::function<handoff_status (const ticket &, const pinned_asset &,
                                std::stop_token)>
      submit;
};

service cups_service ();

struct job_settings
{
  std::string medium{}, title{};
  bool force_orientation = false;
  dt_iop_color_intent_t intent
      = DT_INTENT_PERCEPTUAL; // for a driver that manages color
};

ticket make_ticket (const printer &destination, const layout &plan,
                    const job_settings &settings);

struct receipt
{
  handoff_status status;
  std::vector<version_id> recorded{};
};

// a fresh key represents a deliberate new print action. CUPS does not
// deduplicate jobs and a missing acknowledgment never authorizes a resend
receipt submit (catalog_store &store, const service &device,
                const std::string &key, ticket settings, const sheet &photos,
                render_dispatch &engine, std::stop_token stop = {});
}
