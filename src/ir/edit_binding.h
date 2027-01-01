/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "core/color_types.h"
#include "core/contract.hpp"
#include "core/identity.h"
#include "core/input_kind.h"
#include "ir/masks/shape.h"

#include <array>
#include <concepts>
#include <functional>
#include <limits>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

namespace dt
{
struct input_facts;
class typed_settings;
enum class render_purpose;
struct render_options;

// no revision denotes this edit, no stage the final working image. a local
// stage is required unless a filter is declared below. every reference in
// an edit is a field of this type at the top level
struct layer_source
{
  std::optional<revision_id> revision{};
  std::optional<instance_id> through{};
  bool operator== (const layer_source &) const = default;
};

// a filtered source follows its host's operation order. without a reference
// it is either this image with the filter applied, or an empty slot
struct layer_filter
{
  bool current;
  bool (*exclude) (std::string_view name, bool after, bool current);
};

// an ordered list of entries with their own fields, such as strokes
struct operation_record;
using field_value
    = std::variant<float, std::int32_t, bool, std::string, std::vector<float>,
                   std::optional<asset_id>, drawn_shape,
                   std::vector<operation_record>, layer_source>;

using operation_fields = std::map<std::string, field_value, std::less<>>;

// a valid edit has every declared field with the declared type
template <typename T>
const T &
field_of (const operation_fields &fields, std::string_view key)
{
  const auto found = fields.find (key);
  const T *value
      = found == fields.end () ? nullptr : std::get_if<T> (&found->second);
  if (!value)
    broken_contract ("no such operation field: " + std::string (key));
  return *value;
}

struct operation_record
{
  operation_fields fields{};
  bool operator== (const operation_record &other) const;

  template <typename T = float>
  const T &
  get (std::string_view key) const
  {
    return field_of<T> (fields, key);
  }
};

inline bool
operation_record::operator== (const operation_record &other) const
{
  return fields == other.fields;
}

// the settings of an operation, a plain struct with the name it is registered
// under. see ir/operation_definition.hpp
template <class T>
concept operation_settings = requires {
  { T::name } -> std::convertible_to<const char *>;
};

// the saved and transmitted form. only the operation name and its authored
// values are part of a revision
struct operation_values
{
  std::string name{};
  operation_fields fields{};

  operation_values () = default;
  operation_values (std::string name, operation_fields fields)
      : name (std::move (name)), fields (std::move (fields))
  {
  }
  template <operation_settings T> operation_values (const T &settings);

  // change named fields of valid settings, including any coupled fields.
  // a complete replacement is always literal
  void patch (const operation_fields &changes);
  bool operator== (const operation_values &) const = default;

  template <operation_settings T>
  bool
  is () const
  {
    return name == T::name;
  }

  // the settings themselves. valid values of this operation are a contract
  template <operation_settings T> T as () const;
  // empty for another operation
  template <operation_settings T> std::optional<T> find () const;

