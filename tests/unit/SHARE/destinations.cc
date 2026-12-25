/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "codecs/input.h"
#include "fixtures.h"
#include <glib.h>

using namespace dt;
using namespace dt::share;
using enum handoff_status;
using cases::check;
namespace fs = std::filesystem;

static bool
_rejects (auto operation)
{
  try
    {
      operation ();
    }
  catch (const std::invalid_argument &)
    {
      return true;
    }
  return false;
}

static void
_documents (const cases::profile &paths, const char *latex)
{
  catalog_store store (paths.database);
  const auto g = cases::pictures (paths, "gallery");
  const auto page = paths.output / "gallery/index.html";
  const destination web{ gallery{ "Snow & <ice>" } };
  const auto complete = publish (store, g, web);
  check (complete.photos.size () == 2 && complete.companions.size () == 3
         && complete.messages.empty ());
  check (complete.companions.back ().path == page);
  const auto html = cases::read_file (page);
  check (html.find ("Snow &amp; &lt;ice&gt;") != html.npos);
  check (html.find ("first &lt;/script&gt; &amp; &quot;test&quot;")
         < html.find ("second"));
  check (html.find ("</script> &") == html.npos
         && html.find ("bright &lt;scene&gt;") != html.npos);
  check (html.find ("./a%20%23%27%26%25%7B1%7D.png") != html.npos);
  const auto thumb
      = pinned_source::read (complete.companions.front ().path).value ();
  const auto image = decode_source (thumb);
  check (image.facts.decoder == image_decoder::png
         && image.rgb ().bounds () == pixel_rect{ 0, 0, 5, 3 });
  check (_rejects ([&] { publish (store, g, web); })
         && cases::read_file (page) == html);

  auto bad = cases::pictures (paths, "collision");
  bad.items[1].output.path
      = bad.items.front ().output.path.parent_path () / "a #'&%{1}-thumb.png";
  check (_rejects ([&] { publish (store, bad, web); })
         && !fs::exists (bad.items[0].output.path));

  auto conflict = cases::pictures (paths, "book-collision");
  const auto taken = paths.output / "book-collision/photobook-1.png";
  std::ofstream (taken) << "unrelated";
  check (
      _rejects ([&] { publish (store, conflict, { book{ "book", "" } }); }));
  check (cases::read_file (taken) == "unrelated"
         && !fs::exists (conflict.items[0].output.path));

  const auto b = cases::pictures (paths, "book");
  const auto book_result = publish (
      store, b,
      { book{ "A & B, 50% #_{}\\input{bad}^~", "artist & friends" } });
  check (book_result.photos.size () == 2 && book_result.companions.size () == 3
         && book_result.messages.empty ());
  const auto dir = paths.output / "book";
  const auto tex = cases::read_file (dir / "main.tex");
  check (tex.find ("50\\% \\#\\_\\{\\}\\textbackslash{}input\\{bad\\}")
         != tex.npos);
  check (tex.find ("a #'") == tex.npos
         && tex.find ("photobook-1.png") < tex.find ("test_two.png"));
  check (cases::read_file (dir / "photobook-1.png")
         == cases::read_file (b.items.front ().output.path));
  if (latex)
    {
      const char *args[]{ latex,
                          "-no-shell-escape",
                          "-halt-on-error",
                          "-interaction=nonstopmode",
                          "main.tex",
                          nullptr };
      int status;
      check (g_spawn_sync (dir.c_str (), const_cast<char **> (args), nullptr,
                           G_SPAWN_STDOUT_TO_DEV_NULL, nullptr, nullptr,
                           nullptr, nullptr, &status, nullptr));
      if (status)
        std::fprintf (stderr, "%s\n",
                      cases::read_file (dir / "main.log").c_str ());
      check (!status && fs::file_size (dir / "main.pdf") > 1024);
    }
  auto missing = cases::pictures (paths, "broken");
  missing.items.back ().resources.originals.clear ();
  const auto broken = publish (store, missing, web);
  check (broken.photos[0].file->status == file_status::delivered);
  check (broken.photos[1].file->status == file_status::failed
         && !fs::exists (paths.output / "broken/index.html"));
}

