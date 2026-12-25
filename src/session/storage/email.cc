/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "session/storage/share.hpp"

#include <exiv2/exiv2.hpp>
#include <gio/gio.h>

namespace dt::share::detail
{
// the exposure line of dt_image_print_exif(), without fields the camera did
// not record
static std::string
_exposure (const pinned_source &original)
{
  std::string line;
  const auto add = [&] (char *formatted)
    {
      g_autofree auto *text = formatted;
      if (!line.empty ())
        line += ' ';
      line += text;
    };
  try
    {
      const auto bytes = original.bytes ();
      const auto file
          = Exiv2::ImageFactory::open (bytes.data (), bytes.size ());
      file->readMetadata ();
      const auto &exif = file->exifData ();
      const auto find = [&] (auto accessor)
        {
          const auto tag = accessor (exif);
          return tag != exif.end () && tag->count () && tag->toFloat () > 0
                     ? &*tag
                     : nullptr;
        };
      if (auto *tag = find (Exiv2::exposureTime))
        add (g_strdup (tag->print (&exif).c_str ()));
      if (auto *tag = find (Exiv2::fNumber))
        add (g_strdup_printf ("f/%.1f", double (tag->toFloat ())));
      if (auto *tag = find (Exiv2::focalLength))
        add (g_strdup_printf ("%.0fmm", double (tag->toFloat ())));
      if (auto *tag = find (Exiv2::isoSpeed))
        add (g_strdup_printf ("ISO %.0f", double (tag->toFloat ())));
    }
  catch (const Exiv2::Error &)
    {
    } // decoded formats such as PFM need not have an Exiv2 reader
  return line;
}

static handoff_status
_open (const std::vector<std::string> &draft, std::stop_token stop)
{
  std::vector<const char *> argv;
  for (const auto &s : draft)
    argv.push_back (s.c_str ());
  argv.push_back (nullptr);
  if (stop.stop_requested ())
    return handoff_status::undelivered;
  const auto flags = GSubprocessFlags (G_SUBPROCESS_FLAGS_STDOUT_SILENCE
                                       | G_SUBPROCESS_FLAGS_STDERR_SILENCE);
  g_autoptr (GSubprocess) composer
      = g_subprocess_newv (argv.data (), flags, nullptr);
  if (!composer)
    return handoff_status::undelivered;
  g_autoptr (GCancellable) cancel = g_cancellable_new ();
  std::stop_callback canceled (stop,
                               [cancel] { g_cancellable_cancel (cancel); });
  if (!g_subprocess_wait (composer, cancel, nullptr)
      || !g_subprocess_get_if_exited (composer))
    return handoff_status::unknown;
  // xdg-email(1): 1 to 3 reject the arguments, an attachment or the lack of
  // any composer before launching one. 4 also covers a composer that failed
  // later
  const int status = g_subprocess_get_exit_status (composer);
  return status == 0   ? handoff_status::delivered
         : status <= 3 ? handoff_status::undelivered
                       : handoff_status::unknown;
}

void
compose (catalog_store &store, report &result, const photo_batch &batch,
         const destination &where, std::stop_token stop,
         const mail_opener &open)
{
  const auto &mail = std::get<email> (where.settings);
  std::string body = mail.body;
  std::vector<std::string> attachments;
  std::vector<std::string> args{ "xdg-email" };
  if (!mail.subject.empty ())
    args.insert (
        args.end (),
        { "--subject", mail.subject }); // an empty value is a syntax error
  fields identity{ { "subject", mail.subject } };
  for (std::size_t i = 0; i < result.photos.size (); ++i)
    {
      const auto &photo = result.photos[i];
      const auto &item = batch.items[i];
      const auto exposure
          = _exposure (*item.resources.originals.at (item.root->source));
      if (!body.empty ())
        body += '\n';
      body += " - " + photo.path.filename ().string ();
      if (!exposure.empty ())
        body += " (" + exposure + ")";
      attachments.insert (attachments.end (),
                          { "--attach", photo.path.string () });
      identity[std::to_string (i)] = photo.path.string () + content (photo);
    }
  identity["body"] = body;
  args.insert (args.end (), { "--body", std::move (body) });
  args.insert (args.end (), attachments.begin (), attachments.end ());
  const auto status = submit (
      store, result, where.ticket + "/draft", "email", identity, stop,
      [&]
        {
          for (const auto &photo : result.photos)
            {
              if (stop.stop_requested ())
                return handoff_status::undelivered;
              try
                {
                  verified (photo);
                }
              catch (const std::exception &)
                {
                  return handoff_status::undelivered;
                }
            }
          return open ? open (args, stop) : _open (args, stop);
        });
  for (auto &photo : result.photos)
    photo.handoff = status;
}
}
