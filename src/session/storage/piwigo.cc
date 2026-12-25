/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "session/storage/share.hpp"

#include <curl/curl.h>
#include <glib/gi18n.h>
#include <json-glib/json-glib.h>
#ifdef DT_SHARE_KEYRING
#include <libsecret/secret.h>
#endif

#include <algorithm>
#include <charconv>
#include <cstring>
#include <set>

namespace dt::share
{
namespace
{
std::string
_server (const account &login)
{
  auto url = login.server;
  while (!url.empty () && url.back () == '/')
    url.pop_back ();
  if (url.empty () || login.user.empty ()
      || url.find_first_of ("\\\r\n\0", 0, 4) != url.npos
      || login.user.find ('\0') != login.user.npos
      || login.password.find ('\0') != login.password.npos)
    throw std::invalid_argument (_ ("enter a Piwigo server and user"));
  if (url == "piwigo.com")
    {
      if (!std::ranges::all_of (login.user, [] (char c)
                                  { return g_ascii_isalnum (c) || c == '-'; }))
        throw std::invalid_argument (_ ("invalid Piwigo account name"));
      url = login.user + ".piwigo.com";
    }
  if (url.find ("://") == url.npos)
    url = "https://" + url;
  g_autoptr (GUri) uri = g_uri_parse (url.c_str (), G_URI_FLAGS_NONE, nullptr);
  // plain HTTP only when the user spells it out, for servers on a private
  // network
  const std::string_view scheme = uri ? g_uri_get_scheme (uri) : "";
  if ((scheme != "https" && scheme != "http") || !g_uri_get_host (uri)
      || !*g_uri_get_host (uri) || g_uri_get_userinfo (uri)
      || g_uri_get_query (uri) || g_uri_get_fragment (uri))
    throw std::invalid_argument (
        _ ("enter a Piwigo server without credentials, query or fragment"));
  return url;
}

size_t
_receive (char *data, size_t size, size_t count, void *out) noexcept
{
  auto &body = *static_cast<std::string *> (out);
  if (!size || count > ((16 << 20) - body.size ()) / size)
    return 0;
  try
    {
      body.append (data, size * count);
    }
  catch (...)
    {
      return 0;
    }
  return size * count;
}

int
_progress (void *opaque, curl_off_t, curl_off_t, curl_off_t, curl_off_t)
{
  return static_cast<std::stop_token *> (opaque)->stop_requested ();
}

void
_check (CURLcode code)
{
  if (code != CURLE_OK)
    throw std::runtime_error (curl_easy_strerror (code));
}

web_post
_connect (const std::string &server)
{
  static const auto started = curl_global_init (CURL_GLOBAL_DEFAULT);
  _check (started);
  const auto curl
      = std::shared_ptr<CURL> (curl_easy_init (), curl_easy_cleanup);
  if (!curl)
    throw std::bad_alloc ();
  const auto url = server + "/ws.php?format=json";
  _check (curl_easy_setopt (curl.get (), CURLOPT_URL, url.c_str ()));
  _check (curl_easy_setopt (curl.get (), CURLOPT_COOKIEFILE, ""));
  _check (curl_easy_setopt (curl.get (), CURLOPT_NOSIGNAL, 1L));
  _check (curl_easy_setopt (curl.get (), CURLOPT_USERAGENT, "darktable"));
  // curl silently repeats a POST when a reused connection closes without an
  // answer, which uploads the photo twice. the session lives in the cookie,
  // not the connection
  _check (curl_easy_setopt (curl.get (), CURLOPT_FORBID_REUSE, 1L));
  _check (curl_easy_setopt (curl.get (), CURLOPT_CONNECTTIMEOUT, 10L));
  // a large photo on a slow line may take any time, only a stalled transfer is
  // an error
  _check (curl_easy_setopt (curl.get (), CURLOPT_LOW_SPEED_LIMIT, 1L));
  _check (curl_easy_setopt (curl.get (), CURLOPT_LOW_SPEED_TIME, 180L));
  _check (curl_easy_setopt (curl.get (), CURLOPT_WRITEFUNCTION, _receive));
  _check (curl_easy_setopt (curl.get (), CURLOPT_NOPROGRESS, 0L));
  _check (curl_easy_setopt (curl.get (), CURLOPT_XFERINFOFUNCTION, _progress));
  return [curl] (const fields &args, const upload *file, std::stop_token stop)
    {
      check_canceled (stop);
      const std::unique_ptr<curl_mime, decltype (&curl_mime_free)> form (
          curl_mime_init (curl.get ()), curl_mime_free);
      if (!form)
        throw std::bad_alloc ();
      const auto part = [&] (const char *name)
        {
          auto *field = curl_mime_addpart (form.get ());
          if (!field)
            throw std::bad_alloc ();
          _check (curl_mime_name (field, name));
          return field;
        };
      for (const auto &[name, value] : args)
        _check (curl_mime_data (part (name.c_str ()), value.data (),
                                value.size ()));
      if (file)
        {
          auto *field = part ("image");
          const auto data = file->content.bytes ();
          _check (curl_mime_filename (field, file->name.c_str ()));
          _check (curl_mime_type (field, file->type.c_str ()));
          _check (curl_mime_data (
              field, reinterpret_cast<const char *> (data.data ()),
              data.size ()));
        }
      std::string body;
      _check (curl_easy_setopt (curl.get (), CURLOPT_XFERINFODATA, &stop));
      _check (curl_easy_setopt (curl.get (), CURLOPT_WRITEDATA, &body));
      _check (curl_easy_setopt (curl.get (), CURLOPT_MIMEPOST, form.get ()));
      const auto status = curl_easy_perform (curl.get ());
      _check (curl_easy_setopt (curl.get (), CURLOPT_MIMEPOST, nullptr));
      if (status == CURLE_ABORTED_BY_CALLBACK)
        throw job_canceled{};
      _check (status);
      // the body carries the verdict. an error page from a proxy fails to
      // parse as one
      return body;
    };
}

[[noreturn]] void
_invalid ()
{
  throw std::runtime_error (_ ("invalid Piwigo response"));
}

JsonNode *
_field (JsonObject *object, const char *key)
{
  auto *node = json_object_get_member (object, key);
  if (!node)
    _invalid ();
  return node;
}

std::string
_string (JsonObject *object, const char *key)
{
  auto *node = _field (object, key);
  if (json_node_get_value_type (node) != G_TYPE_STRING)
    _invalid ();
  return json_node_get_string (node);
}

std::int64_t
_number (JsonObject *object, const char *key)
{
  auto *node = _field (object, key);
  if (json_node_get_value_type (node) == G_TYPE_INT64)
    return json_node_get_int (node);
  const auto token = _string (object, key);
  std::int64_t n;
  const auto *end = token.data () + token.size ();
  auto parsed = std::from_chars (token.data (), end, n);
  if (parsed.ec != std::errc{} || parsed.ptr != end)
    _invalid ();
  return n;
}

std::int64_t
_id (JsonObject *object)
{
  const auto id = _number (object, "id");
  if (id <= 0)
    _invalid ();
  return id;
}

JsonObject *
_object (JsonNode *node)
{
  if (!JSON_NODE_HOLDS_OBJECT (node))
    _invalid ();
  return json_node_get_object (node);
}

JsonArray *
_array (JsonObject *object, const char *name)
{
  auto *node = _field (object, name);
  if (!JSON_NODE_HOLDS_ARRAY (node))
    _invalid ();
  return json_node_get_array (node);
}

struct reply
{
  std::unique_ptr<JsonParser, decltype (&g_object_unref)> parser{
    json_parser_new (), g_object_unref
  };
  JsonObject *root;
  bool ok;

