/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "tests/laws/edits.hpp"
#include "tests/laws/pictures.hpp"

#include <array>
#include <format>

namespace dt::laws
{
static decltype (decoded_image::pixels)
_codes (dice &d, const input_facts &facts)
{
  constexpr sample_format sensor{ color_model::none, channel_role::sensor };
  auto samples
      = noise (d, facts.full, sensor, {}, facts.white, brightness::common);
  if (d.one_in (2))
    return samples;
  auto codes = sample_buffer<std::uint16_t>::allocate (facts.full, sensor);
  const auto r = facts.full;
  for (int y = r.y; y < r.y + r.height; ++y)
    for (int x = r.x; x < r.x + r.width; ++x)
      codes (x, y) = std::uint16_t (std::clamp (samples (x, y), 0.f, 65535.f));
  return codes;
}

photograph
any_photograph (dice &d)
{
  using enum input_kind;
  const auto kind = d.among (
      { rgb, rgb, rgb, bayer, bayer, xtrans, four_color, monochrome });
  const std::array<std::uint8_t, 1> file{ 1 };
  const pinned_source source (file);
  auto facts = any_facts (d, kind, d.from (24, 120), d.from (24, 120));
  auto pixels = kind == rgb ? noise (d, facts.full,
                                     { color_model::rgb, channel_role::alpha },
                                     {}, 1, brightness::common)
                            : _codes (d, facts);
  photograph result{ { source.id (), std::move (facts), std::move (pixels) },
                     {} };
  result.available.originals.emplace (source.id (), source);
  // another edit of the same photograph, for a layer
  if (d.one_in (3))
    {
      const auto other = any_edit (d, result);
      result.available.revisions.emplace (revision_id{ 1 }, other);
    }
  return result;
}

namespace
{
struct author
{
  dice &d;
  const photograph &photo;
  edit image;
  std::int64_t last_instance = 0, last_mask = 0;

  instance &
  any_instance ()
  {
    return image.stack[d.below (int (image.stack.size ()))];
  }

  // where a new instance can have rgb on both sides
  std::optional<instance_id>
  place ()
  {
    std::vector<std::optional<instance_id>> places{ std::nullopt };
    for (const auto &item : image.stack)
      if (operation (item.params.name).reads == picture::rgb)
        places.push_back (item.id);
    return places[d.below (int (places.size ()))];
  }

  void
  add_instance ()
  {
    std::vector<const operation_spec *> choice;
    for (const auto *spec : operations ())
      if (spec->reads == picture::rgb)
        choice.push_back (spec);
    const auto &spec = *choice[d.below (int (choice.size ()))];
    instance item{ { ++last_instance },
                   any_settings (d, spec, photo.original.facts, true) };
    if (auto *layer = layer_of (item.params))
      {
        if (!photo.available.revisions.empty () && d.one_in (2))
          layer->revision = photo.available.revisions.begin ()->first;
        else if (!image.stack.empty ())
          layer->through = any_instance ().id;
      }
    if (d.one_in (2))
      image.stack.push_back (std::move (item));
    else if (const auto changed
             = insert_instance (image, std::move (item), place ()))
      image = **changed;
  }

  void
  add_mask ()
  {
    std::vector<mask_id> others;
    for (const auto &[id, part] : image.masks)
      others.push_back (id);
    const auto producer = std::size_t (d.below (int (image.stack.size ())));
    const mask_id id{ ++last_mask };
    image.masks.emplace (id, any_mask (d, image.stack[producer].id, others));
    // its producer or a later one uses it
    if (!d.one_in (4))
      image
          .stack[producer
                 + std::size_t (
                     d.below (int (image.stack.size () - producer)))]
          .coverage = id;
  }

