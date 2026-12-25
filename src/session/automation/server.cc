/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "session/automation/server.h"

#include <algorithm>
#include <charconv>
#include <cstdlib>
#include <glib.h>
#include <optional>

namespace dt::automation
{
namespace
{
enum error_code
{
  parse_error = -32700,
  invalid_request = -32600,
  no_method = -32601,
  invalid_params = -32602
};

// one JSON object per line, or the header framing of the language server
// protocol. replies use the framing of the last request.
struct channel
{
  std::FILE *in, *out;
  bool framed = false;

  std::optional<std::string>
  line ()
  {
    char *buffer = nullptr;
    std::size_t capacity = 0;
    const auto n = getline (&buffer, &capacity, in);
    const std::unique_ptr<char, decltype (&std::free)> owned (buffer,
                                                              std::free);
    if (n < 0)
      return {};
    std::string text (buffer, n);
    while (!text.empty () && (text.back () == '\n' || text.back () == '\r'))
      text.pop_back ();
    return text;
  }

  std::optional<std::string>
  read ()
  {
    constexpr std::string_view header = "content-length:";
    for (;;)
      {
        auto text = line ();
        if (!text)
          return {};
        if (text->empty ())
          continue;
        if (g_ascii_strncasecmp (text->c_str (), header.data (),
                                 header.size ()))
          {
            framed = false;
            return text;
          }
        std::size_t length = 0;
        const auto first = text->find_first_not_of (' ', header.size ());
        if (first == text->npos
            || std::from_chars (text->data () + first,
                                text->data () + text->size (), length)
                       .ec
                   != std::errc{}
            || length > (64u << 20))
          return {}; // the stream position is lost
        do
          text = line ();
        while (text && !text->empty ());
        std::string body (length, 0);
        if (std::fread (body.data (), 1, length, in) != length)
          return {};
        framed = true;
        return body;
      }
  }

  void
  write (record message)
  {
    message.emplace ("jsonrpc", "2.0");
    const auto text = write_json (message);
    if (framed)
      std::fprintf (out, "Content-Length: %zu\r\n\r\n", text.size ());
    std::fwrite (text.data (), 1, text.size (), out);
    if (!framed)
      std::fputc ('\n', out);
    std::fflush (out);
  }

