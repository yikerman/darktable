/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ir/edit_codec.h"

#include <algorithm>
#include <bit>
#include <cstring>
#include <set>
#include <stdexcept>
#include <type_traits>

namespace dt
{
namespace
{
// raster and profile payloads live outside the edit, addressed by content
constexpr std::size_t max_items = 65536;

// for what cannot become an edit at all. its rules are in validate_order()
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
}

template <typename IO, typename T>
void
_flag (IO &io, T &value)
{
  std::uint8_t bit = value;
  _number (io, bit);
  if constexpr (std::is_same_v<IO, reader>)
    {
      _require (bit <= 1);
      value = bit;
    }
}

template <typename IO, typename T>
void
_enum (IO &io, T &value, std::uint32_t last)
{
  auto code = static_cast<std::uint32_t> (value);
  _number (io, code);
  if constexpr (std::is_same_v<IO, reader>)
    {
      _require (code <= last);
      value = static_cast<T> (code);
    }
}

template <typename IO>
std::size_t
_count (IO &io, std::size_t size, std::size_t limit = max_items)
{
  auto n = static_cast<std::uint32_t> (size);
  _number (io, n);
  // each item takes a byte or more, so a false number reserves no memory
  if constexpr (std::is_same_v<IO, reader>)
    _require (n <= limit && n <= io.data.size ());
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
  if constexpr (std::is_same_v<IO, reader>)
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
      // the closed flag of encodings 4-8 implies squared falloff either way
      std::uint8_t kind = s->linear_falloff ? 2 : s->closed;
      _number (io, kind);
      if constexpr (std::is_same_v<IO, reader>)
        {
          _require (kind <= (io.encoding >= 9 ? 2 : 1));
          s->closed = kind == 1;
          s->linear_falloff = kind == 2;
        }
      const auto n = _count (io, s->knots.size ());
      if constexpr (std::is_same_v<IO, reader>)
        s->knots.resize (n);
      for (auto &k : s->knots)
        {
          point (k.point);
          _number (io, k.radius);
          _number (io, k.hardness);
          _number (io, k.density);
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
  else if (auto layer = _choice<layer_source> (io, value, "layer"))
    {
      if (_present (io, layer->revision))
        _number (io, layer->revision->value);
      if (_present (io, layer->through))
        _number (io, layer->through->value);
    }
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
  std::uint32_t version = 0;
  _number (io, version);
  _fields (io, values.fields, false);
  upgrade_operation (values, version);
}

template <typename IO>
void
_refinement (IO &io, auto &r)
{
  _enum (io, r.from, 1);
  _number (io, r.feather);
  _number (io, r.blur);
  _number (io, r.contrast);
  _number (io, r.brightness);
  _number (io, r.details);
  _flag (io, r.feather_first);
}

template <typename IO>
void
_mask (IO &io, auto &part)
{
  _number (io, part.producer.value);
  _number (io, part.opacity);
  _flag (io, part.invert);
  _flag (io, part.enabled);
  _text (io, part.name, 1024);
  _refinement (io, part.refine);
  if (auto constant = _choice<float> (io, part.value, "constant"))
    _number (io, *constant);
  else if (auto t = _choice<threshold> (io, part.value, "threshold"))
    {
      _enum (io, t->from, 1);
      _enum (io, t->component, 2);
      _number (io, t->minimum);
    }
  else if (auto id = _choice<asset_id> (io, part.value, "raster"))
    io.bytes (id->bytes.data (), id->bytes.size ());
  else if (io.encoding >= 7
           && _choice<operation_raster> (io, part.value, "operation-raster"))
    return;
  else if (auto band = _choice<parametric> (io, part.value, "parametric"))
    {
      if constexpr (std::is_same_v<IO, reader>)
        if (io.encoding == 4)
          {
            guide from{};
            _enum (io, from, 1);
            _enum (io, band->component, std::uint32_t (mask_channel::lab_hue));
            auto &side = band->bands[std::size_t (from)];
            side.enabled = true;
            for (auto &v : side.limits)
              _number (io, v);
            return;
          }
      _enum (io, band->component, std::uint32_t (mask_channel::lab_hue));
      if (io.encoding >= 6)
        {
          _number (io, band->boost);
          _enum (io, band->view, std::uint32_t (range_view::both));
        }
      for (auto &side : band->bands)
        {
          _flag (io, side.enabled);
          _flag (io, side.invert);
          for (auto &v : side.limits)
            _number (io, v);
        }
    }
  else if (auto group = _choice<mask_group> (io, part.value, "group"))
    {
      if (io.encoding >= 5)
        _enum (io, group->combine, DT_MASKS_COMBINE_SCREEN);
      if (io.encoding >= 6)
        _text (io, group->note, 63);
      const auto n = _count (io, group->members.size ());
      if constexpr (std::is_same_v<IO, reader>)
        group->members.resize (n);
      for (auto &member : group->members)
        {
          _number (io, member.child.value);
          _enum (io, member.combine, DT_MASKS_COMBINE_SCREEN);
          _flag (io, member.enabled);
          _number (io, member.opacity);
          _flag (io, member.invert);
          if (io.encoding >= 5)
            _refinement (io, member.refine);
        }
    }
  else
    _require (_drawing (io, part.value));
}

void
_version (auto &io)
{
  if (io.tag ("version"))
    _number (io, io.encoding);
  if (io.encoding > edit_encoding)
    throw std::invalid_argument (
        "edit was saved by a newer version of darktable");
  if (io.encoding < oldest_encoding)
    throw std::invalid_argument (
        "edit was saved by an older version of darktable that this one cannot "
        "read");
}

template <typename IO>
void
_masks (IO &io, auto &image)
{
  const auto masks = _count (io, image.masks.size ());
  if constexpr (std::is_same_v<IO, reader>)
    {
      for (std::size_t i = 0; i < masks; ++i)
        {
          mask_id id{};
          _number (io, id.value);
          // an edit has one saved form
          _require (image.masks.empty () || image.masks.rbegin ()->first < id);
          _mask (io, image.masks[id]);
        }
    }
  else
    for (auto &[id, part] : image.masks)
      {
        _number (io, id.value);
        _mask (io, part);
      }
}

template <typename IO>
void
_parts (IO &io, auto &image)
{
  const auto count = _count (io, image.stack.size ());
  if constexpr (std::is_same_v<IO, reader>)
    image.stack.resize (count);
  for (auto &item : image.stack)
    {
      _number (io, item.id.value);
      _operation (io, item.params);
      _flag (io, item.enabled);
      if (_present (io, item.coverage))
        _number (io, item.coverage->value);
      _number (io, item.opacity);
      _enum (io, item.mode, UINT32_MAX);
      _number (io, item.blend_ev);
      _text (io, item.name, max_instance_name_bytes);
      if (io.encoding >= 5)
        {
          _flag (io, item.blend_enabled);
          _flag (io, item.mask_locked);
        }
      if (io.encoding >= 8)
        _flag (io, item.name_edited);
      else if constexpr (std::is_same_v<IO, reader>)
        // older edits do not distinguish automatic names from authored ones
        item.name_edited = !item.name.empty ();
    }

  _masks (io, image);
}

template <typename IO>
void
_input (IO &io, auto &color)
{
  bool replaced = color.profile != DT_COLORSPACE_NONE;
  _flag (io, replaced);
  if (replaced)
    _enum (io, color.profile, DT_COLORSPACE_LAST - 1);
  if (_present (io, color.icc))
    io.bytes (color.icc->bytes.data (), color.icc->bytes.size ());
  _enum (io, color.gamut, std::uint32_t (color_gamut::srgb));
}

template <typename IO>
void
_output (IO &io, auto &t, auto &profile)
{
  _require (io.tag ("output"));
  _enum (io, t.type, DT_COLORSPACE_LAST - 1);
  const auto length = strnlen (t.filename, sizeof (t.filename));
  std::string name (t.filename, length);
  _text (io, name, sizeof (t.filename) - 1);
  if constexpr (std::is_same_v<IO, reader>)
    std::memcpy (t.filename, name.c_str (), name.size () + 1);
  _enum (io, t.intent, DT_INTENT_LAST - 1);
  _flag (io, t.bpc);
  _number (io, t.peak);
  _require (io.tag ("profile"));
  if (_present (io, profile))
    io.bytes (profile->bytes.data (), profile->bytes.size ());
}

template <typename IO>
void
_colors (IO &io, auto &change)
{
  _require (io.tag ("darktable-colors"));
  _version (io);
  if (_present (io, change.input))
    _input (io, *change.input);
  if (_present (io, change.working))
    _enum (io, *change.working, DT_COLORSPACE_LAST - 1);
  if (_present (io, change.output))
    _output (io, change.output->target, change.output->profile);
}

template <typename IO>
void
_edit (IO &io, auto &image)
{
  _require (io.tag ("darktable-edit"));
  _version (io);
  _require (io.tag ("source"));
  io.bytes (image.source.bytes.data (), image.source.bytes.size ());
  _enum (io, image.input.kind, std::uint32_t (input_kind::linear_raw));
  _enum (io, image.input.color, std::uint32_t (sensor_color::as_shot));
  _require (io.tag ("color"));
  _input (io, image.color);
  _enum (io, image.working, DT_COLORSPACE_LAST - 1);
  _output (io, image.output, image.output_profile);
  _parts (io, image);
}

// recipe metadata only. A live edit always has its own original
template <typename IO>
void
_mosaic (IO &io, auto &kind)
{
  if constexpr (std::is_same_v<IO, reader>)
    {
      if (!io.tag ("darktable-mosaic-1"))
        return;
      kind.emplace ();
    }
  else
    {
      if (!kind)
        return;
      io.tag ("darktable-mosaic-1");
    }
  _enum (io, *kind, std::uint32_t (input_kind::monochrome));
  _require (*kind >= input_kind::bayer && *kind <= input_kind::monochrome);
}

bool
_valid (const partial_settings &preset)
{
  if (preset.edited_name.size () > max_instance_name_bytes
      || preset.edited_name.contains ('\0'))
    return false;
  if (preset.blend)
    {
      const auto &b = *preset.blend;
      instance item{ b.producer, preset.values, preset.enabled,
                     b.coverage, b.opacity,     b.mode,
                     {},         b.blend_ev,    b.enabled };
      if (!validate_fragment ({ { item }, b.masks }))
        return false;
    }
  const auto op = bind_operation (preset.values);
  if (!op
      || (preset.source_mosaic
          && (!op->spec->adapt_mosaic
              || op->lacks ({ *preset.source_mosaic }))))
    return false;
  const std::set<std::string> keys (preset.keys.begin (), preset.keys.end ());
  return !keys.empty () && keys.size () == preset.keys.size ()
         && std::ranges::all_of (
             keys, [&] (const std::string &key)
               { return preset.values.fields.contains (key); });
}

template <typename IO>
void
_preset (IO &io, auto &preset)
{
  _mosaic (io, preset.source_mosaic);
  const bool extended = io.tag ("darktable-preset");
  _require (extended || io.tag ("darktable-settings"));
  _version (io);
  _operation (io, preset.values);
  const auto n = _count (io, preset.keys.size ());
  if constexpr (std::is_same_v<IO, reader>)
    preset.keys.resize (n);
  for (auto &key : preset.keys)
    _text (io, key, 128);
  if (!extended)
    return;
  _flag (io, preset.enabled);
  if (_present (io, preset.blend))
    {
      auto &b = *preset.blend;
      _number (io, b.producer.value);
      if (_present (io, b.coverage))
        _number (io, b.coverage->value);
      _number (io, b.opacity);
      _enum (io, b.mode, UINT32_MAX);
      _number (io, b.blend_ev);
      _flag (io, b.enabled);
      _masks (io, b);
    }
  if (io.encoding >= 8)
    _text (io, preset.edited_name, max_instance_name_bytes);
}

template <typename T>
T
_decode (std::span<const std::uint8_t> bytes, void (*read) (reader &, T &))
{
  reader in{ bytes };
  T value{};
  read (in, value);
  _require (in.data.empty ());
  return value;
}
}

std::vector<std::uint8_t>
encode_edit (const valid_edit &image)
{
  writer out;
  _edit (out, *image);
  return std::move (out.data);
}

valid_edit
decode_edit (std::span<const std::uint8_t> bytes)
{
  return checked (validate_order (_decode<edit> (bytes, _edit)));
}

std::vector<std::uint8_t>
encode_fragment (const valid_fragment &parts)
{
  writer out;
  const auto &options = parts.choices ();
  _mosaic (out, options.source_mosaic);
  if (!options.order.empty () || !options.reset.empty ())
    {
      out.tag ("darktable-style-1");
      _count (out, options.order.size ());
      for (const auto &[operation, name] : options.order)
        {
          _text (out, operation, 255);
          _text (out, name, max_instance_name_bytes);
        }
      _count (out, options.reset.size ());
      for (const auto id : options.reset)
        _number (out, id.value);
    }
  edit image{};
  image.stack = parts->stack;
  image.masks = parts->masks;
  _edit (out, std::as_const (image));
  return std::move (out.data);
}

valid_fragment
decode_fragment (std::span<const std::uint8_t> bytes)
{
  reader in{ bytes };
  fragment_choices options;
  _mosaic (in, options.source_mosaic);
  if (in.tag ("darktable-style-1"))
    {
      options.order.resize (_count (in, 0));
      for (auto &[operation, name] : options.order)
        {
          _text (in, operation, 255);
          _text (in, name, max_instance_name_bytes);
        }
      for (auto n = _count (in, 0); n; --n)
        {
          instance_id id{};
          _number (in, id.value);
          _require (options.reset.insert (id).second);
        }
    }
  auto image = _decode<edit> (in.data, _edit);
  return checked (
      validate_fragment ({ std::move (image.stack), std::move (image.masks) },
                         std::move (options)));
}

std::vector<std::uint8_t>
encode_settings (const partial_settings &preset)
{
  if (!_valid (preset))
    throw std::invalid_argument ("invalid operation preset");
  writer out;
  _preset (out, preset);
  return std::move (out.data);
}

partial_settings
decode_settings (std::span<const std::uint8_t> bytes)
{
  auto preset = _decode<partial_settings> (bytes, _preset);
  _require (_valid (preset));
  return preset;
}

std::vector<std::uint8_t>
encode_colors (const color_change &change)
{
  writer out;
  _colors (out, change);
  return std::move (out.data);
}

color_change
decode_colors (std::span<const std::uint8_t> bytes)
{
  return _decode<color_change> (bytes, _colors);
}
}
