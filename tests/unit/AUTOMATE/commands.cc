/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "catalog/edit_presets.h"
#include "codecs/input.h"
#include "fixture.h"
#include "ops/demosaic/settings.h"
#include "ops/exposure/settings.h"
#include "tests/unit/support/edits.h"

#include <fstream>

using namespace dt;
using namespace dt::cases;
namespace fs = std::filesystem;
using automation::command_service;

namespace
{
// JSON has no infinity, so a number that is read can be written
void
numbers ()
{
  using namespace automation;
  check (parse_json ("[1e308,-3]") == value (list{ 1e308, -3 }));
  for (const auto *text : { "1e999", "[-1e999]", "{\"ev\":1e400}" })
    {
      bool refused = false;
      try
        {
          parse_json (text);
        }
      catch (const std::invalid_argument &)
        {
          refused = true;
        }
      check (refused);
    }
}

struct workspace
{
  profile paths;
  catalog_store store{ paths.database };
  edit_events events;
  work_queue workers{ 2 };
  std::optional<command_service> service;

  workspace () { service.emplace (store, events, workers); }
  reply
  run (const char *name, record arguments = {})
  {
    return service->run (name, std::move (arguments));
  }
  revision_id
  head (std::int64_t id)
  {
    return find_version (store, version_id{ id })->head.value ();
  }
};

record
exposure_change (double ev)
{
  return { { "operation", "exposure" }, { "fields", record{ { "ev", ev } } } };
}

// linear Rec. 709 doubles for each EV, independently of the renderer
void
edits_and_batches (workspace &w, std::int64_t a, std::int64_t b)
{
  const auto before = w.head (a);
  const auto changed = done (
      w.run ("change_edit",
             { { "image", a }, { "changes", list{ exposure_change (1) } } }));
  check (at (changed.body, "changed") == value (true));
  const auto after = w.head (a);
  check (after != before
         && integer (at (at (changed.body, "image"), "revision"))
                == after.value);

  // the same action through the editor yields the same document
  auto document = document_session::open (w.store, version_id{ b });
  edit_actions actions (document.editor, w.events);
  exposure_settings lift;
  lift.ev = 1;
  check (actions.send (document.editor.id (),
                       add_instance{ { instance_id{ 1 }, lift } })
         == action_result::changed);
  check (document.save (w.store, w.events));
  const auto root = load_revision (w.store, after).root;
  check (root->working == DT_COLORSPACE_LIN_REC2020);
  check (root->stack == document.editor.current ()->stack);

  const auto folder = w.paths.output / "batch";
  fs::create_directory (folder);
  const auto exported
      = done (w.run ("export_images", { { "images", list{ a, b } },
                                        { "out_dir", folder.string () },
                                        { "format", "pfm" },
                                        { "pattern", "{version}" } }));
  check (at (exported.body, "items").as<list> ()->size () == 2);
  const auto first
      = pinned_source::read (folder / (std::to_string (a) + ".pfm")).value ();
  check (
      first.id ()
      == pinned_source::read (folder / (std::to_string (b) + ".pfm"))->id ());
  const auto pixels
      = decode_source (first, decode_quality::full, DT_COLORSPACE_LIN_REC709)
            .rgb ();
  for (int x : { 0, 3 })
    for (int c = 0; c < 3; ++c)
      check (std::abs (pixels (pixels.bounds ().x + x, pixels.bounds ().y, c)
                       - std::clamp (chart[x][c] * 2, x ? 0.f : -9.f, 9.f))
             < 1e-4f);

  // an existing file is kept, and the reply says so
  const auto again
      = done (w.run ("export_images", { { "images", list{ a } },
                                        { "out_dir", folder.string () },
                                        { "format", "pfm" },
                                        { "pattern", "{version}" } }));
  check (text (at (at (at (again.body, "items"), 0), "file")) == "skipped");
}

void
versions (workspace &w, std::int64_t a, std::int64_t b)
{
  const auto stale = w.head (a);
  done (
      w.run ("change_edit",
             { { "image", record{ { "id", a }, { "revision", stale.value } } },
               { "changes", list{ exposure_change (.5) } } }));
  const auto current = w.head (a);
  const auto lost = w.run (
      "change_edit",
      { { "image", record{ { "id", a }, { "revision", stale.value } } },
        { "changes", list{ exposure_change (2) } } });
  check (lost.status == outcome::conflict && w.head (a) == current);

  // a batch prepared on a worker cannot overwrite an edit saved meanwhile, nor
  // save its other half
  const auto other = w.head (b);
  std::optional<reply> outcome_b;
  w.service->submit ("reset_history", { { "images", list{ b, a } } },
                     [&] (const reply &r) { outcome_b = r; });
  check (!outcome_b);
  auto document = document_session::open (w.store, version_id{ a });
  auto next = *document.editor.current ();
  next.stack.back ().enabled = false;
  document.editor.apply (cases::valid (next));
  check (document.save (w.store, w.events));
  const auto winner = w.head (a);
  std::vector<std::vector<version_id>> notices;
  const auto listener = w.events.subscribe (
      [&] (const edit_event &event)
        { notices.push_back (std::get<catalog_change> (event).versions); });
  while (!outcome_b)
    w.service->poll ();
  check (outcome_b->status == outcome::conflict && w.head (a) == winner
         && w.head (b) == other && notices.empty ());

  const auto reset
      = done (w.run ("reset_history", { { "images", list{ b, a, b } } }));
  check (notices == std::vector<std::vector<version_id>>{ { { b }, { a } } });
  check (reset.body
         == value (record{
             { "images",
               list{ record{ { "id", b }, { "revision", w.head (b).value } },
                     record{ { "id", a },
                             { "revision", w.head (a).value } } } } }));
  check (load_revision (w.store, w.head (a)).root->stack.empty ()
         && load_revision (w.store, w.head (b)).root->stack.empty ());

  // a late error in the list leaves no partial edit
  const auto kept = w.head (a);
  const auto half = w.run (
      "change_edit",
      { { "image", a },
        { "changes", list{ exposure_change (1), exposure_change (99) } } });
  check (half.status == outcome::invalid && w.head (a) == kept);
}

void
reentrancy (workspace &w, std::int64_t a)
{
  const auto stale = w.head (a);
  std::vector<std::string> order;
  std::optional<reply> guarded, open;
  const auto first = w.events.subscribe (
      [&] (const edit_event &event)
        {
          if (!std::holds_alternative<saved_edit> (event) || guarded)
            return;
          if (!order.empty ())
            return;
          order.push_back ("event");
          w.service->submit (
              "change_edit",
              { { "image",
                  record{ { "id", a }, { "revision", stale.value } } },
                { "changes", list{ exposure_change (3) } } },
              [&] (const reply &r)
                {
                  order.push_back ("guarded");
                  guarded = r;
                });
          w.service->submit (
              "change_edit",
              { { "image", a }, { "changes", list{ exposure_change (4) } } },
              [&] (const reply &r)
                {
                  order.push_back ("open");
                  open = r;
                });
          check (!guarded && !open);
        });
  // a receiver registered later still hears the first save before any
  // reentrant change
  revision_id heard{};
  const auto second = w.events.subscribe (
      [&] (const edit_event &event)
        {
          if (const auto *saved = std::get_if<saved_edit> (&event);
              saved && heard.value == 0)
            {
              heard = saved->revision;
              check (w.head (a) == heard
                     && order == std::vector<std::string>{ "event" });
            }
        });
  done (w.run ("change_edit", { { "image", a },
                                { "changes", list{ exposure_change (1) } } }));
  while (!open)
    w.service->poll ();
  check (order == std::vector<std::string>{ "event", "guarded", "open" });
  check (guarded->status == outcome::conflict
         && open->status == outcome::completed);
  check (load_revision (w.store, w.head (a)).root->stack.size () == 2);

  // publication started by the desktop holds requests back as well
  std::optional<reply> later;
  bool asked = false;
  const auto third = w.events.subscribe (
      [&] (const edit_event &)
        {
          if (asked)
            return;
          asked = true;
          w.service->submit ("get_image", { { "image", a } },
                             [&] (const reply &r) { later = r; });
          check (!later);
        });
  change_facts (w.store, w.events, std::array{ version_id{ a } },
                { .rating = 2 });
  check (asked && !later);
  w.service->poll ();
  check (integer (at (later->body, "rating")) == 2);
}

void
admission (workspace &w)
{
  struct wake
  {
    std::stop_token stop;
    explicit wake (std::stop_token stop) : stop (stop) {}
    wake (const wake &other) : stop (other.stop) { check_canceled (stop); }
    void
    operator() () const noexcept
    {
    }
  };
  std::stop_source copies;
  int replies = 0, observed = 0;
  command_service service (w.store, w.events, w.workers,
                           { .wake = wake (copies.get_token ()) });
  service.observe ([&] (const auto &, const auto &) noexcept { ++observed; });
  const auto submit = [&]
    {
      service.submit ("list_images", {},
                      [&] (const reply &) noexcept { ++replies; });
    };
  const auto listener
      = w.events.subscribe ([&] (const edit_event &) { submit (); });
  copies.request_stop ();
  bool refused = false;
  try
    {
      w.events.publish (catalog_change{});
    }
  catch (const job_canceled &)
    {
      refused = true;
    }
  check (refused && !service.poll ());
  check (replies == 0 && observed == 0, "a rejected request ran");
  submit ();
  check (!service.poll () && replies == 1 && observed == 1);
}

void
deliveries (workspace &w, std::int64_t a, std::int64_t b)
{
  int submissions = 0;
  bool lose = true, refuse = false;
  w.service->add_destination (
      { "printer", false, [&] (const automation::delivered_file &file)
          {
            check (fs::exists (file.output.path));
            ++submissions;
            if (lose)
              throw std::runtime_error ("accepted, then the line dropped");
            return refuse ? handoff_status::undelivered
                          : handoff_status::delivered;
          } });
  const record send{ { "images", list{ a } },
                     { "destination", "printer" },
                     { "key", "order-1" },
                     { "format", "png" } };
  const auto lost = w.run ("export_images", send);
  check (lost.status == outcome::unknown && submissions == 1);
  check (text (at (at (at (lost.body, "items"), 0), "delivery")) == "unknown");

  // the desktop's own path reports the same record and submits nothing
  lose = false;
  const auto recorded
      = find_handoff (w.store, "order-1/" + std::to_string (a)).value ();
  check (deliver_handoff (w.store, recorded.request,
                          { "printer", false,
                            [&] (const handoff_request &, std::stop_token)
                              {
                                ++submissions;
                                return handoff_status::delivered;
                              } })
         == handoff_status::unknown);
  const auto repeated = w.run ("export_images", send);
  check (repeated.status == outcome::unknown
         && repeated.message == lost.message && submissions == 1);
  const auto open = done (w.run ("list_deliveries"));
  check (text (at (at (open.body, 0), "status")) == "unknown"
         && integer (at (at (open.body, 0), "attempt")) == 1);

  // a refusal is certain, so the same key can try again
  refuse = true;
  auto second = send;
  second["key"] = "order-2";
  second["images"] = list{ a, b };
  check (w.run ("export_images", second).status == outcome::failed
         && submissions == 3);
  refuse = false;
  done (w.run ("export_images", second));
  check (submissions == 5);
  done (w.run ("export_images", second));
  check (submissions == 5);

  // the key names these exact pixels
  auto reused = second;
  refuse = true;
  reused["key"] = "order-3";
  check (w.run ("export_images", reused).status == outcome::failed
         && submissions == 7);
  done (w.run ("change_edit", { { "image", b },
                                { "changes", list{ exposure_change (1) } } }));
  refuse = false;
  check (w.run ("export_images", reused).status == outcome::failed
         && submissions == 8);
  check (w.run ("export_images",
                { { "images", list{ a } }, { "destination", "mail" } })
             .status
         == outcome::unavailable);
}

void
catalog (workspace &w, std::int64_t a, std::int64_t b)
{
  done (w.run ("set_rating", { { "images", list{ a, b } }, { "rating", 4 } }));
  done (w.run ("set_rating", { { "images", list{ b } }, { "reject", true } }));
  check (read_facts (w.store, version_id{ b }).rejected
         && read_facts (w.store, version_id{ b }).rating == 4);
  done (w.run ("set_color_label",
               { { "images", list{ a } }, { "color", "blue" } }));
  done (w.run ("set_color_label", { { "images", list{ a, b } },
                                    { "color", "blue" },
                                    { "toggle", true } }));
  check (read_facts (w.store, version_id{ a }).labels.empty ()
         && read_facts (w.store, version_id{ b }).labels == std::set{ 3 });
  done (w.run ("set_tags", { { "images", list{ a, b } },
                             { "attach", list{ "trip|coast", "print" } } }));
  done (w.run ("set_tags",
               { { "images", list{ a } }, { "detach", list{ "print" } } }));
  check (read_facts (w.store, version_id{ a }).tags
         == std::set<std::string>{ "trip|coast" });
  check (integer (at (at (done (w.run ("list_tags")).body, 1), "images"))
         == 2);
  done (w.run ("set_metadata", { { "images", list{ a } },
                                 { "fields", record{ { "title", "coast" },
                                                     { "notes", "x" } } } }));
  done (w.run ("set_metadata",
               { { "images", list{ a } },
                 { "fields", record{ { "notes", nullptr } } } }));
  done (w.run ("set_location", { { "images", list{ a } },
                                 { "latitude", -12.5 },
                                 { "longitude", 130 } }));
  const auto shown = done (w.run ("get_image", { { "image", a } })).body;
  check (text (at (at (shown, "metadata"), "title")) == "coast"
         && !at (shown, "metadata").as<record> ()->contains ("notes"));
  check (text (at (at (shown, "metadata"), "gps")).starts_with ("-12.5,130"));
  check (w.run ("set_location", { { "images", list{ a } },
                                  { "latitude", 91 },
                                  { "longitude", 0 } })
             .status
         == outcome::invalid);

  check (
      integer (at (done (w.run ("list_images", { { "rejected", true } })).body,
                   "total"))
      == 1);
  check (integer (at (done (w.run ("list_images", { { "tag", "print" },
                                                    { "color", "blue" },
                                                    { "rating", 4 } }))
                          .body,
                      "total"))
         == 1);

  done (w.run ("change_edit", { { "image", a },
                                { "changes", list{ exposure_change (1) } } }));
  done (w.run ("save_style", { { "name", "lift" }, { "image", a } }));
  check (w.run ("save_style", { { "name", "lift" }, { "image", a } }).status
         == outcome::invalid);
  done (w.run ("reset_history", { { "images", list{ b } } }));
  done (
      w.run ("apply_style", { { "name", "lift" }, { "images", list{ b } } }));
  const auto applied = load_revision (w.store, w.head (b)).root->stack;
  save_preset (w.store, "auto", { exposure_settings{ 2 }, { "ev" } }, {},
               { .automatic = true });
  done (w.run (
      "apply_style",
      { { "name", "lift" }, { "images", list{ b } }, { "overwrite", true } }));
  check (load_revision (w.store, w.head (b)).root->stack == applied);
  check (
      count_values (w.store, {}, collection_property::history).at ("altered")
      == 2);
  {
    auto session = document_session::open (w.store, version_id{ b });
    auto prior = *session.editor.current ();
    const auto profile = builtin_icc (DT_COLORSPACE_DISPLAY_P3);
    prior.output
        = { DT_COLORSPACE_FILE, "", DT_INTENT_RELATIVE_COLORIMETRIC, 1, 203 };
    prior.output_profile = session.own (profile);
    auto &item = prior.stack.back ();
    item.mask_locked = true;
    item.coverage = mask_id{ 17 };
    item.opacity = .25f;
    prior.masks.emplace (*item.coverage, mask{ item.id, .625f });
    session.editor.apply (valid (prior));
    check (session.save (w.store, w.events));
    done (w.run ("apply_style", { { "name", "lift" },
                                  { "images", list{ b } },
                                  { "overwrite", true } }));
    auto after = load_revision (w.store, w.head (b)).root;
    check (
        after->stack.back ().mask_locked && after->stack.back ().opacity == 1
        && after->stack.back ().coverage == item.coverage
        && std::get<float> (after->masks.at (*item.coverage).value) == .625f);
    done (w.run ("reset_history", { { "images", list{ b } } }));
    const auto reset = load_revision (w.store, w.head (b));
    check (reset.root->stack.size () == 1
               && reset.root->stack.front ().params.as<exposure_settings> ().ev
                      == 2,
           "reset did not apply the automatic exposure preset");
    check (count_values (w.store, {}, collection_property::history)
               .at ("auto applied")
           == 1);
    check (reset.root->masks.empty () && reset.root->output == prior.output
           && reset.root->output_profile == profile.id ()
           && reset.resources.assets.at (profile.id ()) == profile);
    check (remove_style (w.store, "auto", "exposure"));
  }
  done (w.run ("copy_style", { { "name", "lift" }, { "new_name", "raise" } }));
  done (w.run ("delete_style", { { "name", "lift" } }));
  check (style_names (w.store) == std::vector<std::string>{ "raise" });

  const auto copy
      = done (w.run ("duplicate_version", { { "image", a } })).body;
  check (integer (at (copy, "revision")) == w.head (a).value);
  done (w.run ("remove_version", { { "image", integer (at (copy, "id")) } }));
  check (w.run ("get_image", { { "image", integer (at (copy, "id")) } }).status
         == outcome::invalid);

  const auto from = text (at (shown, "path"));
  const auto moved = w.paths.output / "moved.tif";
  done (w.run ("move_file", { { "image", a }, { "to", moved.string () } }));
  check (!fs::exists (from) && fs::exists (moved)
         && text (at (done (w.run ("get_image", { { "image", a } })).body,
                      "path"))
                == moved);
  check (
      w.run ("move_file", { { "image", a }, { "to", from }, { "from", from } })
          .status
      == outcome::invalid);
}

void
previews (workspace &w)
{
  const auto file = w.paths.home / "flat.tif";
  write_flat (file, .5f, 40);
  const auto srgb
      = [] (double x) { return 1.055 * std::pow (x, 1 / 2.4) - .055; };
  const auto measured = [&] (const record &arguments)
    {
      const auto stats = done (w.run ("image_stats", arguments)).body;
      check (integer (at (stats, "width")) == 40
             || arguments.contains ("width"));
      return at (at (stats, "channels"), "green");
    };
  const auto plain = measured ({ { "photo", file.string () } });
  for (const char *key : { "min", "max", "mean" })
    check (std::abs (*at (plain, key).as<double> () - srgb (.5)) < 1e-3, key);
  check (std::abs (*at (plain, "p50").as<double> () - srgb (.5)) < 1 / 200.);
  const auto dark = measured ({ { "photo", file.string () },
                                { "width", 20 },
                                { "changes", list{ exposure_change (-1) } } });
  check (std::abs (*at (dark, "mean").as<double> () - srgb (.25)) < 1e-3);

  const auto image = done (
      w.run ("render", { { "photo", file.string () }, { "width", 10 } }));
  check (image.png.size () > 8 && image.png[1] == 'P' && image.png[2] == 'N'
         && image.png[3] == 'G');
  const pinned_source png (image.png);
  check (decode_source (png).rgb ().bounds ().width == 10);
  check (integer (at (done (w.run ("list_images")).body, "total")) == 2);
}

void
refusals (workspace &w, std::int64_t a)
{
  const auto status = [&] (const char *name, record arguments)
    { return w.run (name, std::move (arguments)).status; };
  check (status ("set_rating", { { "images", list{ a } }, { "stars", 3 } })
         == outcome::invalid);
  check (status ("set_rating", { { "images", list{ a } }, { "rating", "3" } })
         == outcome::invalid);
  check (status ("set_rating", { { "images", list{ a } }, { "rating", 6 } })
         == outcome::invalid);
  check (status ("set_rating", { { "rating", 3 } }) == outcome::invalid);
  check (status ("get_image", { { "image", 999 } }) == outcome::invalid);
  check (status ("nothing", {}) == outcome::invalid);
  check (status ("change_edit",
                 { { "image", a },
                   { "changes", list{ record{ { "operation", "exposure" },
                                              { "enable", true } } } } })
         == outcome::invalid);
  check (status ("module_schema", { { "operation", "watermark" } })
         == outcome::completed);
  check (status ("module_schema", { { "operation", "missing-operation" } })
         == outcome::unavailable);
  for (const auto &spec : automation::commands ())
    if (spec.unavailable)
      check (status (spec.name, {}) == outcome::unavailable, spec.name);

  auto store = catalog_store::read_only (w.paths.database);
  edit_events events;
  work_queue workers;
  command_service reader (store, events, workers, { .read_only = true });
  check (
      reader.run ("set_rating", { { "images", list{ a } }, { "rating", 1 } })
          .status
      == outcome::invalid);
  done (reader.run ("get_history", { { "image", a } }));
}

void
raw (workspace &w)
{
  const auto file = w.paths.home / "raw.dng";
  write_bayer (file);
  const auto id
      = integer (at (at (done (w.run ("import_images",
                                      { { "paths", list{ file.string () } } }))
                             .body,
                         "images"),
                     0));
  const auto sensor = at (
      at (done (w.run ("get_metadata", { { "image", id } })).body, "camera"),
      "sensor");
  check (at (sensor, "white") == value (1023.)
         && at (at (sensor, "black"), 0) == value (64.));

  const auto imported = load_revision (w.store, w.head (id)).root->stack;
  const auto stage
      = std::ranges::find_if (imported, [] (const instance &i)
                                { return i.params.is<exposure_settings> (); });
  check (stage != imported.end ());
  const record lift{ { "instance", stage->id.value },
                     { "fields",
                       record{ { "ev", 2 }, { "deflicker", true } } } };
  done (w.run (
      "change_edit",
      { { "image", id },
        { "changes", list{ lift, record{ { "operation", "velvia" } } } } }));
  const auto edited = load_revision (w.store, w.head (id)).root->stack;
  check (
      edited.size () == imported.size () + 1
      && edited[stage - imported.begin ()].params.as<exposure_settings> ().ev
             == 2);
  // only RAW has the histogram that automatic exposure reads
  const auto rgb = record{ { "operation", "exposure" },
                           { "fields", record{ { "deflicker", true } } } };
  check (w.run ("change_edit", { { "image", 1 }, { "changes", list{ rgb } } })
             .status
         == outcome::invalid);
  const auto reconstruction
      = std::ranges::find_if (imported, [] (const instance &i)
                                { return i.params.is<demosaic_settings> (); });
  check (reconstruction != imported.end ());
  const record misplaced{ { "instance", reconstruction->id.value },
                          { "remove", true } };
  check (w.run ("change_edit",
                { { "image", id }, { "changes", list{ misplaced } } })
             .status
         == outcome::invalid);

  done (w.run ("save_style", { { "name", "raw look" }, { "image", id } }));
  const auto style = load_style (w.store, "raw look");
  const auto start = reconstruction - imported.begin ();
  check (style.fragment.choices ().source_mosaic == input_kind::bayer);
  check (std::ranges::equal (style.fragment->stack,
                             std::span (edited).subspan (start)));
  check (std::ranges::equal (
      style.fragment->stack,
      std::array{ "demosaic", "exposure", "channelmixerrgb", "sigmoid",
                  "velvia" },
      {}, [] (const instance &i) { return i.params.name; }));
  // the one that lacks the histogram stays as it is, the others go on
  const auto rgb_head = w.head (1), raw_head = w.head (id);
  for (const bool overwrite : { false, true })
    {
      const auto applied
          = w.run ("apply_style", { { "name", "raw look" },
                                    { "images", list{ std::int64_t (1), id } },
                                    { "overwrite", overwrite } });
      done (applied);
      const auto &body = *applied.body.as<record> ();
      const auto &refused = *body.at ("refused").as<list> ();
      check (body.at ("images").as<list> ()->size () == 1
             && refused.size () == 1);
      const auto &reason = *refused[0].as<record> ();
      check (reason.at ("id") == value (std::int64_t (1))
             && *reason.at ("reason").as<std::string> ()
                    == "exposure needs the histogram of a raw file");
      check (w.head (1) == rgb_head && w.head (id) != raw_head);
    }
  done (w.run ("reset_history", { { "images", list{ id } } }));
  check (load_revision (w.store, w.head (id)).root->stack == imported);
  done (w.run ("apply_style", { { "name", "raw look" },
                                { "images", list{ id } },
                                { "overwrite", true } }));
  const auto applied = load_revision (w.store, w.head (id)).root->stack;
  check (applied.size () == imported.size () + 1);
  check (applied[start] == *reconstruction);
  done (w.run ("render", { { "photo", id } }));
}

// a session open in an editor changes through its own history
void
live (workspace &w, std::int64_t a)
{
  auto document = document_session::open (w.store, version_id{ a });
  edit_actions actions (document.editor, w.events);
  command_service attached (
      w.store, w.events, w.workers,
      { .live = [&] (version_id id)
          {
            return id.value == a ? std::optional (automation::live_document{
                                       document, actions })
                                 : std::nullopt;
          } });
  const auto undo_steps = document.editor.revisions ().size ();
  const auto before = *document.editor.current ();
  done (attached.run (
      "change_edit",
      { { "image", a }, { "changes", list{ exposure_change (2) } } }));
  check (!document.dirty () && document.version ().head == w.head (a));
  check (document.editor.revisions ().size () == undo_steps + 1
         && document.editor.undo ());
  check (*document.editor.current () == before && document.editor.redo ());

  const auto item = document.editor.current ()->stack.back ().id;
  const auto drag = actions.begin (document.editor.id (), item).value ();
  check (
      attached
          .run ("change_edit",
                { { "image", a }, { "changes", list{ exposure_change (1) } } })
          .status
      == outcome::conflict);
  document.editor.cancel (drag);
  check (attached.run ("remove_version", { { "image", a } }).status
         == outcome::conflict);
  // another writer moved the head, so this session may no longer save
  done (w.run ("change_edit", { { "image", a },
                                { "changes", list{ exposure_change (1) } } }));
  const auto winner = w.head (a);
  check (
      attached
          .run ("change_edit",
                { { "image", a }, { "changes", list{ exposure_change (1) } } })
          .status
      == outcome::conflict);
  check (w.head (a) == winner);
}

void
closing (workspace &w, std::int64_t a)
{
  int replies = 0;
  std::optional<outcome> last;
  std::promise<void> release;
  auto blocker = w.workers.submit ([&] (std::stop_token)
                                     { release.get_future ().wait (); });
  std::promise<void> release_too;
  auto second = w.workers.submit ([&] (std::stop_token)
                                    { release_too.get_future ().wait (); });
  {
    command_service brief (w.store, w.events, w.workers);
    const auto to = w.paths.output / "never.tif";
    brief.submit ("copy_file", { { "image", a }, { "to", to.string () } },
                  [&] (const reply &r)
                    {
                      ++replies;
                      last = r.status;
                    });
    check (replies == 0 && pending_file_ops (w.store).size () == 1);
  }
  check (replies == 1 && last == outcome::canceled
         && pending_file_ops (w.store).empty ());
  release.set_value ();
  release_too.set_value ();
  blocker->get ();
  second->get ();
}
}