  explicit reply (const std::string &body)
  {
    if (!json_parser_load_from_data (parser.get (), body.data (), body.size (),
                                     nullptr))
      _invalid ();
    auto *node = json_parser_get_root (parser.get ());
    if (!node)
      _invalid ();
    root = _object (node);
    const auto stat = _string (root, "stat");
    if (stat != "ok" && stat != "fail")
      _invalid ();
    ok = stat == "ok";
  }

  JsonObject *
  result () const
  {
    if (!ok)
      throw std::runtime_error (_ ("Piwigo rejected the request"));
    return _object (_field (root, "result"));
  }
};

struct session
{
  std::string server, token;
  web_post post;

  session (const account &user, std::stop_token stop, web_post handler)
      : server (_server (user)),
        post (handler ? std::move (handler) : _connect (server))
  {
    check_canceled (stop);
    if (user.password.empty ())
      throw std::invalid_argument (_ ("enter a Piwigo password"));
    if (!reply (post ({ { "method", "pwg.session.login" },
                        { "username", user.user },
                        { "password", user.password } },
                      nullptr, stop))
             .ok)
      throw std::runtime_error (_ ("Piwigo login failed"));
    token = _string (
        reply (post ({ { "method", "pwg.session.getStatus" } }, nullptr, stop))
            .result (),
        "pwg_token");
    if (token.empty ())
      _invalid ();
  }

