/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "session/jobs/export_batch.h"

namespace dt::share
{
struct gallery
{
  std::string title;
};
struct book
{
  std::string title, author;
};
struct email
{
  std::string subject, body;
};

struct account
{
  std::string server, user, password;
};
struct album
{
  std::int64_t id;
  std::string name;
  int depth;
  std::int64_t photos;
};
enum class visibility
{
  everyone = 0,
  contacts = 1,
  friends = 2,
  family = 4,
  owner = 8
};
enum class conflict
{
  skip,
  add,
  metadata,
  overwrite
};

struct piwigo
{
  account login;
  std::int64_t album_id; // parent when creating an album, zero for the root
  std::string create{};
  visibility level = visibility::owner;
  conflict existing = conflict::skip;
  std::map<version_id, std::string> tags{};
};

std::string new_ticket ();
struct destination
{
  std::variant<gallery, book, email, piwigo> settings;
  std::string ticket = new_ticket (); // one per explicit submission, shared by
                                      // all its receipts
};

struct artifact
{
  std::filesystem::path path;
  file_result file;
};

struct receipt
{
  std::string key, action;
  handoff_status status;
};

struct report
{
  std::vector<batch_outcome> photos;
  std::vector<artifact> companions;
  std::vector<receipt> receipts;
  std::vector<std::string> messages;
  bool canceled = false;
};

using fields = std::map<std::string, std::string>;
struct upload
{
  std::string name, type;
  pinned_source content;
};

using web_post = std::function<std::string (const fields &, const upload *,
                                            std::stop_token)>;
using mail_opener = std::function<handoff_status (
    const std::vector<std::string> &, std::stop_token)>;
enum class account_action
{
  load,
  save,
  forget
};
// load returns every saved account, the other actions return none
using keyring = std::function<std::vector<account> (
    account_action, const account &, std::stop_token)>;

struct services
{
  mail_opener draft{};
  web_post post{};
};

keyring desktop_keyring ();
std::vector<album> albums (const account &user, std::stop_token stop = {},
                           web_post post = {});

// use on a worker with its own catalog connection. invalid settings or a
// failed login throw before any file is written, later problems are in the
// report. a mail receipt describes opening a draft. only the mail client can
// report whether it was sent
report publish (catalog_store &store, photo_batch batch,
                const destination &where, std::stop_token stop = {},
                const services &external = {});

namespace detail
{
handoff_status submit (catalog_store &store, report &result, std::string key,
                       const std::string &action, const fields &identity,
                       std::stop_token stop,
                       const std::function<handoff_status ()> &effect);
std::string content (const batch_outcome &photo);
std::string book_name (const export_output &photo, std::size_t index);
void validate (const piwigo &options);
void sign_in (const account &user, std::stop_token stop, web_post post);
std::string text (const export_output &photo, const char *key);
pinned_source verified (const batch_outcome &photo);
void companion (report &result, const std::filesystem::path &path,
                const pinned_source &bytes, std::stop_token stop);
void document (report &result, const std::filesystem::path &path,
               std::string_view data, std::stop_token stop);
void web (report &result, const photo_batch &batch, const gallery &settings,
          std::stop_token stop);
void latex (report &result, const photo_batch &batch, const book &settings,
            std::stop_token stop);
void compose (catalog_store &store, report &result, const photo_batch &batch,
              const destination &where, std::stop_token stop,
              const mail_opener &open);
void publish_album (catalog_store &store, report &result,
                    const photo_batch &batch, const destination &where,
                    std::stop_token stop, web_post post);
}
}