static void
_draft (const cases::profile &paths)
{
  auto batch = cases::pictures (paths, "mail");
  const destination d{ email{ "Review & edits", "draft only" } };
  const auto key = "share/" + d.ticket + "/draft";
  int calls = 0;
  services fake;
  fake.draft = [&] (const auto &args, std::stop_token)
    {
      ++calls;
      catalog_store observer (paths.database);
      const auto pending = find_handoff (observer, key).value ();
      check (pending.status == unknown && !pending.deduplicated);
      check (args.size () == 9 && args[1] == "--subject"
             && args[2] == "Review & edits" && args[3] == "--body");
      check (args[4] == "draft only\n - a #'&%{1}.png\n - test_two.png");
      check (args[5] == "--attach" && args[6] == batch.items[0].output.path
             && args[7] == "--attach");
      check (args[8] == batch.items[1].output.path && fs::exists (args[6])
             && fs::exists (args[8]));
      return delivered;
    };
  {
    catalog_store store (paths.database);
    const auto result = publish (store, batch, d, {}, fake);
    check (calls == 1 && result.receipts.size () == 1
           && result.photos[1].handoff == delivered);
    auto rejected = publish (store, batch, d, {}, fake);
    check (calls == 1
           && rejected.photos[0].file->status == file_status::skipped
           && !rejected.photos[0].handoff);
  }
  catalog_store reopened (paths.database);
  for (auto &p : batch.items)
    p.output.collision = collision_policy::replace;
  const auto duplicate = publish (reopened, batch, d, {}, fake);
  check (calls == 1 && duplicate.receipts.size () == 1
         && duplicate.receipts[0].status == delivered);
  auto refusal = d;
  refusal.ticket = new_ticket ();
  fake.draft = [] (const auto &, std::stop_token) { return undelivered; };
  check (publish (reopened, batch, refusal, {}, fake).photos.front ().handoff
         == undelivered);
  std::stop_source cancel;
  cancel.request_stop ();
  const auto canceled
      = publish (reopened, batch, d, cancel.get_token (), fake);
  check (canceled.canceled && !canceled.photos.front ().file
         && canceled.receipts.empty ());
}

static std::string
_session (const fields &args)
{
  const auto &method = args.at ("method");
  if (method == "pwg.session.login")
    return R"({"stat":"ok","result":true})";
  if (method == "pwg.session.getStatus")
    return R"({"stat":"ok","result":{"pwg_token":"fixture-token"}})";
  if (method == "pwg.categories.getList")
    return R"({"stat":"ok","result":{"categories":[{"id":"9","name":"Trip","uppercats":"9","nb_images":"4"}, {"id":23,"name":"Atlas","uppercats":"9,23","nb_images":0}]}})";
  if (method == "pwg.categories.getImages")
    {
      if (args.at ("page") == "0")
        return R"({"stat":"ok","result":{"images":[{"id":1,"file":"other.jpg"}],"paging":{"count":1}}})";
      if (args.at ("page") == "1")
        return R"({"stat":"ok","result":{"images":[{"id":2,"file":"test_two.png"}],"paging":{"count":"1"}}})";
      return R"({"stat":"ok","result":{"images":[],"paging":{"count":0}}})";
    }
  throw std::runtime_error ("unexpected fixture request");
}

static void
_album (const cases::profile &paths)
{
  const account credentials{ "https://photos.invalid/family", "fixture",
                             "example-pass" };
  const auto list
      = albums (credentials, {}, [] (const auto &args, const upload *, auto)
                  { return _session (args); });
  check (list.size () == 2 && list[0].id == 9 && list[0].photos == 4
         && !list[0].depth);
  check (list[1].name == "Atlas" && list[1].id == 23 && list[1].depth == 1);
  const auto forbidden = [] (const auto &, const upload *, auto) -> std::string
    { std::abort (); };
  for (const auto *url : { "https://u:p@host.invalid", "ftp://host.invalid",
                           "file:///tmp", "https://host.invalid/?a=1" })
    check (_rejects (
        [&] { albums ({ url, "user", "example" }, {}, forbidden); }));

  for (const auto policy : { conflict::skip, conflict::add, conflict::metadata,
                             conflict::overwrite })
    {
      const auto batch = cases::pictures (
          paths, ("album" + std::to_string (int (policy))).c_str ());
      piwigo options{ credentials, 23, "", visibility::family, policy };
      options.tags[version_id{ 21 }] = "coast,summer";
      const destination d{ options };
      catalog_store store (paths.database);
      unsigned adds = 0, updates = 0, completed = 0;
      services server;
      server.post = [&] (const fields &args, const upload *file,
                         std::stop_token) -> std::string
        {
          const auto &method = args.at ("method");
          if (method == "pwg.images.addSimple")
            {
              check (file && file->type == "image/png"
                     && args.at ("category") == "23"
                     && args.at ("level") == "4");
              check (file->content.id ()
                     == pinned_source::read (batch.items[adds].output.path)
                            ->id ());
              if (!adds)
                {
                  check (args.at ("name") == "first </script> & \"test\""
                         && args.at ("author") == "Ada");
                  check (args.at ("comment") == "bright <scene>"
                         && args.at ("tags") == "coast,summer");
                }
              else
                check (args.contains ("image_id")
                       == (policy == conflict::overwrite));
              ++adds;
            }
          else if (method == "pwg.images.setInfo")
            {
              check (!file && args.at ("single_value_mode") == "replace"
                     && args.at ("image_id") == "2");
              ++updates;
            }
          else if (method == "pwg.images.uploadCompleted")
            {
              check (!file && args.at ("pwg_token") == "fixture-token"
                     && args.at ("category_id") == "23");
              ++completed;
            }
          else
            return _session (args);
          return R"({"stat":"ok","result":true})";
        };
      const auto report = publish (store, batch, d, {}, server);
      if (policy == conflict::overwrite)
        {
          auto twins = cases::pictures (paths, "twins");
          std::filesystem::create_directory (paths.output / "twins/other");
          twins.items[1].output.path
              = paths.output / "twins/other"
                / twins.items[0].output.path.filename ();
          check (_rejects (
              [&]
                {
                  publish (store, twins, { options }, {},
                           { .post = forbidden });
                }));
        }
      check (report.messages.size () == unsigned (policy == conflict::skip)
             && completed == 1);
      check (updates == unsigned (policy == conflict::metadata));
      check (adds
             == (policy == conflict::overwrite || policy == conflict::add
                     ? 2u
                     : 1u));
      check (report.photos[0].handoff == delivered
             && report.photos[1].handoff.has_value ()
                    == (policy != conflict::skip));
    }
}