  void
  fail (const value &id, error_code code, const char *text)
  {
    write ({ { "id", id },
             { "error", record{ { "code", std::int64_t (code) },
                                { "message", text } } } });
  }
};

value
schema (const command &spec)
{
  const auto of = [] (const char *type, const char *help)
    { return record{ { "type", type }, { "description", help } }; };
  const record identity{
    { "description",
      "version ID, or {id, revision} to require that revision" },
    { "type", list{ "integer", "object" } }
  };
  record properties;
  list required;
  for (const auto &p : spec.parameters)
    {
      record field;
      switch (p.type)
        {
        case argument::boolean:
          field = of ("boolean", p.help);
          break;
        case argument::integer:
          field = of ("integer", p.help);
          break;
        case argument::number:
          field = of ("number", p.help);
          break;
        case argument::text:
          field = of ("string", p.help);
          break;
        case argument::object:
          field = of ("object", p.help);
          break;
        case argument::texts:
          field = of ("array", p.help);
          field.emplace ("items", record{ { "type", "string" } });
          break;
        case argument::objects:
          field = of ("array", p.help);
          field.emplace ("items", record{ { "type", "object" } });
          break;
        case argument::image:
          field = identity;
          field["description"]
              = std::string (p.help) + ". version ID, or {id, revision}";
          break;
        case argument::images:
          field = of ("array", p.help);
          field.emplace ("items", identity);
          break;
        case argument::photo:
          field = { { "type", list{ "integer", "object", "string" } },
                    { "description", p.help } };
        }
      properties.emplace (p.name, std::move (field));
      if (p.required)
        required.push_back (p.name);
    }
  return record{ { "type", "object" },
                 { "properties", std::move (properties) },
                 { "required", std::move (required) },
                 { "additionalProperties", false } };
}

value
tools (bool read_only)
{
  list result;
  for (const auto &spec : commands ())
    {
      std::string help = spec.help;
      if (spec.unavailable)
        help += std::string (". unavailable - ") + spec.unavailable;
      else if (spec.writes && read_only)
        help += ". refused by this read-only server";
      result.push_back (record{
          { "name", spec.name },
          { "description", help },
          { "inputSchema", schema (spec) },
          { "annotations", record{ { "readOnlyHint", !spec.writes } } } });
    }
  return record{ { "tools", std::move (result) } };
}

value
content (const reply &r)
{
  list blocks;
  if (!r.png.empty ())
    {
      g_autofree char *encoded
          = g_base64_encode (r.png.data (), r.png.size ());
      blocks.push_back (record{ { "type", "image" },
                                { "mimeType", "image/png" },
                                { "data", encoded } });
    }
  const record summary{ { "status", outcome_name (r.status) },
                        { "message", r.message },
                        { "result", r.body } };
  blocks.push_back (
      record{ { "type", "text" }, { "text", write_json (summary) } });
  return record{ { "content", std::move (blocks) },
                 { "structuredContent", summary },
                 { "isError", r.status != outcome::completed } };
}
}

void
serve_mcp (command_service &service, std::FILE *in, std::FILE *out)
{
  channel peer{ in, out };
  while (const auto text = peer.read ())
    {
      value parsed;
      try
        {
          parsed = parse_json (*text);
        }
      catch (const std::invalid_argument &e)
        {
          peer.fail (nullptr, parse_error, e.what ());
          continue;
        }
      const auto *request = parsed.as<record> ();
      if (!request)
        {
          peer.fail (nullptr, invalid_request, "not a JSON-RPC object");
          continue;
        }
      const auto field
          = [] (const record &r, std::string_view name) -> const value *
        {
          const auto it = r.find (name);
          return it == r.end () ? nullptr : &it->second;
        };
      const auto *id = field (*request, "id");
      const auto *name = field (*request, "method");
      const auto *method = name ? name->as<std::string> () : nullptr;
      if (!method)
        {
          peer.fail (id ? *id : value (), invalid_request, "missing method");
          continue;
        }
      // a notification has no reply, and must not start work whose outcome is
      // lost
      if (!id)
        continue;

      const auto answer = [&] (value result)
        { peer.write ({ { "id", *id }, { "result", std::move (result) } }); };
      if (*method == "initialize")
        answer (record{
            { "protocolVersion", "2025-06-18" },
            { "capabilities",
              record{ { "tools", record{ { "listChanged", false } } } } },
            { "serverInfo", record{ { "name", "darktable-mcp" },
                                    { "version", "1.0.0" } } } });
      else if (*method == "ping")
        answer (record{});
      else if (*method == "shutdown")
        {
          answer (record{});
          return;
        }
      else if (*method == "tools/list")
        answer (tools (service.read_only ()));
      else if (*method == "tools/call")
        {
          const auto *params = field (*request, "params");
          const auto *call = params ? params->as<record> () : nullptr;
          const auto *tool = call ? field (*call, "name") : nullptr;
          const auto *command = tool ? tool->as<std::string> () : nullptr;
          const auto *given = call ? field (*call, "arguments") : nullptr;
          if (!command || (given && !given->as<record> ()))
            {
              peer.fail (*id, invalid_params,
                         "a tool call needs a name and an arguments object");
              continue;
            }
          const auto known = commands ();
          if (std::ranges::none_of (known, [&] (const auto &spec)
                                      { return *command == spec.name; }))
            peer.fail (*id, invalid_params, "unknown tool");
          else
            answer (content (service.run (
                *command, given ? *given->as<record> () : record{})));
        }
      else
        peer.fail (*id, no_method, "method not found");
    }
}
}
