/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "fixture.h"

#include <algorithm>
#include <fcntl.h>
#include <spawn.h>
#include <sys/wait.h>
#include <unistd.h>

using namespace dt;
using namespace dt::cases;
namespace fs = std::filesystem;

// a private child process, reached only through its pipes
struct peer
{
  pid_t pid;
  std::FILE *in, *out;
  std::int64_t last = 0;

  explicit peer (std::vector<std::string> arguments)
  {
    int to[2], from[2];
    if (pipe2 (to, O_CLOEXEC) || pipe2 (from, O_CLOEXEC))
      throw std::runtime_error ("pipe");
    posix_spawn_file_actions_t files;
    posix_spawn_file_actions_init (&files);
    posix_spawn_file_actions_adddup2 (&files, to[0], 0);
    posix_spawn_file_actions_adddup2 (&files, from[1], 1);
    std::vector<char *> args;
    for (auto &text : arguments)
      args.push_back (text.data ());
    args.push_back (nullptr);
    if (posix_spawn (&pid, args[0], &files, nullptr, args.data (), environ))
      throw std::runtime_error ("cannot start");
    posix_spawn_file_actions_destroy (&files);
    close (to[0]);
    close (from[1]);
    in = fdopen (to[1], "w");
    out = fdopen (from[0], "r");
  }

  void
  send (const std::string &text)
  {
    std::fputs ((text + "\n").c_str (), in);
    std::fflush (in);
  }

  value
  receive ()
  {
    std::string text;
    for (int c; (c = std::fgetc (out)) != '\n';)
      {
        if (c == EOF)
          throw std::runtime_error ("the server closed its output");
        text += char (c);
      }
    return automation::parse_json (text);
  }

  value
  ask (const char *method, record parameters = {})
  {
    send (automation::write_json (
        record{ { "jsonrpc", "2.0" },
                { "id", ++last },
                { "method", method },
                { "params", std::move (parameters) } }));
    const auto answer = receive ();
    check (integer (at (answer, "id")) == last);
    return answer;
  }

  value
  call (const char *tool, record arguments = {})
  {
    const auto result
        = at (ask ("tools/call", { { "name", tool },
                                   { "arguments", std::move (arguments) } }),
              "result");
    const auto &content = at (result, "structuredContent");
    // the text block carries the same data for clients without structured
    // content
    const auto &blocks = *at (result, "content").as<list> ();
    check (automation::parse_json (text (at (blocks.back (), "text")))
           == content);
    check (at (result, "isError")
           == value (text (at (content, "status")) != "completed"));
    return content;
  }

  int
  finish ()
  {
    std::fclose (in);
    int status;
    if (waitpid (pid, &status, 0) != pid || !WIFEXITED (status))
      throw std::runtime_error ("abnormal exit");
    std::fclose (out);
    return WEXITSTATUS (status);
  }
};

