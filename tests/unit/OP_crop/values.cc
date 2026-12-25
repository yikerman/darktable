/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "catalog/library.h"
#include "ir/edit_codec.h"
#include "ops/crop/settings.h"
#include "session/edit_action.h"
#include "session/session_store.h"
#include "tests/unit/INPUT/fixtures.h"
#include "tests/unit/OP_crop/labels.h"
#include "tests/unit/support/profile.h"

#include <fstream>
#include <iterator>

using namespace dt;
using cases::check, cases::label;

static void
_pixels (const image_buffer &image, int width, int height, int left, int top)
{
  check (image.bounds () == pixel_rect{ 0, 0, width, height });
  for (int y = 0; y < height; ++y)
    for (int x = 0; x < width; ++x)
      check (image (x, y) == label (x + left, y + top)
             && image (x, y, 2) == 3 * label (x + left, y + top)
             && image (x, y, 3) == .5f);
}

static void
_bounds (const cases::labels &photo)
{
  const auto crop = [&] (crop_settings s)
    {
      return photo
          .render (
              photo.photo ({ { instance_id{ 1 }, operation_values (s) } }))
          .pixels;
    };
  _pixels (crop ({}), 37, 23, 0, 0);
  _pixels (crop ({ 36 / 37.f }), 1, 23, 36, 0);
  // a crop between two samples still shows one
  _pixels (crop ({ .999f, .5f, .9991f, .50001f }), 1, 1, 36, 12);
  _pixels (crop ({ 0, 0, 1e-6f, 1e-6f }), 1, 1, 0, 0);

  for (const int extent : { 1, 5, 6016, 104729 })
    for (const int x : { 0, extent / 3, extent - 1 })
      for (const int size : { 1, (extent - x + 1) / 2, extent - x })
        {
          const pixel_rect input{ -7, 11, extent, extent },
              area{ x - 7, x + 11, size, size };
          crop_settings s;
          s.set_area (input, area);
          check (s.area (input) == area
                 && valid_operation (operation_values (s)));
        }

  const auto valid = [] (crop_settings s)
    { return valid_operation (operation_values (s)); };
  check (!valid ({ .5f, 0, .5f, 1 }) && !valid ({ 0, .6f, 1, .5f })
         && !valid ({ -.1f }) && !valid ({ 0, 0, 1.1f, 1 }) && !valid ({ NAN })
         && !valid ({ 0, 0, 1, 1, crop_aspect::fixed, { 0, 1 } }));
  const crop_settings s{ .25f,        .125f, .75f, .5f, crop_aspect::fixed,
                         { 239, 100 } };
  check (operation_values (s).as<crop_settings> () == s
         && defaults ("crop").as<crop_settings> () == crop_settings{});
}

static std::vector<std::uint8_t>
_read (const std::filesystem::path &path)
{
  std::ifstream file (path, std::ios::binary);
  return { std::istreambuf_iterator<char> (file), {} };
}

// variant.edit was written while crop was a built-in setting
static void
_stored (const cases::labels &photo)
{
  const auto edges = [] (float left, float top, float right, float bottom,
                         int aspect, int width, int height)
    {
      return operation_values{ "crop",
                               { { "left", left },
                                 { "top", top },
                                 { "right", right },
                                 { "bottom", bottom },
                                 { "aspect", aspect },
                                 { "aspect_width", width },
                                 { "aspect_height", height } } };
    };
  auto expected = photo.photo (
      { { instance_id{ 3 }, exposure{ 0 } },
        { instance_id{ 5 }, edges (.11f, .17f, .93f, .89f, 0, 1, 1) },
        { instance_id{ 6 }, edges (.5f, 0, .75f, 1, 0, 1, 1), false },
        { instance_id{ 8 }, edges (.2f, .1f, 1, .5f, 0, 1, 1) } });
  expected.stack[1].name = "frame";
  const auto image = decode_edit (_read (DT_FIXTURES "/variant.edit"));
  check (image == expected && decode_edit (encode_edit (image)) == image);
  // columns 4 to 34, then from the 6th. rows 4 to 20, then the 2nd to 8th
  _pixels (photo.render (image).pixels, 24, 6, 10, 6);

  expected.stack[1].params = edges (.25f, 0, .5f, 1, 3, 2, 3);
  check (decode_edit (encode_edit (expected)) == expected);
}