static void
_interrupted (const cases::profile &paths)
{
  auto batch = cases::pictures (paths, "recovery");
  for (auto &item : batch.items)
    item.output.collision = collision_policy::replace;
  const piwigo options{ { "photos.invalid", "fixture", "example-pass" },
                        0,
                        "new",
                        visibility::owner,
                        conflict::add };
  const destination d{ options };
  int uploads = 0, finished = 0;
  services server;
  server.post = [&] (const fields &args, const upload *photo,
                     std::stop_token) -> std::string
    {
      if (args.at ("method") == "pwg.categories.add")
        {
          check (!args.contains ("parent") && args.at ("status") == "private");
          return R"({"stat":"ok","result":{"id":11}})";
        }
      if (photo)
        {
          ++uploads;
          check (args.at ("category") == "11");
          if (uploads == 1)
            return R"({"stat":"ok","result":true})";
          throw std::runtime_error ("receipt lost");
        }
      if (args.at ("method") == "pwg.images.uploadCompleted")
        {
          ++finished;
          return R"({"stat":"ok"})";
        }
      return _session (args);
    };
  const auto key = "share/" + d.ticket + "/image-17";
  {
    catalog_store store (paths.database);
    const auto r = publish (store, batch, d, {}, server);
    check (uploads == 2 && finished == 1 && r.receipts.size () == 4
           && r.photos[0].handoff == delivered
           && r.photos[1].handoff == unknown);
    check (find_handoff (store, key)->status == unknown);
  }
  catalog_store store (paths.database);
  const auto prior = find_handoff (store, key).value ();
  check (prior.request.item.size () == 32 && prior.attempt == 1);
  handoff_destination no_retry{ prior.request.destination, false,
                                [] (const auto &, auto)
                                  {
                                    std::abort ();
                                    return delivered;
                                  } };
  check (retry_handoff (store, key, no_retry) == unknown);
  const auto repeated = publish (store, batch, d, {}, server);
  check (uploads == 2 && repeated.receipts.size () == 1
         && repeated.receipts[0].status == delivered);

  std::stop_source cancel;
  server.post = [&] (const fields &args, const upload *photo,
                     std::stop_token) -> std::string
    {
      if (!photo)
        return _session (args);
      cancel.request_stop ();
      return R"({"stat":"ok","result":true})";
    };
  auto existing = options;
  existing.create.clear ();
  existing.album_id = 11;
  auto canceled
      = publish (store, batch, { existing }, cancel.get_token (), server);
  check (canceled.canceled && canceled.photos[0].handoff == delivered
         && !canceled.photos[1].handoff);
  server.post = [] (const fields &args, const upload *photo,
                    std::stop_token) -> std::string
    { return photo ? R"({"stat":"fail","err":403})" : _session (args); };
  auto refused = publish (store, batch, { existing }, {}, server);
  check (refused.receipts.size () == 2
         && refused.photos[0].handoff == undelivered);
  check (refused.photos[1].handoff == undelivered);

  const auto denied = cases::pictures (paths, "denied");
  server.post
      = [] (const fields &, const upload *, std::stop_token) -> std::string
    { return R"({"stat":"fail","err":999})"; };
  bool failed = false;
  try
    {
      publish (store, denied, { existing }, {}, server);
    }
  catch (const std::runtime_error &)
    {
      failed = true;
    }
  check (failed && !fs::exists (denied.items[0].output.path));

  server.post = [] (const fields &args, const upload *photo,
                    std::stop_token) -> std::string
    {
      if (args.at ("method") == "pwg.images.uploadCompleted")
        return "incomplete";
      return photo ? R"({"stat":"ok"})" : _session (args);
    };
  auto uncertain = publish (store, batch, { existing }, {}, server);
  check (uncertain.receipts.back ().status == unknown
         && uncertain.photos[1].handoff == delivered);
  check (!cases::leaked (paths.home, "example-pass")
         && !cases::leaked (paths.home, "fixture-token"));
}

int
main (int argc, char **argv)
{
  cases::profile paths;
  _documents (paths, argc == 2 ? argv[1] : nullptr);
  _draft (paths);
  _album (paths);
  _interrupted (paths);
}