  std::map<std::string, std::int64_t>
  images (std::int64_t album, std::stop_token stop) const
  {
    std::map<std::string, std::int64_t> existing;
    std::set<std::int64_t> seen;
    for (unsigned page = 0;; ++page)
      {
        check_canceled (stop);
        const reply response (post ({ { "method", "pwg.categories.getImages" },
                                      { "cat_id", std::to_string (album) },
                                      { "page", std::to_string (page) },
                                      { "per_page", "100" } },
                                    nullptr, stop));
        auto *result = response.result ();
        auto *paging = _object (_field (result, "paging"));
        const auto count = _number (paging, "count");
        if (count == 0)
          return existing;
        auto *rows = _array (result, "images");
        if (count != json_array_get_length (rows))
          _invalid ();
        for (guint i = 0; i < json_array_get_length (rows); ++i)
          {
            auto *row = _object (json_array_get_element (rows, i));
            const auto id = _id (row);
            if (!seen.insert (id).second)
              _invalid ();
            const auto [it, inserted]
                = existing.emplace (_string (row, "file"), id);
            if (!inserted)
              it->second
                  = 0; // ambiguous name cannot identify a destructive update
          }
      }
  }
};
}

std::vector<album>
albums (const account &user, std::stop_token stop, web_post post)
{
  session api (user, stop, std::move (post));
  check_canceled (stop);
  const reply response (api.post ({ { "method", "pwg.categories.getList" },
                                    { "cat_id", "0" },
                                    { "recursive", "true" } },
                                  nullptr, stop));
  auto *rows = _array (response.result (), "categories");
  std::vector<album> result;
  for (guint i = 0; i < json_array_get_length (rows); ++i)
    {
      auto *row = _object (json_array_get_element (rows, i));
      const auto parents = _string (
          row, "uppercats"); // comma separated, ends with the album itself
      result.push_back ({ _id (row), _string (row, "name"),
                          int (std::ranges::count (parents, ',')),
                          _number (row, "nb_images") });
    }
  return result;
}

namespace detail
{
void
validate (const piwigo &options)
{
  _server (options.login);
  if (options.login.password.empty ())
    throw std::invalid_argument (_ ("enter a Piwigo password"));
  if (options.album_id < 0 || (!options.album_id && options.create.empty ()))
    throw std::invalid_argument (_ ("select a Piwigo album"));
  if (options.level != visibility::everyone
      && options.level != visibility::owner
      && options.level != visibility::family
      && options.level != visibility::friends
      && options.level != visibility::contacts)
    throw std::invalid_argument (_ ("invalid Piwigo visibility"));
  if (options.existing < conflict::skip
      || options.existing > conflict::overwrite)
    throw std::invalid_argument (_ ("invalid conflict setting"));
}

void
sign_in (const account &user, std::stop_token stop, web_post post)
{
  session (user, stop, std::move (post));
}

void
publish_album (catalog_store &store, report &result, const photo_batch &batch,
               const destination &where, std::stop_token stop, web_post post)
{
  const auto &p = std::get<piwigo> (where.settings);
  session api (p.login, stop, std::move (post));
  const auto submit_post
      = [&] (std::string suffix, fields args, const upload *file = nullptr,
             std::int64_t *created = nullptr)
    {
      const auto method = args.at ("method");
      auto identity = args;
      identity["server"] = api.server;
      identity["user"] = p.login.user;
      if (file)
        {
          const auto id = file->content.id ();
          identity["filename"] = file->name;
          identity["content"]
              = { reinterpret_cast<const char *> (id.bytes.data ()),
                  id.bytes.size () };
        }
      return submit (store, result, where.ticket + "/" + suffix, method,
                     identity, stop,
                     [&]
                       {
                         if (method == "pwg.images.uploadCompleted")
                           args["pwg_token"] = api.token;
                         const reply response (api.post (args, file, stop));
                         if (!response.ok)
                           return handoff_status::undelivered;
                         if (created)
                           *created = _id (response.result ());
                         return handoff_status::delivered;
                       });
    };

  using enum handoff_status;
  auto album = p.album_id;
  if (!p.create.empty ())
    {
      fields args{ { "method", "pwg.categories.add" },
                   { "name", p.create },
                   { "status", p.level == visibility::everyone ? "public"
                                                               : "private" } };
      if (album)
        args["parent"] = std::to_string (album);
      album = 0;
      if (submit_post ("album", std::move (args), nullptr, &album)
          != delivered)
        return;
      if (!album)
        throw std::runtime_error (
            _ ("album already created - select it in the album list"));
    }
  const auto existing = p.existing == conflict::add || !p.create.empty ()
                            ? std::map<std::string, std::int64_t>{}
                            : api.images (album, stop);
  bool uploaded = false;
  for (std::size_t i = 0; i < result.photos.size (); ++i)
    {
      check_canceled (stop);
      auto &out = result.photos[i];
      const auto &photo = batch.items[i].output;
      const auto name = out.path.filename ().string ();
      const auto found = existing.find (name);
      const auto key = "image-" + std::to_string (out.version.value);
      if (found != existing.end () && p.existing == conflict::skip)
        {
          result.messages.push_back (
              std::string (_ ("already in album - skipped")) + " - " + name);
          continue;
        }
      if (found != existing.end () && !found->second)
        throw std::runtime_error (
            _ ("several remote photos have the same name"));
      const bool metadata
          = found != existing.end () && p.existing == conflict::metadata;
      fields args{ { "method", metadata ? "pwg.images.setInfo"
                                        : "pwg.images.addSimple" } };
      if (found != existing.end ())
        args["image_id"] = std::to_string (found->second);
      for (const auto &[field, remote] : { std::pair{ "title", "name" },
                                           { "artist", "author" },
                                           { "description", "comment" } })
        if (auto value = text (photo, field); !value.empty ())
          args[remote] = std::move (value);
      if (metadata)
        {
          args["single_value_mode"] = "replace";
          out.handoff = submit_post (key, std::move (args));
        }
      else
        {
          args["category"] = std::to_string (album);
          args["level"] = std::to_string (int (p.level));
          if (auto tag = p.tags.find (out.version); tag != p.tags.end ())
            args["tags"] = tag->second;
          const upload file{ name,
                             photo.format == export_format::jpeg ? "image/jpeg"
                                                                 : "image/png",
                             verified (out) };
          out.handoff = submit_post (key, std::move (args), &file);
          uploaded |= out.handoff == delivered;
        }
      // a refusal concerns this photo, a lost answer leaves the connection in
      // doubt
      if (out.handoff == unknown)
        break;
    }
  if (uploaded)
    submit_post ("complete", { { "method", "pwg.images.uploadCompleted" },
                               { "category_id", std::to_string (album) } });
}
}

keyring
desktop_keyring ()
{
#ifdef DT_SHARE_KEYRING
  return [] (account_action action, const account &value, std::stop_token stop)
    {
      static const auto schema = []
        {
          SecretSchema result{};
          result.name = "org.darktable.Piwigo";
          result.attributes[0] = { "server", SECRET_SCHEMA_ATTRIBUTE_STRING };
          result.attributes[1] = { "user", SECRET_SCHEMA_ATTRIBUTE_STRING };
          return result;
        }();
      g_autoptr (GCancellable) cancel = g_cancellable_new ();
      std::stop_callback canceled (stop, [cancel]
                                     { g_cancellable_cancel (cancel); });
      g_autoptr (GError) error = nullptr;
      if (action == account_action::load)
        {
          const auto flags
              = SecretSearchFlags (SECRET_SEARCH_ALL | SECRET_SEARCH_UNLOCK
                                   | SECRET_SEARCH_LOAD_SECRETS);
          g_autolist (GObject) items = secret_password_search_sync (
              &schema, flags, cancel, &error, nullptr);
          if (error)
            throw std::runtime_error (
                _ ("could not load the Piwigo accounts"));
          std::vector<account> saved;
          for (auto *item = items; item; item = item->next)
            {
              auto *entry = SECRET_RETRIEVABLE (item->data);
              g_autoptr (GHashTable) attributes
                  = secret_retrievable_get_attributes (entry);
              g_autoptr (SecretValue) secret
                  = secret_retrievable_retrieve_secret_sync (entry, cancel,
                                                             nullptr);
              const auto *server = static_cast<const char *> (
                  g_hash_table_lookup (attributes, "server"));
              const auto *user = static_cast<const char *> (
                  g_hash_table_lookup (attributes, "user"));
              const auto *password
                  = secret ? secret_value_get_text (secret) : nullptr;
              if (server && user && password)
                saved.push_back ({ server, user, password });
            }
          check_canceled (stop);
          return saved;
        }
      const auto server = _server (value);
      const auto *user = value.user.c_str ();
      if (action == account_action::save)
        {
          if (value.password.empty ())
            throw std::invalid_argument (_ ("enter a password to save"));
          if (!secret_password_store_sync (
                  &schema, SECRET_COLLECTION_DEFAULT, "darktable Piwigo",
                  value.password.c_str (), cancel, &error, "server",
                  server.c_str (), "user", user, nullptr))
            throw std::runtime_error (_ ("could not save the Piwigo account"));
        }
      // a missing entry is already forgotten
      else if (!secret_password_clear_sync (&schema, cancel, &error, "server",
                                            server.c_str (), "user", user,
                                            nullptr)
               && error)
        throw std::runtime_error (_ ("could not remove the Piwigo account"));
      return std::vector<account>{};
    };
#else
  return {};
#endif
}
}
