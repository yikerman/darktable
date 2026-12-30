/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

// the real HTTP client, mail launcher and keyring against receivers that
// exist only in this process and its temporary profile

#include "fixtures.h"
#include "tests/unit/support/edits.h"

#include <arpa/inet.h>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <exiv2/exiv2.hpp>
#include <mutex>
#include <sys/socket.h>
#include <thread>
#include <unistd.h>

using namespace dt;
using namespace dt::share;
using enum handoff_status;
using cases::check;
namespace fs = std::filesystem;

namespace
{
struct request
{
  std::string head, body;

  std::string
  field (const std::string &name) const
  {
    const auto start = body.find ("name=\"" + name + "\"");
    if (start == body.npos)
      return {};
    const auto value = body.find ("\r\n\r\n", start) + 4;
    return body.substr (value, body.find ("\r\n--", value) - value);
  }
};

// bound to 127.0.0.1 only. an empty answer drops the connection
struct loopback
{
  int listener = socket (AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
  std::string url;
  std::function<std::string (const request &)> answer;
  std::jthread thread;

  explicit loopback (std::function<std::string (const request &)> reply)
      : answer (std::move (reply))
  {
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = htonl (INADDR_LOOPBACK);
    socklen_t size = sizeof address;
    check (!bind (listener, reinterpret_cast<sockaddr *> (&address), size)
           && !listen (listener, 8));
    check (!getsockname (listener, reinterpret_cast<sockaddr *> (&address),
                         &size));
    url = "http://127.0.0.1:" + std::to_string (ntohs (address.sin_port))
          + "/family";
    thread = std::jthread (
        [this]
          {
            for (int peer;
                 (peer = accept4 (listener, nullptr, nullptr, SOCK_CLOEXEC))
                 >= 0;
                 close (peer))
              serve (peer);
          });
  }

  ~loopback ()
  {
    shutdown (listener, SHUT_RDWR);
    thread.join ();
    close (listener);
  }

  void
  serve (int peer) const
  {
    std::string data;
    const auto fill = [&]
      {
        char block[65536];
        const auto n = read (peer, block, sizeof block);
        if (n > 0)
          data.append (block, n);
        return n > 0;
      };
    const auto send_all = [&] (const std::string &text)
      {
        for (std::size_t sent = 0; sent < text.size ();)
          {
            const auto n = send (peer, text.data () + sent,
                                 text.size () - sent, MSG_NOSIGNAL);
            if (n <= 0)
              return false;
            sent += n;
          }
        return true;
      };
    while (true)
      {
        std::size_t end;
        while ((end = data.find ("\r\n\r\n")) == data.npos)
          if (!fill ())
            return;
        request r{ data.substr (0, end), {} };
        data.erase (0, end + 4);
        const auto length = r.head.find ("Content-Length: ");
        check (length != r.head.npos);
        const auto size = std::stoul (r.head.substr (length + 16));
        if (r.head.find ("100-continue") != r.head.npos
            && !send_all ("HTTP/1.1 100 Continue\r\n\r\n"))
          return;
        while (data.size () < size)
          if (!fill ())
            return;
        r.body = data.substr (0, size);
        data.erase (0, size);
        const auto text = answer (r);
        if (text.empty () || !send_all (text))
          return;
      }
  }
};

std::string
http (const std::string &body, const char *status = "200 OK",
      const char *extra = "")
{
  return std::string ("HTTP/1.1 ") + status + "\r\n" + extra
         + "Content-Length: " + std::to_string (body.size ()) + "\r\n\r\n"
         + body;
}

template <typename F>
void
with (std::mutex &m, F f)
{
  std::lock_guard lock (m);
  f ();
}

void
upload_over_http (const cases::profile &paths)
{
  const std::string secret = "s3cret & =%+ word";
  std::mutex mutex;
  struct
  {
    std::vector<std::string> methods, images;
  } observations;
  const auto observed = [&]
    {
      std::lock_guard lock (mutex);
      return observations;
    };
  std::string verdict;
  std::atomic<bool> reached = false, released = false;
  loopback server (
      [&] (const request &r)
        {
          check (
              r.head.starts_with ("POST /family/ws.php?format=json HTTP/1.1")
              && r.head.find (secret) == r.head.npos);
          const auto method = r.field ("method");
          with (mutex, [&] { observations.methods.push_back (method); });
          if (method == "pwg.session.login")
            {
              check (r.field ("username") == "test"
                     && r.field ("password") == secret);
              return http (R"({"stat":"ok","result":true})", "200 OK",
                           "Set-Cookie: pwg_id=fixture; path=/\r\n");
            }
          check (r.head.find ("Cookie: pwg_id=fixture") != r.head.npos
                 && r.body.find (secret) == r.body.npos);
          if (method == "pwg.session.getStatus")
            return http (
                R"({"stat":"ok","result":{"pwg_token":"fixture-token"}})");
          if (method == "pwg.images.uploadCompleted")
            {
              check (r.field ("pwg_token") == "fixture-token");
              return http (R"({"stat":"ok"})");
            }
          check (method == "pwg.images.addSimple"
                 && r.body.find ("Content-Type: image/png") != r.body.npos);
          std::string reply;
          with (mutex,
                [&]
                  {
                    observations.images.push_back (r.field ("image"));
                    reply = verdict;
                  });
          if (reply == "hold")
            {
              reached = true;
              while (!released)
                std::this_thread::sleep_for (std::chrono::milliseconds (1));
              return std::string{};
            }
          return reply;
        });

  const piwigo options{
    { server.url, "test", secret }, 7, "", visibility::friends, conflict::add
  };
  const auto send
      = [&] (const char *folder, std::string reply, std::stop_token stop = {})
    {
      with (mutex,
            [&]
              {
                verdict = std::move (reply);
                observations.images.clear ();
                observations.methods.clear ();
              });
      catalog_store store (paths.database);
      return publish (store, cases::pictures (paths, folder), { options },
                      stop);
    };

  const auto accepted
      = send ("accepted", http (R"({"stat":"ok","result":{"image_id":3}})"));
  const auto [methods, images] = observed ();
  check (accepted.messages.empty () && accepted.receipts.size () == 3
         && images.size () == 2);
  for (int i = 0; i < 2; ++i)
    check (accepted.photos[i].handoff == delivered
           && images[i] == cases::read_file (accepted.photos[i].path));
  check (methods.back () == "pwg.images.uploadCompleted");

  // Piwigo repeats its error code as the HTTP status. the body still certifies
  // the refusal
  const auto refused
      = send ("refused", http (R"({"stat":"fail","err":403,"message":"no"})",
                               "403 Forbidden"));
  check (observed ().images.size () == 2
         && refused.photos[0].handoff == undelivered
         && refused.photos[1].handoff == undelivered);
  const auto gateway
      = send ("gateway", http ("<html>bad gateway</html>", "502 Bad Gateway"));
  check (observed ().images.size () == 1
         && gateway.photos[0].handoff == unknown
         && !gateway.photos[1].handoff);

  // the photo arrived but the connection closed. one submission must stay one
  // submission
  const auto lost = send ("lost", "");
  check (observed ().images.size () == 1 && lost.receipts.size () == 1
         && lost.photos[0].handoff == unknown);
  {
    catalog_store reopened (paths.database);
    check (find_handoff (reopened, lost.receipts[0].key)->status == unknown
           && observed ().images.size () == 1);
  }

  std::stop_source cancel;
  std::jthread user (
      [&]
        {
          while (!reached)
            std::this_thread::sleep_for (std::chrono::milliseconds (1));
          cancel.request_stop ();
        });
  const auto canceled = send ("held", "hold", cancel.get_token ());
  released = true;
  check (canceled.canceled && canceled.photos[0].handoff == unknown
         && !canceled.photos[1].handoff);
  check (observed ().images.size () == 1 && !cases::leaked (paths.home, secret)
         && !cases::leaked (paths.home, "fixture-token"));
}

void
open_draft (const cases::profile &paths)
{
  const auto bin = paths.home / "bin", log = paths.home / "draft";
  fs::create_directory (bin);
  // nothing else is on the path, so the desktop composer cannot start
  check (!setenv ("PATH", bin.c_str (), 1)
         && !setenv ("DRAFT", log.c_str (), 1));
  catalog_store store (paths.database);
  const auto send = [&] (const char *folder, const char *script,
                         email settings = { "sub ject", "hello" },
                         std::stop_token stop = {})
    {
      fs::remove (bin / "xdg-email");
      if (script)
        {
          std::ofstream (bin / "xdg-email") << "#!/bin/sh\n" << script;
          fs::permissions (bin / "xdg-email", fs::perms::owner_all);
        }
      auto batch = cases::pictures (paths, folder);
      const auto original = paths.output / folder / "original.tif";
      auto file = Exiv2::ImageFactory::open (original.string ());
      file->readMetadata ();
      Exiv2::ExifData exif = file->exifData ();
      exif["Exif.Photo.ExposureTime"] = Exiv2::URational (1, 125);
      exif["Exif.Photo.FNumber"] = Exiv2::URational (56, 10);
      exif["Exif.Photo.FocalLength"] = Exiv2::URational (50, 1);
      exif["Exif.Photo.ISOSpeedRatings"] = std::uint16_t (200);
      file->setExifData (exif);
      file->writeMetadata ();
      const auto source = pinned_source::read (original).value ();
      edit root = *batch.items[0].root;
      root.source = source.id ();
      batch.items[0].root = cases::valid (root);
      batch.items[0].resources.originals.clear ();
      batch.items[0].resources.originals.emplace (source.id (), source);
      return publish (store, batch, { settings }, stop);
    };

  const auto opened = send (
      "draft", "for a in \"$@\"; do printf '%s|' \"$a\"; done > \"$DRAFT\"\n");
  check (opened.photos[0].handoff == delivered);
  const auto folder = (paths.output / "draft").string ();
  check (cases::read_file (log)
         == "--subject|sub ject|--body|hello\n - a #'&%{1}.png (1/125 s f/5.6 "
            "50mm ISO 200)\n"
            " - test_two.png|--attach|"
                + folder + "/a #'&%{1}.png|--attach|" + folder
                + "/test_two.png|");
  // xdg-email rejects an empty argument
  check (send ("bare",
               "test \"$1\" = --body || exit 1\ncase $2 in ' - '*) exit 0;; "
               "esac\nexit 1\n",
               {})
             .photos[0]
             .handoff
         == delivered);
  check (send ("no-client", "exit 3\n").photos[0].handoff == undelivered);
  check (send ("failed", "exit 4\n").photos[0].handoff == unknown);
  check (send ("absent", nullptr).photos[0].handoff == undelivered);

  std::stop_source cancel;
  fs::remove (log);
  std::jthread user (
      [&]
        {
          while (!fs::exists (log))
            std::this_thread::sleep_for (std::chrono::milliseconds (1));
          cancel.request_stop ();
        });
  const auto canceled = send ("waiting", ": > \"$DRAFT\"\nexec /bin/sleep 1\n",
                              { "a", "b" }, cancel.get_token ());
  check (canceled.canceled && canceled.photos[0].handoff == unknown);
}

void
remember_accounts (const cases::profile &paths)
{
  // libsecret's own file backend replaces the desktop service
  const auto file = paths.home / "keyring";
  check (!setenv ("SECRET_BACKEND", "file", 1)
         && !setenv ("SECRET_FILE_TEST_PATH", file.c_str (), 1)
         && !setenv ("SECRET_FILE_TEST_PASSWORD", "fixture", 1));
  const auto vault = desktop_keyring ();
  if (!vault)
    return; // built without libsecret
  check (vault (account_action::load, {}, {}).empty ());
  vault (account_action::save, { "photos.invalid/", "ada", "first" }, {});
  vault (account_action::save, { "piwigo.com", "bob", "bob-pass" }, {});
  vault (account_action::save, { "https://photos.invalid", "ada", "changed" },
         {});
  auto list = vault (account_action::load, {}, {});
  std::ranges::sort (list, {}, &account::user);
  check (fs::exists (file) && list.size () == 2
         && list[0].server == "https://photos.invalid"
         && list[0].user == "ada");
  check (list[0].password == "changed"
         && list[1].server == "https://bob.piwigo.com"
         && list[1].password == "bob-pass");
  vault (account_action::forget, list[0], {});
  vault (account_action::forget, list[0], {});
  list = vault (account_action::load, {}, {});
  check (list.size () == 1 && list[0].user == "bob"
         && !cases::leaked (paths.home, "bob-pass"));
}
}

int
main ()
{
  cases::profile paths;
  // an unreachable bus keeps every helper away from the running desktop
  check (!setenv ("DBUS_SESSION_BUS_ADDRESS",
                  ("unix:path=" + (paths.home / "no-bus").string ()).c_str (),
                  1));
  check (!setenv ("no_proxy", "*", 1) && !unsetenv ("http_proxy"));
  upload_over_http (paths);
  remember_accounts (paths);
  open_draft (paths);
}
