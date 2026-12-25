/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "session/storage/share.hpp"
#include "catalog/file_ops.h"

#include <algorithm>
#include <glib/gi18n.h>
#include <set>

namespace dt::share
{
namespace fs = std::filesystem;

std::string
new_ticket ()
{
  g_autofree auto *id = g_uuid_string_random ();
  return id;
}

namespace detail
{
std::string
text (const export_output &photo, const char *key)
{
  const auto value = photo.metadata.find (key);
  return value == photo.metadata.end () ? "" : value->second;
}

std::string
content (const batch_outcome &photo)
{
  const auto &id = photo.file->content.value ().bytes;
  return { reinterpret_cast<const char *> (id.data ()), id.size () };
}

pinned_source
verified (const batch_outcome &photo)
{
  auto bytes = pinned_source::read (photo.path);
  if (!bytes || bytes->id () != photo.file->content)
    throw std::runtime_error (_ ("export changed before handoff"));
  return std::move (*bytes);
}

handoff_status
submit (catalog_store &store, report &result, std::string key,
        const std::string &action, const fields &identity,
        std::stop_token stop, const std::function<handoff_status ()> &effect)
{
  // bind the receipt to the exact arguments and delivered content IDs.
  // only the digest is durable, even for private drafts and album names
  std::string descriptor;
  const auto field = [&] (const std::string &value)
    { descriptor += std::to_string (value.size ()) + ":" + value; };
  for (const auto &[name, value] : identity)
    {
      field (name);
      field (value);
    }
  const pinned_source bytes (
      { reinterpret_cast<const std::uint8_t *> (descriptor.data ()),
        descriptor.size () });
  const auto id = bytes.id ();
  const handoff_request request{ "share/" + key,
                                 action,
                                 { id.bytes.begin (), id.bytes.end () } };
  auto status
      = deliver_handoff (store, request,
                         { action, false, [&] (const auto &, std::stop_token)
                             { return effect (); } },
                         stop);
  result.receipts.push_back ({ request.key, action, status });
  return status;
}

void
companion (report &result, const fs::path &path, const pinned_source &bytes,
           std::stop_token stop)
{
  try
    {
      copy_original (path, bytes, stop);
      result.companions.push_back (
          { path, { file_status::delivered, bytes.id () } });
    }
  catch (const std::system_error &e)
    {
      const bool occupied = e.code () == std::errc::file_exists;
      auto file = reconcile_file (
          path, { occupied ? file_status::skipped : file_status::unknown,
                  bytes.id (), e.what () });
      result.companions.push_back ({ path, file });
      if (file.status != file_status::delivered)
        throw;
    }
}

void
document (report &result, const fs::path &path, std::string_view data,
          std::stop_token stop)
{
  companion (
      result, path,
      pinned_source ({ reinterpret_cast<const std::uint8_t *> (data.data ()),
                       data.size () }),
      stop);
}
}

static void
_validate (photo_batch &batch, const destination &where)
{
  if (batch.items.empty ())
    throw std::invalid_argument (_ ("select a photograph"));
  if (where.ticket.empty ()
      || where.ticket.find_first_of ("/\0", 0, 2) != std::string::npos)
    throw std::invalid_argument (_ ("invalid submission identifier"));
  const auto root
      = fs::absolute (batch.items.front ().output.path).parent_path ();
  const bool web = std::holds_alternative<gallery> (where.settings);
  const bool tex = std::holds_alternative<book> (where.settings);
  const auto *upload = std::get_if<piwigo> (&where.settings);
  if (upload)
    detail::validate (*upload);
  if (const auto *mail = std::get_if<email> (&where.settings);
      mail
      && (mail->subject.find_first_of ("\r\n\0", 0, 3) != mail->subject.npos
          || mail->body.find ('\0') != mail->body.npos))
    throw std::invalid_argument (_ ("invalid email subject or body"));
  std::set<fs::path> paths;
  const auto claim = [&] (const fs::path &path)
    {
      if (!paths.insert (path.lexically_normal ()).second)
        throw std::invalid_argument (
            _ ("two outputs would use the same filename"));
    };
  if (web)
    claim (root / "index.html");
  if (tex)
    {
      claim (root / "main.tex");
      claim (root / "photobook.cls");
    }
  std::set<version_id> versions;
  for (auto &photo : batch.items)
    {
      const auto path = fs::absolute (photo.output.path);
      const auto name = path.filename ().string ();
      if (!versions.insert (photo.version).second || name.empty ()
          || !g_utf8_validate (name.data (), name.size (), nullptr)
          || name.find_first_of ("\r\n") != std::string::npos)
        throw std::invalid_argument (
            _ ("invalid share filename or duplicate version"));
      claim (path);
      const auto format = photo.output.format;
      if (format == export_format::copy)
        throw std::invalid_argument (
            _ ("choose an encoded image format for sharing"));
      if (upload && format != export_format::jpeg
          && format != export_format::png)
        throw std::invalid_argument (_ ("Piwigo requires JPEG or PNG"));
      if (upload)
        claim (name); // an album identifies photos without their local folder
      if (tex && format != export_format::jpeg && format != export_format::png
          && format != export_format::pdf)
        throw std::invalid_argument (
            _ ("the book template requires JPEG, PNG or PDF"));
      if ((web || tex) && path.parent_path () != root)
        throw std::invalid_argument (_ ("choose one directory for a gallery"));
      if (web)
        claim (root / (path.stem ().string () + "-thumb.png"));
      if (tex)
        {
          const auto alias
              = detail::book_name (photo.output, versions.size () - 1);
          if (alias != name)
            claim (root / alias);
        }
      // preflight detects current conflicts. the file writer must also
      // refuse a path that appeared after that check
      if (web || tex)
        photo.output.collision = collision_policy::skip;
    }
  if (web || tex)
    for (const auto &path : paths)
      if (fs::exists (fs::symlink_status (path)))
        throw std::invalid_argument (
            _ ("choose a new folder or remove conflicting gallery files"));
}

report
publish (catalog_store &store, photo_batch batch, const destination &where,
         std::stop_token stop, const services &external)
{
  _validate (batch, where);
  // a rejected login must not leave exports behind that block the next attempt
  if (const auto *p = std::get_if<piwigo> (&where.settings))
    detail::sign_in (p->login, stop, external.post);
  report result;
  result.photos = run_batch (batch, stop);
  result.canceled = stop.stop_requested ();
  if (result.canceled)
    return result;
  // a skipped path might contain arbitrary old data, never use it as an
  // attachment
  if (!std::ranges::all_of (
          result.photos, [] (const batch_outcome &p)
            { return p.file && p.file->status == file_status::delivered; }))
    {
      result.messages.push_back (
          _ ("sharing requires the complete set of new exports"));
      return result;
    }
  try
    {
      if (const auto *g = std::get_if<gallery> (&where.settings))
        detail::web (result, batch, *g, stop);
      else if (const auto *b = std::get_if<book> (&where.settings))
        detail::latex (result, batch, *b, stop);
      else if (std::holds_alternative<email> (where.settings))
        detail::compose (store, result, batch, where, stop, external.draft);
      else
        detail::publish_album (store, result, batch, where, stop,
                               external.post);
    }
  catch (const job_canceled &)
    {
      result.canceled = true;
    }
  catch (const std::exception &e)
    {
      result.messages.emplace_back (e.what ());
    }
  result.canceled |= stop.stop_requested ();
  return result;
}
}
