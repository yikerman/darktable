/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ir/edit_codec.h"
#include "ir/edit_order.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstring>
#include <stdexcept>
#include <type_traits>

namespace dt
{
namespace
{
// raster and profile payloads live outside the edit, addressed by content
constexpr std::size_t max_bytes = 16 * 1024 * 1024;
constexpr std::size_t max_items = 65536;

void
_require (bool valid)
{
  if (!valid)
    throw std::invalid_argument ("invalid or unsupported photographic edit");
}

struct writer
{
  static constexpr auto encoding = edit_encoding;
  std::vector<std::uint8_t> data;

  void
  bytes (const void *source, std::size_t n)
  {
    _require (n <= max_bytes - data.size ());
    const auto first = static_cast<const std::uint8_t *> (source);
    data.insert (data.end (), first, first + n);
  }

  template <std::size_t N>
  bool
  tag (const char (&name)[N])
  {
    bytes (name, N);
    return true;
  }
};

struct reader
{
  std::span<const std::uint8_t> data;
  std::uint32_t encoding = 1;

  void
  bytes (void *dest, std::size_t n)
  {
    _require (n <= data.size ());
    std::memcpy (dest, data.data (), n);
    data = data.subspan (n);
  }

  template <std::size_t N>
  bool
  tag (const char (&name)[N])
  {
    if (data.size () < N || std::memcmp (data.data (), name, N))
      return false;
    data = data.subspan (N);
    return true;
  }
};

// only fixed-width integers and binary32 cross this boundary, little endian
template <typename IO, typename T>
void
_number (IO &io, T &value)
{
  using U = std::remove_const_t<T>;
  static_assert (
      std::is_same_v<U, std::uint8_t> || std::is_same_v<U, std::uint32_t>
      || std::is_same_v<U, std::int32_t> || std::is_same_v<U, std::int64_t>
      || std::is_same_v<U, float>);
  auto bytes = std::bit_cast<std::array<std::uint8_t, sizeof (U)>> (value);
  if constexpr (std::endian::native == std::endian::big)
    std::ranges::reverse (bytes);
  io.bytes (bytes.data (), bytes.size ());
  if constexpr (std::is_same_v<IO, reader>)
    {
      if constexpr (std::endian::native == std::endian::big)
        std::ranges::reverse (bytes);
      value = std::bit_cast<U> (bytes);
    }
  if constexpr (std::is_same_v<U, float>)
    _require (std::isfinite (value));
}

template <typename IO, typename T>
void
_flag (IO &io, T &value)
{
  _require (value == 0 || value == 1);
  std::uint8_t bit = value;
  _number (io, bit);
  _require (bit <= 1);
  if constexpr (std::is_same_v<IO, reader>)
    value = bit;
}

template <typename IO, typename T>
void
_enum (IO &io, T &value, std::uint32_t last)
{
  auto code = static_cast<std::uint32_t> (value);
  _number (io, code);
  _require (code <= last);
  if constexpr (std::is_same_v<IO, reader>)
    value = static_cast<T> (code);
}

std::size_t
_count (auto &io, std::size_t size, std::size_t limit = max_items)
{
  _require (size <= limit);
  auto n = static_cast<std::uint32_t> (size);
  _number (io, n);
  _require (n <= limit);
  return n;
}

template <typename IO>
void
_text (IO &io, auto &s, std::size_t limit)
{
  const auto n = _count (io, s.size (), limit);
  if constexpr (std::is_same_v<IO, reader>)
    s.resize (n);
  io.bytes (s.data (), n);
  _require (s.find ('\0') == std::string::npos);
}

template <typename IO>
bool
_present (IO &io, auto &value)
{
  bool present = value.has_value ();
  _flag (io, present);
  if constexpr (std::is_same_v<IO, reader>)
    if (present)
      value.emplace ();
  return present;
}

// tags identify settings independently of their position in the C++ variant
template <typename T, typename IO, typename V, std::size_t N>
auto
_choice (IO &io, V &value, const char (&name)[N])
{
  if constexpr (std::is_same_v<IO, reader>)
    {
      if (io.tag (name))
        return &value.template emplace<T> ();
      return static_cast<T *> (nullptr);
    }
  else
    {
      const T *p = std::get_if<T> (&value);
      if (p)
        io.tag (name);
      return p;
    }
}

void
_opacity (auto &io, auto &value)
{
  _number (io, value);
  _require (value >= 0 && value <= 1);
}

void _fields (writer &io, const operation_fields &fields, bool entry);
void _fields (reader &io, operation_fields &fields, bool entry);

// one layout for the shape of a mask and of an operation field
template <typename IO>
bool
_drawing (IO &io, auto &shape)
{
  const auto point = [&] (auto &p)
    {
      _number (io, p.x);
      _number (io, p.y);
    };
  if (auto e = _choice<ellipse> (io, shape, "ellipse"))
    {
      point (e->center);
      _number (io, e->rx);
      _number (io, e->ry);
      _number (io, e->angle);
      _number (io, e->border);
      _flag (io, e->proportional);
    }
  else if (auto g = _choice<gradient> (io, shape, "gradient"))
    {
      point (g->center);
      _number (io, g->angle);
      _number (io, g->width);
      _number (io, g->curvature);
      _flag (io, g->sigmoid);
    }
  else if (auto s = _choice<stroke> (io, shape, "stroke"))
    {
      _flag (io, s->closed);
      const auto n = _count (io, s->knots.size ());
      if constexpr (std::is_same_v<IO, reader>)
        s->knots.resize (n);
      for (auto &k : s->knots)
        {
          point (k.point);
          _number (io, k.radius);
          _opacity (io, k.hardness);
          _opacity (io, k.density);
          if (_present (io, k.in))
            point (*k.in);
          if (_present (io, k.out))
            point (*k.out);
        }
    }
  else
    return false;
  return true;
}

template <typename IO>
void
_value (IO &io, auto &value, bool entry = false)
{
  if (auto real = _choice<float> (io, value, "real"))
    _number (io, *real);
  else if (auto integer = _choice<std::int32_t> (io, value, "int"))
    _number (io, *integer);
  else if (auto flag = _choice<bool> (io, value, "bool"))
    _flag (io, *flag);
  else if (auto text = _choice<std::string> (io, value, "text"))
    _text (io, *text, 65536);
  else if (auto array = _choice<std::vector<float>> (io, value, "array"))
    {
      const auto n = _count (io, array->size ());
      if constexpr (std::is_same_v<IO, reader>)
        array->resize (n);
      for (auto &sample : *array)
        _number (io, sample);
    }
  else if (auto shape = _choice<drawn_shape> (io, value, "shape"))
    _require (_drawing (io, *shape));
  else if (entry)
    _require (false);
  else if (auto asset = _choice<std::optional<asset_id>> (io, value, "asset"))
    {
      if (_present (io, *asset))
        io.bytes ((*asset)->bytes.data (), (*asset)->bytes.size ());
    }
  else if (auto entries
           = _choice<std::vector<operation_record>> (io, value, "records"))
    {
      const auto n = _count (io, entries->size ());
      if constexpr (std::is_same_v<IO, reader>)
        entries->resize (n);
      for (auto &record : *entries)
        _fields (io, record.fields, true);
    }
  else
    _require (false);
}

void
_fields (writer &io, const operation_fields &fields, bool entry)
{
  _count (io, fields.size ());
  for (const auto &[key, value] : fields)
    {
      _text (io, key, 128);
      _value (io, value, entry);
    }
}

void
_fields (reader &io, operation_fields &fields, bool entry)
{
  for (auto n = _count (io, 0); n; --n)
    {
      std::string key;
      _text (io, key, 128);
      _require (fields.empty () || fields.rbegin ()->first < key);
      _value (io, fields[key], entry);
    }
}

void
_operation (writer &io, const operation_values &values)
{
  _text (io, values.name, 128);
  const auto version = operation (values.name).version ();
  _number (io, version);
  _fields (io, values.fields, false);
}

// the saved fields describe themselves, because an older version may have
// had other names and types than the current operation
void
_operation (reader &io, operation_values &values)
{
  _text (io, values.name, 128);
  std::uint32_t version = 1;
  if (io.encoding >= 2)
    _number (io, version);
  _fields (io, values.fields, false);
  upgrade_operation (values, version);
}

// crop had settings of its own before it was a registered operation
template <typename IO>
bool
_former_crop (IO &io, auto &params)
{
  if constexpr (std::is_same_v<IO, reader>)
    if (io.tag ("crop"))
      {
        operation_values values{
          "crop",
          { { "aspect", 0 }, { "aspect_width", 1 }, { "aspect_height", 1 } }
        };
        for (const auto *edge : { "left", "top", "right", "bottom" })
          _number (io, std::get<float> (values.fields[edge] = 0.f));
        upgrade_operation (values, 1);
        params = std::move (values);
        return true;
      }
  return false;
}

void
_settings (auto &io, auto &params)
{
  if (auto e = _choice<exposure> (io, params, "exposure"))
    {
      _number (io, e->ev);
      _number (io, e->black);
      _flag (io, e->deflicker);
      _number (io, e->percentile);
      _number (io, e->target);
      _flag (io, e->compensate_bias);
      _flag (io, e->compensate_highlights);
      _require (std::abs (e->ev) <= 18 && std::abs (e->black) <= 1
                && std::abs (e->target) <= 18 && e->percentile >= 0
                && e->percentile <= 100);
    }
  else if (auto c = _choice<color_contrast> (io, params, "colorcontrast"))
    {
      _number (io, c->a_scale);
      _number (io, c->a_offset);
      _number (io, c->b_scale);
      _number (io, c->b_offset);
      _flag (io, c->unbound);
      _require (c->a_scale >= 0 && c->a_scale <= 5 && c->b_scale >= 0
                && c->b_scale <= 5);
    }
  else if (auto w = _choice<white_balance> (io, params, "temperature"))
    for (auto &gain : w->gains)
      _number (io, gain);
  else if (auto adapted = _choice<calibration> (io, params, "calibration"))
    {
      if (_present (io, adapted->illuminant))
        for (auto &component : *adapted->illuminant)
          _number (io, component);
    }
  else if (auto layer = _choice<overlay> (io, params, "overlay"))
    {
      if (_present (io, layer->revision))
        _number (io, layer->revision->value);
      if (_present (io, layer->through))
        _number (io, layer->through->value);
    }
  else if (auto s = _choice<sigmoid_settings> (io, params, "sigmoid"))
    {
      _number (io, s->contrast);
      _number (io, s->skew);
      _number (io, s->white);
      _number (io, s->black);
      _require (s->contrast >= .1f && s->contrast <= 10
                && std::abs (s->skew) <= 1 && s->white >= .2f && s->white <= 16
                && s->black >= 0 && s->black <= .15f);
    }
  else if (auto b = _choice<blur> (io, params, "blur"))
    {
      _number (io, b->radius);
      _require (b->radius >= 1);
    }
  else if (auto n = _choice<seeded_noise> (io, params, "noise"))
    {
      _number (io, n->seed);
      _number (io, n->amplitude);
      _require (n->amplitude >= 0);
    }
  else if (auto p = _choice<clone_patch> (io, params, "clone"))
    {
      _number (io, p->x);
      _number (io, p->y);
      _number (io, p->width);
      _number (io, p->height);
      _number (io, p->source_x);
      _number (io, p->source_y);
      _require (p->width > 0 && p->height > 0);
    }
  else if (auto local = _choice<operation_values> (io, params, "operation"))
    _operation (io, *local);
  else if (auto d = _choice<demosaic> (io, params, "demosaic"))
    {
      _enum (io, d->method, std::uint32_t (reconstruction::photosites));
      _enum (io, d->greens, std::uint32_t (green_match::both));
      _number (io, d->median);
      _number (io, d->dual_threshold);
      _number (io, d->smooth);
      _number (io, d->refine);
      _number (io, d->fdc_iso);
      _flag (io, d->sharpen);
      _number (io, d->radius);
      _number (io, d->sensitivity);
      _number (io, d->boost);
      _number (io, d->center);
      _number (io, d->iterations);
      _flag (io, d->gain_map);
    }
  else if (!_former_crop (io, params))
    _require (_choice<raw_prepare> (io, params, "rawprepare"));
}

template <typename IO>
void
_mask (IO &io, auto &part)
{
  _number (io, part.producer.value);
  _opacity (io, part.opacity);
  _flag (io, part.invert);
  _flag (io, part.enabled);
  _text (io, part.name, 1024);
  auto &r = part.refine;
  _enum (io, r.from, 1);
  _number (io, r.feather);
  _number (io, r.blur);
  _number (io, r.contrast);
  _number (io, r.brightness);
  _number (io, r.details);
  _flag (io, r.feather_first);
  if (auto constant = _choice<float> (io, part.value, "constant"))
    _opacity (io, *constant);
  else if (auto t = _choice<threshold> (io, part.value, "threshold"))
    {
      _enum (io, t->from, 1);
      _enum (io, t->component, 2);
      _number (io, t->minimum);
    }
  else if (auto id = _choice<asset_id> (io, part.value, "raster"))
    io.bytes (id->bytes.data (), id->bytes.size ());
  else if (auto band = _choice<parametric> (io, part.value, "parametric"))
    {
      _enum (io, band->from, 1);
      _enum (io, band->component, std::uint32_t (mask_channel::lab_hue));
      for (auto &v : band->limits)
        _number (io, v);
    }
  else if (auto group = _choice<mask_group> (io, part.value, "group"))
    {
      const auto n = _count (io, group->size ());
      if constexpr (std::is_same_v<IO, reader>)
        group->resize (n);
      for (auto &member : *group)
        {
          _number (io, member.child.value);
          _enum (io, member.combine, DT_MASKS_COMBINE_SCREEN);
          _flag (io, member.enabled);
          _opacity (io, member.opacity);
          _flag (io, member.invert);
        }
    }
  else
    _require (_drawing (io, part.value));
}

template <typename IO>
void
_edit (IO &io, auto &image)
{
  _require (io.tag ("darktable-edit"));
  if (io.tag ("version"))
    {
      _number (io, io.encoding);
      _require (io.encoding >= 2);
      if (io.encoding > edit_encoding)
        throw std::invalid_argument (
            "edit was saved by a newer version of darktable");
    }
  _require (io.tag ("source"));
  io.bytes (image.source.bytes.data (), image.source.bytes.size ());
  _enum (io, image.input, std::uint32_t (input_kind::monochrome));
  _enum (io, image.working, DT_COLORSPACE_LAST - 1);
  _require (image.working == DT_COLORSPACE_LIN_REC709
            || image.working == DT_COLORSPACE_LIN_REC2020);
  auto &t = image.output;
  _require (io.tag ("output"));
  _enum (io, t.type, DT_COLORSPACE_LAST - 1);
  _require (dt_color_output_supported (t.type));
  const auto length = strnlen (t.filename, sizeof (t.filename));
  std::string name (t.filename, length);
  _text (io, name, sizeof (t.filename) - 1);
  if constexpr (std::is_same_v<IO, reader>)
    std::memcpy (t.filename, name.c_str (), name.size () + 1);
  _enum (io, t.intent, DT_INTENT_LAST - 1);
  _flag (io, t.bpc);
  _number (io, t.peak);
  _require (t.peak >= 0 && t.peak <= DT_HDR_PQ_PEAK_NITS);
  const bool external = dt_color_target_uses_profile (t.type);
  _require (io.tag ("profile")
            && _present (io, image.output_profile) == external);
  if (image.output_profile)
    io.bytes (image.output_profile->bytes.data (),
              image.output_profile->bytes.size ());

  const auto count = _count (io, image.stack.size ());
  if constexpr (std::is_same_v<IO, reader>)
    image.stack.resize (count);
  for (auto &item : image.stack)
    {
      _number (io, item.id.value);
      _settings (io, item.params);
      _flag (io, item.enabled);
      if (_present (io, item.coverage))
        _number (io, item.coverage->value);
      _opacity (io, item.opacity);
      _enum (io, item.mode, UINT32_MAX);
      _enum (io, item.space, std::uint32_t (blend_space::lab));
      _number (io, item.blend_ev);
      _text (io, item.name, 4096);
    }

  const auto masks = _count (io, image.masks.size ());
  if constexpr (std::is_same_v<IO, reader>)
    {
      for (std::size_t i = 0; i < masks; ++i)
        {
          mask_id id{};
          _number (io, id.value);
          auto [it, added] = image.masks.try_emplace (id);
          _require (added);
          _mask (io, it->second);
        }
    }
  else
    for (auto &[id, part] : image.masks)
      {
        _number (io, id.value);
        _mask (io, part);
      }
  _require (validate_order (image) == order_error::none);
}
}

std::vector<std::uint8_t>
encode_edit (const edit &image)
{
  writer out;
  _edit (out, image);
  return std::move (out.data);
}

edit
decode_edit (std::span<const std::uint8_t> bytes)
{
  _require (bytes.size () <= max_bytes);
  reader in{ bytes };
  edit image{};
  _edit (in, image);
  _require (in.data.empty ());
  return image;
}
}
