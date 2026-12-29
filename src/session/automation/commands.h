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

#include <future>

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

struct rejection : std::runtime_error
{
  rejection (outcome status, const std::string &message)
      : std::runtime_error (message), status (status)
  {
  }
  outcome status;
};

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
  // the desktop has its own writer. join a pending save before applying
  // another script edit, and wait for its acknowledgement before replying
  bool saving = false;
  std::function<std::future<std::optional<version_info>> ()> save{};
};

struct delivered_file
{
  std::string batch; // the caller's key, shared by all calls for one export
  version_id version;
  export_output output;
  std::size_t index, total;
};

// one invocation, separate from a durable key that may be reused. a remote
// destination wakes the command owner when each result becomes available
struct storage_batch
{
  std::function<std::future<bool> (export_format)> supports{};
  std::function<std::future<std::vector<version_id>> (
      export_format, const std::vector<version_id> &)>
      begin{};
  std::function<std::future<handoff_status> (const delivered_file &)> store;
  std::function<std::future<void> (const std::vector<batch_outcome> &)> end{};
};

using open_storage = std::function<storage_batch (std::stop_token revoked,
                                                  std::stop_token canceled)>;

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
  // schedule a later owner poll without throwing, including from a worker
  // after shutdown. never capture the service or its clients by reference
  std::function<void ()> wake{};
};

struct registration
{
  destination receiver;
  open_storage open{};
  std::stop_source revoked{};
};
using destination_registry
    = std::map<std::string, std::shared_ptr<const registration>, std::less<>>;

struct context
{
  catalog_store &store;
  edit_events &events;
  const service_options &options;
  const destination_registry &destinations;
  std::stop_token stop;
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

  // exactly one reply per request. receivers and observers must not throw
  // requests made while publishing events wait and check targets when run
  void submit (std::string name, record arguments, receiver receive);
  // for callers that can block. not available to event receivers.
  reply run (std::string name, record arguments);
  // deliver finished work. true until the last reply and observer return
  bool poll ();
  // cancel affects already submitted commands. stop also closes admission.
  // keep polling to finish accounting for published work before teardown
  void cancel ();
  void stop ();

  // one observer hears every reply after its requester, for requests from any
  // client
  void observe (
      std::function<void (const std::string &name, const reply &)> receiver);

  bool read_only () const;
  void set_engine (std::shared_ptr<render_dispatch> engine);
  void add_destination (destination receiver);
  void remove_destination (std::string_view id);

  // an interpreter owns its own registrations. closing one must not remove a
  // later registration with the same name
  std::weak_ptr<const registration> add_storage (std::string id,
                                                 open_storage open);
  void remove_storage (const std::weak_ptr<const registration> &selected);

  using turn = std::move_only_function<void ()>;
  using sender = std::function<void (turn)>;
  // post and signal are safe from another thread. neither runs user code
  sender remote () const;
  std::function<void ()> signal () const;
  void run_until (const std::function<bool ()> &done);

private:
  // the requester can close its owner while receiving the last answer
  struct core;
  std::shared_ptr<core> data;
};
}