  template <typename T = float>
  const T &
  get (std::string_view key) const
  {
    return field_of<T> (fields, key);
  }
};

struct field_spec
{
  const char *key, *label;
  field_value initial;
  double min = 0, max = 1, step = 0;
  unsigned digits = 2;
  std::vector<const char *> choices{};
  double display_scale = 1; // min, max and step are in authored units
  const char *tooltip = nullptr;
  double soft_min = min, soft_max = max;
  const char *suffix = nullptr;
  bool hidden = false;
  // the fields of each entry in a list of records. entries hold no lists of
  // records, assets or layers, so all of these are found at the top level
  std::vector<field_spec> record{};
  double reciprocal_step = 0; // in 1/value for a strictly positive range
  bool implicit = false;      // travels with every preset, even a partial one
};

// the sensor as interpreted by this edit, including steps before demosaic
struct sensor_readout
{
  pixel_rect active{};
  std::array<float, 4> black{};
  float white = 0;
  bool operator== (const sensor_readout &) const = default;
};

// the complete input of an operation, even if only a window of it is computed
struct operation_frame
{
  rect_in<space::input> bounds;
  double scale = 1; // samples of this frame for one of the original
  // of the original. a transform outlives them and must not keep the pointer
  const input_facts *facts = nullptr;
  // of the requested image. nested layers are working RGB at full precision
  const render_options *render = nullptr;
  std::optional<pixel_rect> layer_bounds{};
  bool monochrome = false;
  bool raster = false; // a consumer needs this operation's raster plane
  std::optional<pixel_rect> native{}; // before rounding onto the delivery grid
  pixel_point native_offset{};        // sampling offset relative to its origin
  bool uncropped = false;
  const typed_settings *view = nullptr; // requested of this operation
  bool monitor_codes = false; // the input is already a diagnostic picture
  bool before_scan
      = false; // a rounding difference can change all later samples
  // a preview may keep the maps after evaluation. admit their variable
  // storage during geometry(), never capture this pointer in a transform
  const std::function<void (std::size_t)> *retain_geometry = nullptr;
};

// what the samples between two operations are. a stack starts with what the
// original holds and ends with rgb
enum class picture
{
  codes,  // of the sensor, over its whole area
  mosaic, // the active area. 0 is black and 1 the end of the sensor's range
  rgb
};

constexpr picture
picture_of (input_kind input)
{
  return input == input_kind::rgb ? picture::rgb : picture::codes;
}

// where each color of the sensor clips in the samples of an operation
using sensor_levels = std::array<float, 4>;

// memory for the kernels of an operation besides its input and output
struct operation_memory
{
  std::size_t bytes_per_pixel = 0, fixed_bytes = 0;
  std::size_t managed_bytes_per_pixel
      = 0; // reserved by device_chain on allocation

  std::size_t bytes (std::size_t pixels) const;
};

struct analysis_memory
{
  operation_memory scratch;
  std::size_t retained_bytes;
};

using input_area = rect_in<space::input>;
using output_area = rect_in<space::output>;
using frame_change = transform<space::input, space::output>;

enum class control_space
{
  input,
  original
};

enum class control_units
{
  axes,
  long_side
};

// the native path before the operation, independent of the canvas and zoom
struct control_projection
{
  input_area original;
  frame_change input;

  pixel_point convert (pixel_point point, control_space to,
                       control_units units) const;
  // a fold can give several input points the same original position.
  // keep the input record if projecting it back chooses another branch
  bool round_trips (pixel_point local, pixel_point stored,
                    control_units units) const;
};

// the needs of an operation whose samples depend on a neighborhood
inline input_area
around (output_area window, std::int64_t reach, const operation_frame &frame)
{
  return grown (next (window), reach, frame.bounds);
}

// settings with their real type, which only their operation knows
class typed_settings
{
  template <class T> static constexpr char identity = 0;
  std::shared_ptr<const void> data;
  const char *type;

public:
  template <class T>
    requires (!std::same_as<std::remove_cvref_t<T>, typed_settings>)
  explicit typed_settings (T &&settings)
      : data (std::make_shared<const std::remove_cvref_t<T>> (
            std::forward<T> (settings))),
        type (&identity<std::remove_cvref_t<T>>)
  {
  }

  template <class T>
  bool
  is () const
  {
    return type == &identity<T>;
  }

  template <class T>
  const T &
  as () const
  {
    pre (is<T> ());
    return *static_cast<const T *> (data.get ());
  }
};

// settings that are saved as named fields, of an operation or of its view
struct parameter_spec
{
  std::vector<field_spec> fields{};
  // the names, types and ranges of the fields have been checked
  std::function<std::optional<typed_settings> (const operation_fields &)>
      read{};
  std::function<operation_fields (const typed_settings &)> write{};

