/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "session/automation/value.h"
#include "session/edit_action.h"
#include "session/jobs/export_batch.h"
#include "session/session_store.h"

namespace dt::automation
{
// every transport reports the same outcome for the same request. unknown means
// an external effect may have happened. repeating the request never resubmits
// it.
enum class outcome
{
  completed,
  invalid,
  unavailable,
  conflict,
  canceled,
  failed,
  unknown
};
const char *outcome_name (outcome status);
const char *format_name (export_format format);

struct reply
{
  outcome status = outcome::completed;
  value body{};
  std::string message{};
  std::vector<std::uint8_t> png{};
};

// image and images accept a version ID, or {id, revision} to require that the
// version still has this head. photo also accepts the path of an original.
enum class argument
{
  boolean,
  integer,
  number,
  text,
  texts,
  object,
  objects,
  image,
  images,
  photo
};

struct parameter
{
  const char *name;
  argument type;
  const char *help;
  bool required = false;
};

struct command
{
  const char *name, *help;
  std::vector<parameter> parameters;
  bool writes = false;
  const char *unavailable = nullptr; // why the capability has no service yet
};

std::vector<command> commands ();

// a version open in an editor changes through its own session
struct live_document
{
  document_session &document;
  edit_actions &actions;
  exposure_facts facts{};
};

struct delivered_file
{
  std::string batch; // the caller's key, shared by all calls for one export
  version_id version;
  export_output output;
  std::size_t index, total;
};

// an external receiver of exported files, called on the owner thread. the
// durable handoff record is written before store and outlives a lost answer.
struct destination
{
  std::string id;
  bool deduplicates = false;
  std::function<handoff_status (const delivered_file &)> store{};
  std::function<bool (export_format)> supports{};
  // may drop or reorder the photographs before anything is rendered
  std::function<std::vector<version_id> (const std::string &batch,
                                         export_format,
                                         const std::vector<version_id> &)>
      begin{};
  std::function<void (const std::string &batch,
                      const std::vector<batch_outcome> &)>
      end{};
};

struct service_options
{
  bool read_only = false;
  std::shared_ptr<render_dispatch>
      execution{}; // shares a desktop's caches and memory limits
  const browse_session *collection = nullptr; // the filter shown by a desktop
  std::function<std::optional<live_document> (version_id)> live{};
  std::function<void ()> wake{}; // accepted work now needs poll
};

struct context
{
  catalog_store &store;
  edit_events &events;
  const service_options &options;
  std::map<std::string, destination, std::less<>> &destinations;
};

// confined to the thread that owns the catalog connection and its events
class command_service
{
public:
  using receiver = std::function<void (const reply &)>;

  command_service (catalog_store &store, edit_events &events,
                   work_queue &workers, service_options options = {});
  ~command_service ();
  command_service (const command_service &) = delete;

  // exactly one reply per request. a request made while an event is being
  // published waits for poll, and its targets are checked when it runs.
  void submit (std::string name, record arguments, receiver receive);
  // for callers that can block. not available to event receivers.
  reply run (std::string name, record arguments);
  // deliver finished work. returns whether any accepted request is
  // outstanding.
  bool poll ();
  void cancel ();

  // one observer hears every reply after its requester, for requests from any
  // client
  void
  observe (
      std::function<void (const std::string &name, const reply &)> receiver)
  {
    observer = std::move (receiver);
  }

  bool
  read_only () const
  {
    return options.read_only;
  }
  void add_destination (destination receiver);
  void remove_destination (std::string_view id);

private:
  struct request
  {
    std::string name;
    record arguments;
    receiver receive;
  };
  struct running;
  void start (request call);
  void settle (running item);
  void drain ();

  service_options options;
  std::function<void (const std::string &, const reply &)> observer;
  std::map<std::string, destination, std::less<>> destinations;
  context state;
  work_queue &workers;
  std::deque<request> waiting;
  std::vector<running> active;
};
}