int
main ()
{
  try
    {
      const profile paths;
      headless ();
      const auto photo = paths.home / "one.tif";
      write_chart (photo, 1, false);

      {
        catalog_store create (paths.database);
      }
      peer server ({ DT_MCP_PATH, "--catalog", paths.database.string () });
      check (text (at (at (server.ask ("initialize"), "result"),
                       "protocolVersion"))
             == "2025-06-18");
      server.send (
          R"({"jsonrpc":"2.0","method":"notifications/initialized"})");
      const auto tools
          = at (at (server.ask ("tools/list"), "result"), "tools");
      check (tools.as<list> ()->size () == automation::commands ().size ());
      const auto exporter = std::ranges::find_if (
          *tools.as<list> (), [] (const value &t)
            { return text (at (t, "name")) == "export_images"; });
      const auto &schema = at (*exporter, "inputSchema");
      check (at (schema, "required") == value (list{ "images" }));
      check (
          at (at (at (at (schema, "properties"), "images"), "items"), "type")
          == value (list{ "integer", "object" }));

      const auto imported = server.call (
          "import_images", { { "paths", list{ photo.string () } } });
      const auto id = integer (at (at (at (imported, "result"), "images"), 0));
      const record lift{ { "operation", "exposure" },
                         { "fields", record{ { "ev", 1 } } } };
      const auto saved = server.call (
          "change_edit", { { "image", id }, { "changes", list{ lift } } });
      const auto revision
          = integer (at (at (at (saved, "result"), "image"), "revision"));
      const auto stale = server.call (
          "change_edit",
          { { "image", record{ { "id", id }, { "revision", revision - 1 } } },
            { "changes", list{ lift } } });
      check (text (at (stale, "status")) == "conflict");

      {
        // another process of the same user sees and checks the same facts
        catalog_store store (paths.database);
        edit_events events;
        work_queue workers;
        automation::command_service direct (store, events, workers);
        check (direct.run ("get_history", { { "image", id } }).body
               == at (server.call ("get_history", { { "image", id } }),
                      "result"));
        const auto refused = direct.run (
            "change_edit",
            { { "image",
                record{ { "id", id }, { "revision", revision - 1 } } },
              { "changes", list{ lift } } });
        check (refused.status == outcome::conflict
               && refused.message == text (at (stale, "message")));

        direct.add_destination ({ "printer", false,
                                  [] (const auto &) -> handoff_status
                                    { throw std::runtime_error ("lost"); } });
        check (direct
                   .run ("export_images", { { "images", list{ id } },
                                            { "destination", "printer" },
                                            { "key", "job" } })
                   .status
               == outcome::unknown);
        check (server.call ("list_deliveries")
               == value (record{
                   { "status", "completed" },
                   { "message", "" },
                   { "result", direct.run ("list_deliveries", {}).body } }));
        done (direct.run ("change_edit",
                          { { "image", id }, { "changes", list{ lift } } }));
      }
      const auto behind = server.call (
          "change_edit",
          { { "image", record{ { "id", id }, { "revision", revision } } },
            { "changes", list{ lift } } });
      check (text (at (behind, "status")) == "conflict");

      const auto shown
          = at (server.ask ("tools/call",
                            { { "name", "render" },
                              { "arguments",
                                record{ { "photo", id }, { "width", 3 } } } }),
                "result");
      check (text (at (at (at (shown, "content"), 0), "mimeType"))
             == "image/png");
      check (text (at (at (at (shown, "content"), 0), "data"))
                 .starts_with ("iVBORw0KGgo"));
      check (text (at (server.call ("get_conf"), "status")) == "unavailable");
      check (integer (
                 at (at (server.ask ("tools/call", { { "name", "nothing" } }),
                         "error"),
                     "code"))
             == -32602);
      check (integer (at (at (server.ask ("resources/list"), "error"), "code"))
             == -32601);
      server.send ("{");
      check (integer (at (at (server.receive (), "error"), "code")) == -32700);
      server.send ("[]");
      check (integer (at (at (server.receive (), "error"), "code")) == -32600);

      // header framing is answered in kind
      const std::string body = R"({"jsonrpc":"2.0","id":"x","method":"ping"})";
      std::fprintf (server.in, "Content-Length: %zu\r\n\r\n%s", body.size (),
                    body.c_str ());
      std::fflush (server.in);
      std::size_t length = 0;
      check (std::fscanf (server.out, "Content-Length: %zu\r\n", &length) == 1
             && length > 0);
      std::string framed (length, 0);
      check (std::fread (framed.data (), 1, length, server.out) == length);
      check (text (at (automation::parse_json (framed), "id")) == "x");
      check (server.finish () == 0);

      peer reader ({ DT_MCP_PATH, "--catalog", paths.database.string (),
                     "--read-only" });
      check (text (at (reader.call ("set_rating", { { "images", list{ id } },
                                                    { "rating", 2 } }),
                       "status"))
             == "invalid");
      check (text (at (reader.call ("list_images"), "status")) == "completed");
      reader.ask ("shutdown");
      check (reader.finish () == 0);

      // without a catalog nothing outlives the server
      peer visitor ({ DT_MCP_PATH });
      check (text (at (visitor.call ("import_images",
                                     { { "paths", list{ photo.string () } } }),
                       "status"))
             == "completed");
      check (visitor.finish () == 0 && fs::is_empty (paths.home / "tmp"));
    }
  catch (const std::exception &error)
    {
      std::fprintf (stderr, "%s\n", error.what ());
      return 1;
    }
}