  void
  blend ()
  {
    // without the divisions and the root, which make any difference of a
    // rounding next to nothing
    static constexpr std::array modes{ DEVELOP_BLEND_MULTIPLY,
                                       DEVELOP_BLEND_AVERAGE,
                                       DEVELOP_BLEND_ADD,
                                       DEVELOP_BLEND_SUBTRACT,
                                       DEVELOP_BLEND_DIFFERENCE,
                                       DEVELOP_BLEND_LIGHTNESS,
                                       DEVELOP_BLEND_CHROMATICITY,
                                       DEVELOP_BLEND_DIFFERENCE2,
                                       DEVELOP_BLEND_NORMAL2,
                                       DEVELOP_BLEND_RGB_R,
                                       DEVELOP_BLEND_RGB_G,
                                       DEVELOP_BLEND_RGB_B,
                                       DEVELOP_BLEND_SUBTRACT_INVERSE };
    auto &item = any_instance ();
    item.opacity = d.number (0, 1);
    if (d.one_in (2))
      item.mode = modes[d.below (int (modes.size ()))];
    if (d.one_in (4))
      item.mode = dt_develop_blend_mode_t (unsigned (item.mode)
                                           | unsigned (DEVELOP_BLEND_REVERSE));
    if (d.one_in (4))
      item.blend_ev = d.number (-2, 2);
    if (!image.masks.empty () && !d.one_in (4))
      item.coverage = std::next (image.masks.begin (),
                                 d.below (int (image.masks.size ())))
                          ->first;
  }