static void
_view (const cases::labels &photo, backend device)
{
  const instance_id first{ 1 }, frame{ 2 }, last{ 3 };
  const mask_id bright{ 4 };
  auto image = photo.photo ({ { first, exposure{ 0 } },
                              { frame, crop_settings{ .2f, .1f, .8f, .9f } },
                              { last, exposure{ 1 }, true, bright } });
  image.masks
      = { { bright,
            { first, threshold{ guide::input, channel::red, 1000 } } } };
  render_options options{};
  options.plane = bright;

  const auto cold = photo.render (image, options);
  // columns 7 to 30 and rows 2 to 21
  check (cold.pixels.bounds () == pixel_rect{ 0, 0, 23, 19 });
  for (int y = 0; y < 19; ++y)
    for (int x = 0; x < 23; ++x)
      {
        const auto value = label (x + 7, y + 2);
        check (cold.pixels (x, y) == (value >= 1000 ? 2 * value : value)
               && (*cold.plane) (x, y) == float (value >= 1000));
      }
  tile_stats stats;
  const auto tiled
      = evaluate_tiled (photo.request (image, options), photo.image,
                        memory_budget (8 << 20), { 5, 4, false, &stats });
  check (cases::same (cold.pixels, tiled.pixels)
         && cases::same (*cold.plane, *tiled.plane) && stats.tiles == 25
         && stats.max_input_pixels == 20);
  options.plane.reset ();
  const auto resident = evaluate_tiled (photo.request (image, options),
                                        photo.image, memory_budget (64 << 20),
                                        { 9, 8, false, &stats, device });
  check (cases::same (cold.pixels, resident.pixels) && !stats.retry_code
         && (device == backend::cpu || stats.device_tiles == stats.tiles));

  // the tool shows the picture as if the crop were off, from any stage
  auto off = image;
  off.stack[1].enabled = false;
  const auto key = [&] (const edit &e, const render_options &o)
    { return make_cache_key (*photo.request (e, o), photo.image); };
  render_options tool{};
  unframe (tool, image, frame);
  check (tool.unframed == std::set{ frame }
         && photo_bounds (image, photo.image, tool)
                == pixel_rect{ 0, 0, 37, 23 });
  check (cases::same (photo.render (image, tool).pixels,
                      photo.render (off).pixels));
  render_options unrelated{}, framed{};
  unframe (unrelated, image, last);
  check (unrelated.unframed.empty ());
  tool.region = framed.region = { 0, 0, 5, 5 };
  check (key (image, tool) == key (off, framed)
         && key (image, tool) != key (image, framed));

  // a layer made of this same edit loses the crop as well, and stays
  // registered
  image.stack.push_back ({ instance_id{ 5 }, overlay{ {}, frame } });
  off.stack.push_back (image.stack.back ());
  tool.region = {};
  check (cases::same (photo.render (image, tool).pixels,
                      photo.render (off).pixels));

  tool.unframed = { first };
  check (cases::rejects ([&] { photo.request (image, tool); }));
  tool.unframed = { instance_id{ 99 } };
  check (cases::rejects ([&] { photo.request (image, tool); }));
  tool.unframed = { frame };
  tool.purpose = render_purpose::export_file;
  check (cases::rejects ([&] { photo.request (image, tool); }));
  image.stack[1].opacity = .5f;
  check (validate_order (image) == order_error::wrong_stage);
}

static void
_history ()
{
  cases::profile paths;
  const auto chart = paths.output / "chart.tif";
  cases::write_chart (chart);
  edit_events events;
  catalog_store store (paths.database);
  const auto version = import_source (store, events, chart);
  const instance_id id{ 1 };
  const crop_settings before{
    .25f, 0, 1, 1, crop_aspect::fixed, { 239, 100 }
  };
  auto after = before;
  after.left = .5f;
  after.ratio = before.ratio.turned ();
  {
    auto doc = document_session::open (store, version);
    edit_actions actions (doc.editor, events);
    const auto session = doc.editor.id ();
    check (actions.send (session,
                         add_instance{ { id, operation_values (before) }, {} })
           == action_result::changed);
    check (actions.send (session,
                         replace_settings{ id, operation_values (after) })
           == action_result::changed);
    check (actions.send (session, undo{}) == action_result::changed);
    check (
        std::get<operation_values> (doc.editor.current ()->stack.at (0).params)
            .as<crop_settings> ()
        == before);
    check (actions.send (session, redo{}) == action_result::changed
           && doc.save (store, events));
    auto broken = after;
    broken.right = broken.left;
    check (actions.send (session,
                         replace_settings{ id, operation_values (broken) })
           == action_result::rejected);
  }
  const auto doc = document_session::open (store, version);
  check (
      std::get<operation_values> (doc.editor.current ()->stack.at (0).params)
          .as<crop_settings> ()
      == after);
}

int
main (int argc, char **argv)
{
  const auto device = argc == 1 ? backend::cpu
                      : std::string_view (argv[1]) == "vulkan"
                          ? backend::vulkan
                          : backend::opencl;
  const cases::labels photo (37, 23);
  _bounds (photo);
  _stored (photo);
  _view (photo, device);
  _history ();
  for (const auto *spec : operations ())
    if (spec->geometry)
      cases::check_geometry (defaults (spec->name), photo);
  cases::check_geometry (crop_settings{ .3f, .1f, .7f, .8f }, photo);
  cases::check_geometry (crop_settings{ .3f, .1f, .7f, .8f },
                         cases::labels (13, 9, .5));
}