  // empty if any rule is broken
  std::optional<typed_settings> parse (const operation_fields &saved) const;
};

struct revision_resources;
struct preset_blend;
struct preset_camera
{
  const char *maker, *model;
  double iso_min = 0, iso_max = std::numeric_limits<float>::max ();
};

struct preset_options
{
  preset_blend (*blend) () = nullptr;
  std::optional<preset_camera> camera{};
  bool enabled = true;
  bool (*available) (const operation_values &, const revision_resources &)
      = nullptr;
};

enum class pixel_workflow
{
  sigmoid,
  filmic,
  agx,
  spektrafilm,
  display,
  none
};

struct preset_context
{
  std::string_view maker, model, alternate_maker, alternate_model;
  bool secondary = false, per_camera = false;
  float exposure_bias = 0;
  input_kind kind = input_kind::rgb;
  bool scene = false;
  float baseline = 0;
};

struct operation_preset
{
  const char *label;
  operation_fields fields; // complete
  std::vector<std::string> keys{}; // which fields to apply
  preset_options options{};
};

// takes the fields of one saved version to the next, preserving the result.
// a missing or differently typed field may throw from at() or std::get, which
// rejects the edit. a step never changes once an edit was saved with it
using operation_upgrade = void (*) (operation_fields &);
void rename_field (operation_fields &fields, const std::string &from,
                   std::string to);

enum class reading_domain
{
  none,
  summary, // resolved settings, analysis or frame, independent of the tile
  complete_input,
  focused_input
};

// tiled pictures and coverage masks use the operation's declared support
// and output grid. other diagnostic pictures may measure the whole frame
enum class view_result
{
  whole_picture,
  tiled_picture,
  mask
};

template <class T> struct initial_settings
{
  T params;
  bool enabled = true;
};

enum class instance_policy
{
  multiple,
  single,
  saved_multiple // older edits and styles can contain several
};

// what the program knows about an operation. authors write an
// operation_definition instead
struct operation_spec : parameter_spec
{
  const char *name = nullptr, *label = nullptr, *aliases = nullptr;
  instance_policy instances = instance_policy::multiple;
  void (*couple) (operation_values &, const operation_fields &) = nullptr;
  std::optional<layer_filter> (*filter_layer) (const operation_values &)
      = nullptr;
  bool input_transfer = false; // a manual transfer before the camera profile
  bool unsafe_copy = false;
  bool preserve_on_overwrite = false;
  bool scene_default = false;
  bool scene_workflow_preset = false;
  bool sensor_denoise = false;
  std::optional<pixel_workflow> workflow{};
  std::function<operation_fields (const preset_context &)> preferred{};
  color_model model = color_model::none;
  // an operation that gives another picture than it reads is never disabled
  // or blended. a blend on the mosaic requires explicit support
  picture reads = picture::rgb, gives = picture::rgb;
  bool accepts_rgb = false;
  bool sensor_blend = false;
  bool writes_raster = false;
  struct pictures
  {
    picture reads, gives;
    color_model model;
  };

  // the source decides, so a mosaic operation stays before demosaic even
  // when it also works on photographs that start in rgb
  pictures
  formats (input_kind source) const
  {
    if (source == input_kind::linear_raw && reads == picture::codes)
      return { picture::codes, picture::rgb, color_model::rgb };
    if (accepts_rgb
        && (source == input_kind::rgb || source == input_kind::linear_raw))
      return { picture::rgb, picture::rgb, color_model::rgb };
    return { reads, gives, model };
  }