  void
  change ()
  {
    switch (image.stack.empty () ? 0 : d.below (8))
      {
      case 0:
      case 1:
        return add_instance ();
      case 2:
      case 3:
      case 4:
        return add_mask ();
      case 5:
        any_instance ().enabled = d.one_in (4);
        return;
      default:
        return blend ();
      }
  }
};
}

valid_edit
any_edit (dice &d, const photograph &photo)
{
  auto start = *initial_edit (photo.original);
  start.color.gamut = d.upto (color_gamut::rec2020);
  if (const auto &dng = photo.original.facts.dng;
      dng && dng->profile && !d.one_in (4))
    start.color.profile = DT_COLORSPACE_DNG_LOOK;
  else if (photo.original.facts.kind () == input_kind::bayer && d.one_in (4))
    start.color.profile = DT_COLORSPACE_LIN_REC2020;
  // a layer in another working space would need the file
  if (const auto &others = photo.available.revisions; !others.empty ())
    start.working = others.begin ()->second->working;
  else if (photo.original.facts.mosaic ())
    start.working
        = d.among ({ DT_COLORSPACE_LIN_REC709, DT_COLORSPACE_LIN_REC2020,
                     DT_COLORSPACE_PROPHOTO_RGB });
  for (auto &item : start.stack)
    item.params = any_settings (d, operation (item.params.name),
                                photo.original.facts, true);
  auto kept = checked (validate_order (std::move (start)));
  for (int n = d.below (12); n; --n)
    kept = any_change (d, photo, kept);
  return kept;
}

valid_edit
any_change (dice &d, const photograph &photo, const valid_edit &image)
{
  author a{ d, photo, *image };
  for (const auto &item : image->stack)
    a.last_instance = std::max (a.last_instance, item.id.value);
  if (!image->masks.empty ())
    a.last_mask = image->masks.rbegin ()->first.value;
  a.change ();
  const auto next = validate_order (std::move (a.image));
  if (!next)
    return image;
  return check_frame (*next, geometry_of (original_frame (photo.original)))
      .value_or (image);
}

static pixel_rect
_part (dice &d, pixel_rect r)
{
  const int w = d.from (1, r.width), h = d.from (1, r.height);
  return { r.x + d.below (r.width - w + 1), r.y + d.below (r.height - h + 1),
           w, h };
}

render_options
any_options (dice &d, const edit &image, const decoded_image &original)
{
  render_options options{};
  if (d.one_in (3))
    options.grid.scale = d.among ({ .5, .3, 1.75 });
  // a stage before rgb is no picture
  std::vector<instance_id> stages;
  bool rgb = picture_of (image.input.kind) == picture::rgb;
  for (const auto &item : image.stack)
    {
      const auto &spec = operation (item.params.name);
      rgb |= spec.gives == picture::rgb;
      if (rgb)
        stages.push_back (item.id);
      if (spec.reframes () && d.one_in (4))
        options.unframed.insert (item.id);
    }
  if (!stages.empty () && d.one_in (4))
    options.through = stages[d.below (int (stages.size ()))];
  const auto reached = [&] (instance_id id)
    {
      for (const auto &item : image.stack)
        {
          if (item.id == id)
            return true;
          if (item.id == options.through)
            return false;
        }
      return false;
    };
  for (const auto &[id, part] : image.masks)
    if (part.enabled && reached (part.producer) && d.one_in (3))
      options.plane = id;
  options.detail = image.input.kind != input_kind::rgb && d.one_in (3);
  if (!options.unframed.empty ())
    {
      // bypassing a crop may invalidate a later perspective correction
      edit shown = image;
      for (auto &item : shown.stack)
        if (options.unframed.contains (item.id))
          item.enabled = false;
      const auto valid = validate_order (std::move (shown));
      if (!valid
          || !check_frame (*valid, geometry_of (original_frame (original))))
        options.unframed.clear ();
    }
  const auto bounds = photo_bounds (image, original, options);
  options.region = d.one_in (3) ? bounds : _part (d, bounds);
  if (d.one_in (4))
    {
      options.region = bounds;
      options.measurements.push_back (
          { d.upto (measurement_kind::waveform),
            d.among ({ measurement_space::working, measurement_space::delivery,
                       measurement_space::linear_rec709,
                       measurement_space::lab }),
            _part (d, bounds) });
    }
  return options;
}

std::string
describe (const edit &image)
{
  std::string text = std::format (
      "input {}/{} working {} gamut {}\n", int (image.input.kind),
      int (image.input.color), int (image.working), int (image.color.gamut));
  for (const auto &item : image.stack)
    {
      text += std::format ("    {}{} {}", item.enabled ? "" : "off ",
                           item.id.value, describe (item.params));
      if (item.coverage || item.opacity != 1
          || item.mode != DEVELOP_BLEND_NORMAL2)
        text
            += std::format (" | mask {} opacity {} mode {:#x} ev {}",
                            item.coverage ? item.coverage->value : 0,
                            item.opacity, unsigned (item.mode), item.blend_ev);
      text += '\n';
    }
  for (const auto &[id, part] : image.masks)
    {
      const auto &r = part.refine;
      text += std::format (
          "    mask {} of {}{}{} opacity {} refine from {} feather {} blur {} "
          "contrast {} brightness {} details {} first {}: ",
          id.value, part.producer.value, part.enabled ? "" : " off",
          part.invert ? " inverted" : "", part.opacity, int (r.from),
          r.feather, r.blur, r.contrast, r.brightness, r.details,
          r.feather_first);
      if (const auto shape = drawing (part))
        text += describe (operation_fields{ { "shape", *shape } });
      else if (const auto *v = std::get_if<float> (&part.value))
        text += std::format ("constant {}", *v);
      else if (const auto *t = std::get_if<threshold> (&part.value))
        text += std::format ("threshold {} {} {}", int (t->from),
                             int (t->component), t->minimum);
      else if (const auto *p = std::get_if<parametric> (&part.value))
        {
          text += std::format ("parametric {}", int (p->component));
          for (const auto &band : p->bands)
            text += std::format (" ({}, {}, {} {} {} {})", band.enabled,
                                 band.invert, band.limits[0], band.limits[1],
                                 band.limits[2], band.limits[3]);
        }
      else if (const auto *group = std::get_if<mask_group> (&part.value))
        for (const auto &m : group->members)
          text += std::format ("({} op {}{}{} {}) ", m.child.value,
                               int (m.combine), m.enabled ? "" : " off",
                               m.invert ? " inverted" : "", m.opacity);
      text += '\n';
    }
  return text;
}

std::string
describe (const render_options &o)
{
  std::string text = std::format (
      "    region {} scale {} through {} plane {} detail {} unframed {}",
      describe (o.region), o.grid.scale, o.through ? o.through->value : 0,
      o.plane ? o.plane->value : 0, o.detail, o.unframed.size ());
  for (const auto &m : o.measurements)
    text += std::format (" measure {} in {} of {}", int (m.kind),
                         int (m.space), describe (m.region));
  return text;
}
}