int
main ()
{
  try
    {
      numbers ();
      workspace w;
      headless ();
      const auto one = w.paths.home / "one.tif",
                 two = w.paths.home / "two.tif";
      write_chart (one, 1, false);
      write_chart (two, 1, false);
      // equal pixels in different files need different content to be two
      // images
      {
        const auto file = std::unique_ptr<TIFF, decltype (&TIFFClose)> (
            TIFFOpen (two.c_str (), "r+"), TIFFClose);
        TIFFSetField (file.get (), TIFFTAG_IMAGEDESCRIPTION, "second");
        TIFFRewriteDirectory (file.get ());
      }
      std::ofstream (w.paths.home / "bad.tif") << "not a photograph";
      const auto partial
          = w.run ("import_images",
                   { { "paths", list{ one.string (),
                                      (w.paths.home / "bad.tif").string (),
                                      two.string () } } });
      check (partial.status == outcome::failed
             && at (partial.body, "failures").as<list> ()->size () == 1);
      const auto a = integer (at (at (partial.body, "images"), 0)),
                 b = integer (at (at (partial.body, "images"), 1));
      check (a != b);

      edits_and_batches (w, a, b);
      versions (w, a, b);
      reentrancy (w, a);
      admission (w);
      deliveries (w, a, b);
      catalog (w, a, b);
      previews (w);
      refusals (w, a);
      live (w, a);
      closing (w, a);
      raw (w);
    }
  catch (const std::exception &error)
    {
      std::fprintf (stderr, "%s\n", error.what ());
      return 1;
    }
}
