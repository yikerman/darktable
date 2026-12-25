/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "catalog/catalog_handoff.h"
#include "catalog/catalog_schema/sql.h"

#include <utility>

namespace dt
{
// the first byte records the receiver's guarantee at submission. a
// little-endian attempt number prevents a late negative receipt from reopening
// a newer send.
static std::vector<std::uint8_t>
_encode (const handoff_record &r)
{
  std::vector<std::uint8_t> data;
  data.reserve (9 + r.request.item.size ());
  data.push_back (r.deduplicated);
  for (unsigned shift = 0; shift < 64; shift += 8)
    data.push_back (r.attempt >> shift);
  data.insert (data.end (), r.request.item.begin (), r.request.item.end ());
  return data;
}

static handoff_record
_read (const statement &row)
{
  const auto data = row.blob (2);
  if (data.size () <= 9 || data[0] > 1)
    throw catalog_error (SQLITE_CORRUPT, "invalid handoff");
  std::uint64_t attempt = 0;
  for (unsigned i = 0; i < 8; ++i)
    attempt |= std::uint64_t (data[i + 1]) << (i * 8);
  const auto status = row.text (4);
  // after interruption a pending send is indistinguishable from a lost receipt
  const auto outcome = status == "delivered"     ? handoff_status::delivered
                       : status == "undelivered" ? handoff_status::undelivered
                                                 : handoff_status::unknown;
  handoff_request request{ row.text (0),
                           row.text (1),
                           { data.begin () + 9, data.end () } };
  if (!row.is_null (3))
    request.revision = revision_id{ row.integer (3) };
  return { std::move (request), outcome, bool (data[0]), attempt };
}

std::optional<handoff_record>
find_handoff (catalog_store &store, std::string_view key)
{
  statement row (
      store,
      "SELECT key,destination,item,revision,status FROM handoffs WHERE key=?",
      key);
  if (!row.step ())
    return {};
  return _read (row);
}

std::vector<handoff_record>
unresolved_handoffs (catalog_store &store)
{
  statement rows (store,
                  "SELECT key,destination,item,revision,status FROM handoffs"
                  " WHERE status!='delivered' ORDER BY key");
  std::vector<handoff_record> records;
  while (rows.step ())
    records.push_back (_read (rows));
  return records;
}

catalog_detail::handoff_claim
catalog_detail::claim_handoff (catalog_store &store,
                               const handoff_request &request,
                               bool deduplicates, bool retry)
{
  if (request.key.empty () || request.key.find ('\0') != std::string::npos
      || request.destination.empty ()
      || request.destination.find ('\0') != std::string::npos
      || request.item.empty ()
      || (request.revision && request.revision->value <= 0))
    throw std::invalid_argument ("incomplete handoff");
  catalog_write tx (store);
  auto prior = find_handoff (store, request.key);
  handoff_record record{ request, handoff_status::unknown, deduplicates, 1 };
  if (prior)
    {
      if (prior->request != request)
        throw std::invalid_argument ("handoff key already in use");
      if (!retry || prior->status == handoff_status::delivered
          || (prior->status == handoff_status::unknown
              && !(prior->deduplicated && deduplicates)))
        return { std::move (*prior), false };
      if (prior->attempt == UINT64_MAX)
        throw std::overflow_error ("too many handoff attempts");
      record.attempt = prior->attempt + 1;
      statement (tx, "UPDATE handoffs SET status='pending',item=? WHERE key=?",
                 _encode (record), request.key)
          .run ();
    }
  else
    {
      if (retry)
        throw std::invalid_argument ("no such handoff");
      statement (tx,
                 "INSERT INTO handoffs(key,destination,item,revision,status)"
                 " VALUES(?,?,?,NULLIF(?,0),'pending')",
                 request.key, request.destination, _encode (record),
                 request.revision.value_or (revision_id{}).value)
          .run ();
    }
  tx.commit ();
  return { std::move (record), true };
}

handoff_status
confirm_handoff (catalog_store &store, const handoff_record &observed,
                 handoff_status status)
{
  catalog_write tx (store);
  auto current = find_handoff (store, observed.request.key);
  if (!current || current->request != observed.request)
    throw std::invalid_argument ("mismatched handoff receipt");
  if (current->status == handoff_status::delivered)
    return current->status;
  // positive evidence remains valid across retries of precisely the same item
  if (status != handoff_status::delivered
      && (observed.attempt != current->attempt
          || current->status == handoff_status::undelivered))
    return current->status;

  const auto value = status == handoff_status::delivered     ? "delivered"
                     : status == handoff_status::undelivered ? "undelivered"
                                                             : "unknown";
  statement (tx, "UPDATE handoffs SET status=? WHERE key=?", value,
             observed.request.key)
      .run ();
  tx.commit ();
  return status;
}
}