  // the place in a new edit, from low to high. the numbers are those of
  // v50_order in 568e41788a:src/common/iop_order.c:306
  double order = 0;
  // the settings of a new edit of this original, if it has the operation
  std::function<std::optional<initial_settings<typed_settings>> (
      const input_facts &)>
      initial{};
  // the fact that the settings follow and such an original lacks, or null. an
  // edit with such settings is invalid
  std::function<const char *(const typed_settings &, const input_traits &)>
      lacks{};
  // settings for the destination's mosaic-to-RGB step. Only presets and
  // copied history adapt. Direct changes still have to fit the original
  std::function<operation_values (const operation_values &,
                                  std::optional<input_kind>, input_kind)>
      adapt_mosaic{};
  // whether the settings do what an edit should do once, such as adapting the
  // light of the scene. those of a style then take the place of those of the
  // photograph. an edit can still hold several
  std::function<bool (const typed_settings &)> unique{};
  std::function<sensor_readout (const typed_settings &, const input_facts &)>
      readout{};
  std::function<bool (const typed_settings &)> monochrome{};
  // how the operation changes where the sensor clips
  std::function<sensor_levels (const typed_settings &, const operation_frame &,
                               const sensor_levels &)>
      saturation{};
  // whether it reads operation_context::histogram
  std::function<bool (const typed_settings &)> histogram{};
  // the input samples that decide a window of the output, both in their
  // complete frames. too many are correct, too few are not. without it, each
  // sample needs only itself. an operation that depends on everything returns
  // the frame
  std::function<input_area (const typed_settings &, const operation_frame &,
                            output_area window)>
      needs{};
  std::function<operation_memory (const typed_settings &,
                                  const operation_frame &)>
      memory{};
  // whole-input reduction before a finite-support RGB application
  std::function<std::optional<analysis_memory> (const typed_settings &,
                                                const operation_frame &)>
      analysis{};
  // the kernel computes operation_context::window and runs on coverage
  // and detail planes too, so that they follow the photograph
  std::function<frame_change (const typed_settings &, const operation_frame &)>
      geometry{};
  // a warp that guarantees the same RGB frame and includes every output
  // window in its input support can blend against the undistorted picture
  bool blend_geometry = false;
  bool fixed_bounds = false;
  // a structural edit has no input dimensions until bound to a photograph
  std::function<const char *(const typed_settings &, const operation_frame &)>
      frame_error{};
  // bind authored points to this input once, before computing support or tiles
  std::function<typed_settings (const typed_settings &,
                                const control_projection &)>
      project{};
  reading_domain reading = reading_domain::none;
  bool uses_target = false;
  // a final sequence of these operations runs on the delivery RGB grid
  bool output_effect = false;
  bool uses_variables = false;
  std::vector<operation_preset> presets{};
  std::vector<operation_upgrade>
      upgrades{}; // from version 1 to 2, 2 to 3 and so on
  // a diagnostic replaces the result. its settings never belong to an edit
  std::optional<parameter_spec> view{};
  view_result view_kind = view_result::whole_picture;
  // whether this purpose needs its own rendered pixels
  std::function<bool (const typed_settings &, render_purpose)>
      purpose_variant{};

  std::uint32_t
  version () const
  {
    return 1 + upgrades.size ();
  }

  bool
  can_add_another () const
  {
    return instances == instance_policy::multiple;
  }

  bool
  can_store_multiple () const
  {
    return instances != instance_policy::single;
  }

  bool
  preserves_frame () const
  {
    return !geometry || blend_geometry;
  }

  // a change of the frame that a view can leave out
  bool
  reframes () const
  {
    return geometry && reads == gives;
  }
};

// an operation with its settings, parsed once
struct bound_operation
{
  const operation_spec *spec;
  typed_settings settings;

  input_area needs (const operation_frame &frame, output_area window) const;
  operation_memory memory (const operation_frame &frame) const;
  // all memory of a call that reads the given number of samples
  std::size_t scratch (std::size_t pixels, const operation_frame &frame) const;
  frame_change geometry (const operation_frame &frame) const;
  const char *lacks (const input_traits &original) const;
  bool unique () const;
  sensor_levels saturation (const operation_frame &frame,
                            const sensor_levels &input) const;
  bool histogram () const;
};

// the generated list of src/ops, linked by the program. a test can define its
// own
std::span<const operation_spec *const> operations ();
// null for an unknown name
const operation_spec *find_operation (std::string_view name);
// of an operation that is known to exist
const operation_spec &operation (std::string_view name);
operation_fields defaults (std::span<const field_spec> fields);
operation_values defaults (std::string_view name);
operation_values preset (std::string_view name,
                         const operation_preset &choice);
bool valid_fields (const operation_fields &values,
                   std::span<const field_spec> fields);
bool valid_operation (const operation_values &values);
// bring saved values to the current version. they still need validation
void upgrade_operation (operation_values &values, std::uint32_t version);
// empty if the operation is unknown, or a setting is missing, has another type
// or is out of range
std::optional<bound_operation> bind_operation (const operation_values &values);

template <operation_settings T>
operation_values::operation_values (const T &settings)
    : name (T::name),
      fields (operation (T::name).write (typed_settings (settings)))
{
}

template <operation_settings T>
T
operation_values::as () const
{
  pre (name == T::name);
  const auto parsed = operation (name).parse (fields);
  pre (parsed.has_value ());
  return parsed->as<T> ();
}

template <operation_settings T>
std::optional<T>
operation_values::find () const
{
  return is<T> () ? std::optional{ as<T> () } : std::nullopt;
}

// the picture that the settings refer to, or null. it points into them
const layer_source *layer_of (const operation_values &values);
layer_source *layer_of (operation_values &values);
}
