/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "codecs/camera_facts.h"
#include "codecs/lens_correction.h"
#include "core/decoded_image.h"

#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <exiv2/exiv2.hpp>
#include <glib.h>
#include <initializer_list>
#include <locale.h>

namespace dt
{
void
apply_camera_identity (metadata_fields &fields, const input_facts &facts)
{
  // camera rules can match either complete pair, even when the decoder uses a
  // canonical name
  if ((!facts.make.empty () && fields.contains ("make")
       && fields.at ("make") != facts.make)
      || (!facts.model.empty () && fields.contains ("model")
          && fields.at ("model") != facts.model))
    for (const auto *key : { "make", "model" })
      if (const auto i = fields.find (key); i != fields.end ())
        fields[std::string ("exif_") + key] = i->second;
  if (!facts.make.empty ())
    fields["make"] = facts.make;
  if (!facts.model.empty ())
    fields["model"] = facts.model;
}

std::span<const camera_field>
camera_fields ()
{
  static constexpr camera_field fields[]{ { "make", false },
                                          { "model", false },
                                          { "exif_make", false },
                                          { "exif_model", false },
                                          { "lens", false },
                                          { "exposure", true },
                                          { "exposure_bias", true },
                                          { "baseline_exposure", true, false },
                                          { "aperture", true },
                                          { "iso", true },
                                          { "focal_length", true },
                                          { "crop_factor", true },
                                          { "focus_distance", true },
                                          { "flash", false },
                                          { "flash_fired", true, false },
                                          { "white_balance", false },
                                          { "exposure_program", false },
                                          { "metering_mode", false },
                                          { "capture_time", false },
                                          { "gps", false },
                                          { "kind", false },
                                          { "monochrome", true },
                                          { "neural_restore", false, false },
                                          { "width", true },
                                          { "height", true },
                                          { "full_width", true },
                                          { "full_height", true },
                                          { "exif_orientation", true, false },
                                          { "exif_crop", true, false },
                                          { "active_x", true, false },
                                          { "active_y", true, false },
                                          { "active_width", true, false },
                                          { "active_height", true, false },
                                          { "fuji_rotation_pos", true, false },
                                          { "artist", false },
                                          { "description", false },
                                          { "copyright", false } };
  return fields;
}

std::optional<double>
fact_number (std::string_view text)
{
  double value;
  const auto end = text.data () + text.size ();
  const auto result = std::from_chars (text.data (), end, value);
  if (result.ec != std::errc{} || result.ptr != end || !std::isfinite (value))
    return {};
  return value;
}

static std::string
_text (auto value)
{
  char buffer[512]; // the largest double has 309 digits
  return { buffer, std::to_chars (buffer, buffer + sizeof (buffer), value,
                                  std::chars_format::fixed)
                       .ptr };
}

std::string
fact_text (float value)
{
  return _text (value);
}
std::string
fact_text (double value)
{
  return _text (value);
}

static bool
_like (std::string_view pattern, std::string_view text)
{
  const auto star = pattern.find ('*');
  const auto same = [] (std::string_view a, std::string_view b)
    {
      return std::ranges::equal (a, b, {}, g_ascii_tolower, g_ascii_tolower);
    };
  if (star == pattern.npos)
    return same (pattern, text);
  if (text.size () < star
      || !same (pattern.substr (0, star), text.substr (0, star)))
    return false;
  pattern.remove_prefix (star + 1);
  for (auto i = star; i <= text.size (); ++i)
    if (_like (pattern, text.substr (i)))
      return true;
  return false;
}

bool
matches (std::span<const fact_condition> rule, const metadata_fields &facts)
{
  const auto holds = [&] (const fact_condition &condition)
    {
      const auto fact = facts.find (condition.key);
      if (fact == facts.end ())
        return false;
      if (condition.pattern)
        return _like (*condition.pattern, fact->second);
      const auto value = fact_number (fact->second);
      return value && (!condition.low || *value >= *condition.low)
             && (!condition.high || *value <= *condition.high);
    };
  return std::ranges::all_of (
      rule,
      [&] (const fact_condition &required)
        {
          return std::ranges::any_of (
              rule, [&] (const fact_condition &other)
                { return other.key == required.key && holds (other); });
        });
}

namespace
{
// Exiv2 translates tag values and parses numbers in the locale of the thread
struct neutral_locale
{
  const locale_t own = newlocale (LC_ALL_MASK, "C.UTF-8", nullptr),
                 previous = uselocale (own);
  ~neutral_locale ()
  {
    uselocale (previous);
    freelocale (own);
  }
};

struct reader
{
  const Exiv2::ExifData &tags;
  metadata_fields fields{};
  using tag = const Exiv2::Exifdatum *;
  using easy_access
      = Exiv2::ExifData::const_iterator (*) (const Exiv2::ExifData &);

  tag
  find (std::initializer_list<const char *> names) const
  {
    for (const auto *name : names)
      if (const auto it = tags.findKey (Exiv2::ExifKey (name));
          it != tags.end () && it->size ())
        return &*it;
    return nullptr;
  }

  tag
  find (easy_access search) const
  {
    const auto it = search (tags);
    return it != tags.end () && it->size () ? &*it : nullptr;
  }

  std::optional<crop_box>
  user_crop () const
  {
    const auto t = find ({ "Exif.SubImage1.0xc7b5", "Exif.Image.0xc7b5" });
    if (!t || t->count () != 4 || t->typeId () != Exiv2::unsignedRational)
      return {};
    std::array<float, 4> edges;
    for (std::size_t i = 0; i < edges.size (); ++i)
      {
        edges[i] = t->toFloat (i);
        if (!t->value ().ok () || edges[i] > 1)
          return {};
      }
    const auto [top, left, bottom, right] = edges;
    // 568e41788a common/exif.cc:946-951 excludes the full frame and slivers
    const crop_box box{ left, top, right, bottom };
    if (box == crop_box{ 0, 0, 1, 1 } || bottom - top <= .05f
        || right - left <= .05f)
      return {};
    return box;
  }

  std::optional<proportion>
  camera_aspect () const
  {
    // the camera's pixel dimensions usually omit part of the active area.
    // only the ratio transfers (568e41788a common/exif.cc:960-1026)
    if (const auto t = find ({ "Exif.Canon.0x009a" });
        t && t->count () == 5
        && (t->typeId () == Exiv2::unsignedLong
            || t->typeId () == Exiv2::unsignedShort)
        && (t->toInt64 (3) > 0 || t->toInt64 (4) > 0))
      switch (t->toInt64 ())
        {
        case 1:
          return proportion{ 1, 1 };
        case 2:
          return proportion{ 4, 3 };
        case 7:
          return proportion{ 16, 9 };
        case 12:
          return proportion{ 185, 100 };
        }
    if (const auto t = find ({ "Exif.OlympusIp.0x1112" });
        t && t->count () == 2 && t->typeId () == Exiv2::unsignedByte
        && t->toInt64 (1) == 1)
      switch (t->toInt64 ())
        {
        case 2:
          return proportion{ 3, 2 };
        case 3:
          return proportion{ 16, 9 };
        case 4:
          return proportion{ 1, 1 };
        }
    return {};
  }

  // estimated stops withheld by the camera (568e41788a common/exif.cc:1948)
  float
  highlight_bias () const
  {
    float bias = 0;
    if (const auto canon = find ({ "Exif.Canon.LightingOpt",
                                   "Exif.CanonLiOp.AutoLightingOptimizer" }))
      {
        const auto index = canon->groupName () == "Canon" ? 2u : 0u;
        if (canon->count () > index)
          {
            constexpr std::array levels{ .5f, .33f, .66f };
            const auto state = canon->toUint32 (index);
            if (state < levels.size ())
              bias = levels[state];
          }
      }
    if (auto priority = find ({ "Exif.CanonLiOp.HighlightTonePriority" }))
      return bias + (priority->toInt64 () > 0 ? 1.f : 0.f);
    if (auto range = find ({ "Exif.Fujifilm.DevelopmentDynamicRange",
                             "Exif.Fujifilm.AutoDynamicRange" }))
      return range->toInt64 () == 400   ? 2.f
             : range->toInt64 () == 200 ? 1.f
                                        : 0.f;
    if (auto space = find ({ "Exif.Nikon3.ColorSpace" });
        space && space->toInt64 () == 4)
      return 2.f;
    if (auto lighting = find ({ "Exif.Nikon3.ActiveDLighting" }))
      {
        constexpr std::array levels{ 0.f, 0.f, 0.f,  .33f, 0.f,  .66f,
                                     0.f, 1.f, 1.1f, 1.2f, 1.3f, 1.33f };
        const auto state = lighting->toUint32 ();
        return state < levels.size () ? levels[state] : 0.f;
      }
    if (auto gradation
        = find ({ "Exif.OlympusCs.Gradation", "Exif.OlympusRd2.Gradation" }))
      {
        if (gradation->count () >= 4 && gradation->toInt64 (3) == 1)
          return .33f;
        if (gradation->count () >= 3 && gradation->toInt64 (0) == -1
            && gradation->toInt64 (1) == -1 && gradation->toInt64 (2) == 1)
          return .66f;
      }
    if (auto expansion = find ({ "Exif.Pentax.DynamicRangeExpansion" }))
      {
        const auto data = expansion->dataArea ();
        if (data.size () && data.read_uint8 (0) == 1)
          return 1.f;
      }
    return bias;
  }

  std::string
  text (tag value) const
  {
    if (!value)
      return {};
    auto text = value->print (&tags);
    text.erase (std::min (text.find ('\0'), text.size ()));
    if (!g_utf8_validate (text.data (), text.size (), nullptr))
      {
        g_autofree char *converted
            = g_convert (text.data (), text.size (), "UTF-8", "LATIN1",
                         nullptr, nullptr, nullptr);
        text = converted ? converted : "";
      }
    const auto first = text.find_first_not_of (" \t\r\n");
    if (first == text.npos)
      return {};
    return text.substr (first, text.find_last_not_of (" \t\r\n") - first + 1);
  }

  void
  put (const char *key, std::string value)
  {
    if (!value.empty ())
      fields.insert_or_assign (key, std::move (value));
  }

  void
  put (const char *key, float value)
  {
    if (std::isfinite (value) && value > 0)
      put (key, fact_text (value));
  }

  // a code without a name prints as the useless "(n)"
  void
  put_mode (const char *key, tag value)
  {
    if (auto name = text (value);
        value && name != "(" + std::to_string (value->toInt64 ()) + ")")
      put (key, std::move (name));
  }

  float
  exposure () const
  {
    if (auto t = find (Exiv2::exposureTime))
      return t->toFloat ();
    auto t = find (
        { "Exif.Photo.ShutterSpeedValue", "Exif.Image.ShutterSpeedValue" });
    return t ? std::exp2 (-t->toFloat ()) : 0;
  }

  float
  aperture () const
  {
    if (auto t = find (Exiv2::fNumber))
      return t->toFloat ();
    auto t = find ({ "Exif.Photo.ApertureValue", "Exif.Image.ApertureValue" });
    return t ? std::exp2 (t->toFloat () / 2) : 0;
  }

  float
  printed (tag value) const
  {
    return std::strtof (value->print (&tags).c_str (), nullptr);
  }

  float
  iso (const std::string &make) const
  {
    float value = 0;
    if (auto t = find (Exiv2::isoSpeed))
      // Nikon stores a pair for its Lo and Hi modes
      value = t->key () == "Exif.Photo.ISOSpeedRatings"
                  ? t->toFloat (t->count () > 1 ? 1 : 0)
                  : printed (t);
    if (value != 0 && value != 65535)
      return value;
    // the standard tag has 16 bits
    if (auto t = find ({ "Exif.PentaxDng.ISO", "Exif.Pentax.ISO" }))
      return printed (t);
    if (make == "SONY" || make == "Canon")
      if (auto t = find ({ "Exif.Photo.RecommendedExposureIndex" }))
        return t->toFloat ();
    return value;
  }

  float
  focal_length () const
  {
    const auto t = find (Exiv2::focalLength);
    if (!t)
      return 0;
    if (t->key () != "Exif.Canon.FocalLength" || t->count () != 4)
      return t->toFloat ();
    // a record in units of the lens, not in mm as common/exif.cc:2325 has it
    const auto lens = find ({ "Exif.CanonCs.Lens" });
    const float units = lens && lens->count () > 2 ? lens->toFloat (2) : 1;
    return t->toFloat (1) / (units > 0 ? units : 1);
  }

  float
  crop_factor (const std::string &model, float focal) const
  {
    // cameras whose tags are missing or wrong, see common/exif.cc:93
    static constexpr std::pair<std::string_view, float> known[]{
      { "Canon EOS 5D Mark IV", 1.f },
      { "Canon EOS 6D Mark II", 1.f },
      { "FinePix SL1000", 5.6f },
      { "FinePix E550", 4.65f },
      { "XF10", 1.5f },
      { "FinePix S1", 5.6f },
      { "FinePix HS10 HS11", 5.64f }
    };
    for (const auto &[name, factor] : known)
      if (model == name)
        return factor;

    const double full_frame = std::hypot (36., 24.);
    if (auto t = find ({ "Exif.Photo.FocalLengthIn35mmFilm" });
        t && t->toFloat () > 0 && focal > 0)
      return t->toFloat () / focal;
    if (const auto x = find ({ "Exif.Photo.FocalPlaneXResolution" }),
        y = find ({ "Exif.Photo.FocalPlaneYResolution" });
        x && y)
      {
        const auto unit = find ({ "Exif.Photo.FocalPlaneResolutionUnit" });
        const auto code = unit ? unit->toInt64 () : 1;
        const double mm = code == 2 ? 25.4 : code == 3 ? 10 : 1;
        // the resolution refers to these dimensions. in a DNG the plain image
        // tags can describe the preview, so they come last
        auto width = find ({ "Exif.Photo.PixelXDimension" }),
             height = find ({ "Exif.Photo.PixelYDimension" });
        if (!width || !width->toInt64 ())
          {
            const auto primary = find ({ "Exif.SubImage1.NewSubfileType" });
            if (primary && primary->toInt64 () == 0)
              {
                width = find ({ "Exif.SubImage1.ImageWidth" });
                height = find ({ "Exif.SubImage1.ImageLength" });
              }
          }
        if (!width || !width->toInt64 ())
          {
            width = find ({ "Exif.Image.ImageWidth" });
            height = find ({ "Exif.Image.ImageLength" });
          }
        if (width && height)
          {
            const double w = width->toFloat () / x->toFloat () * mm,
                         h = height->toFloat () / y->toFloat () * mm;
            const float factor = full_frame / std::hypot (w, h);
            // the common sensors have rounded factors
            for (float exact : { 1.f, 2.f })
              if (std::abs (exact - factor) < .1f)
                return exact;
            if (std::isfinite (factor) && factor > 0)
              return factor;
          }
      }
    const auto t = find ({ "Exif.OlympusEq.FocalPlaneDiagonal",
                           "Exif.Olympus.FocalPlaneDiagonal" });
    return t ? full_frame / t->toFloat () : 0;
  }

  float
  focus_distance () const
  {
    const auto nikon
        = [] (float value) { return .01f * std::pow (10.f, value / 40); };
    if (auto lens = find ({ "Exif.NikonLd4.LensID" });
        lens && lens->toInt64 ())
      {
        const auto t = find ({ "Exif.NikonLd4.FocusDistance2" });
        return t ? nikon (t->toFloat () / 256) : 0;
      }
    if (auto t
        = find ({ "Exif.NikonLd2.FocusDistance", "Exif.NikonLd3.FocusDistance",
                  "Exif.NikonLd4.FocusDistance" }))
      return nikon (t->toFloat ());
    // the numerator is in mm, some cameras write a wrong denominator
    if (auto t = find ({ "Exif.OlympusFi.FocusDistance" }))
      return .001f * t->toRational (0).first;
    if (auto upper = find ({ "Exif.CanonFi.FocusDistanceUpper" }))
      {
        const auto known = [] (float v) { return v > 0 && v < 0xffff; };
        const auto lower = find ({ "Exif.CanonFi.FocusDistanceLower" });
        const float far = upper->toFloat (),
                    near = lower ? lower->toFloat () : 0;
        return known (far) ? (known (near) ? (far + near) / 200 : far / 100)
                           : 0;
      }
    if (auto t = find ({ "Exif.CanonSi.SubjectDistance" }))
      return t->toFloat () / 100;
    if (auto t = find (Exiv2::subjectDistance))
      return t->toFloat ();
    // http://u88.n24.queensu.ca/exiftool/forum/index.php/topic,3688.msg29653.html#msg29653
    const auto position = find ({ "Exif.Sony2Fp.FocusPosition2" }),
               focal = find ({ "Exif.Photo.FocalLengthIn35mmFilm" });
    if (position && position->toFloat () != 0 && focal)
      return (std::exp2 (position->toFloat () / 16 - 5) + 1)
             * focal->toFloat () / 1000;
    return 0;
  }

  std::string
  lens () const
  {
    const auto written
        = [&] { return text (find ({ "Exif.Photo.LensModel" })); };
    std::string name;
    const auto canon = find ({ "Exif.CanonCs.LensType" });
    const auto code = canon ? canon->toInt64 () : 0;
    if (code != 0 && code != 61182 && code != 65535)
      name = text (canon); // the last two are RF and unknown lenses
    else if (auto t
             = find ({ "Exif.Canon.LensModel", "Exif.PentaxDng.LensType",
                       "Exif.Panasonic.LensType" }))
      name = text (t);
    else if (auto t = find ({ "Exif.OlympusEq.LensType" }))
      {
        name = text (t);
        // a lens without electronics, or one that Exiv2 does not know
        if (t->toString () == "0 0 0 0 0 0")
          {
            if (auto typed = written (); !typed.empty ())
              name = std::move (typed);
          }
        else if (name.find_first_not_of (" 1234567890") == name.npos)
          if (auto t2
              = find ({ "Exif.OlympusEq.LensModel", "Exif.Photo.LensModel" }))
            name = text (t2);
      }
    else if (auto id = find ({ "Exif.NikonLd4.LensID" });
             id && id->toInt64 () == 0)
      name = text (find ({ "Exif.NikonLd4.LensIDNumber" })); // an F mount lens
    else
      name = text (find (Exiv2::lensName));

    // an unknown lens ends with its number in parentheses
    if (name.ends_with (')'))
      if (const auto open
          = name.find_last_not_of ("0123456789", name.size () - 2);
          open != name.npos && name[open] == '(' && open + 2 < name.size ())
        if (auto model = written (); !model.empty ())
          name = std::move (model);

    if (name == "n/a")
      return {};
    if (name.starts_with ("RF-S"))
      name = "Canon RF-S " + name.substr (4);
    else if (name.starts_with ("RF"))
      name = "Canon RF " + name.substr (2);
    if (name.starts_with ("NIKKOR ") || name.starts_with ("TAMRON ")
        || name.starts_with ("VILTROX"))
      std::transform (name.begin () + 1, name.begin () + 7, name.begin () + 1,
                      g_ascii_tolower);
    if (auto make = find ({ "Exif.Photo.LensMake" });
        make && make->toString () == "SIGMA" && !name.empty ()
        && !_like ("sigma*", name))
      name = "Sigma " + name;
    return name;
  }
};
}

metadata_fields
read_camera (std::span<const std::uint8_t> original, input_facts *facts)
{
  const neutral_locale scope;
  try
    {
      auto file
          = Exiv2::ImageFactory::open (original.data (), original.size ());
      file->readMetadata ();
      reader r{ file->exifData () };
      for (const auto &tag : file->xmpData ())
        if (tag.tagName () == "neural_restore"
            && Exiv2::XmpProperties::ns (tag.groupName ())
                   == "http://darktable.sf.net/"
            && tag.toString () == "raw-denoise")
          r.put ("neural_restore", "raw-denoise");
      r.put ("make", r.text (r.find (
                         { "Exif.Image.Make", "Exif.PanasonicRaw.Make" })));
      r.put ("model", r.text (r.find (
                          { "Exif.Image.Model", "Exif.PanasonicRaw.Model" })));
      r.put ("exposure", r.exposure ());
      if (auto t = r.find ({ "Exif.Photo.ExposureBiasValue",
                             "Exif.Image.ExposureBiasValue" });
          t && std::isfinite (t->toFloat ()))
        r.put ("exposure_bias", fact_text (t->toFloat ()));
      const auto aperture = r.aperture ();
      r.put ("aperture", aperture);
      r.put ("iso", r.iso (r.fields["make"]));
      const auto focal = r.focal_length ();
      r.put ("focal_length", focal);
      const auto crop = r.crop_factor (r.fields["model"], focal);
      const auto distance = r.focus_distance ();
      const auto lens = r.lens ();
      r.put ("crop_factor", crop);
      r.put ("focus_distance", distance);
      r.put ("lens", lens);
      const auto user_crop = r.user_crop ();
      const auto camera_aspect = r.camera_aspect ();
      if (user_crop || camera_aspect)
        r.put ("exif_crop", "1");
      if (facts)
        {
          const auto positive
              = [] (float v) { return std::isfinite (v) && v > 0 ? v : 0.f; };
          facts->aperture = positive (aperture);
          facts->focal_length = positive (focal);
          facts->crop_factor = positive (crop);
          facts->focus_distance = positive (distance);
          facts->lens = lens;
          facts->user_crop = user_crop;
          facts->camera_aspect = camera_aspect;
          if (facts->raw ())
            {
              facts->highlight_bias = r.highlight_bias ();
              if (auto limit = r.find ({ "Exif.Image.LinearResponseLimit" });
                  limit && limit->count () == 1)
                {
                  const auto value = limit->toFloat ();
                  if (value >= 0 && value <= 1)
                    facts->linear_response_limit = value;
                }
            }
          if (auto shading
              = r.find ({ "Exif.Panasonic.0x008a", "Exif.OlympusCs.0x050c" }))
            facts->shading_compensation
                = shading->count () == 1 && shading->toInt64 () == 1;
          read_lens_correction (r.tags, facts->correction);
        }
      r.put_mode ("white_balance", r.find (Exiv2::whiteBalance));
      if (auto flash = r.find ({ "Exif.Photo.Flash" });
          flash && flash->count ())
        {
          r.put ("flash", r.text (flash));
          r.put ("flash_fired", flash->toInt64 () & 1 ? "1" : "0");
        }
      if (auto t = r.find ({ "Exif.Photo.ExposureProgram" });
          t && t->toInt64 ())
        r.put_mode ("exposure_program", t);
      if (auto t = r.find ({ "Exif.Photo.MeteringMode" }); t && t->toInt64 ())
        r.put_mode ("metering_mode", t);
      r.put ("artist", r.text (r.find (
                           { "Exif.Image.Artist", "Exif.Canon.OwnerName" })));
      auto comment = r.text (r.find ({ "Exif.Photo.UserComment" }));
      if (comment.empty () || comment == "binary comment")
        comment = r.text (r.find ({ "Exif.Image.ImageDescription" }));
      r.put ("description", std::move (comment));
      r.put ("copyright", r.text (r.find ({ "Exif.Image.Copyright" })));
      if (auto t = r.find ({ "Exif.Image.SampleFormat" });
          t && t->toInt64 () == 3)
        r.put ("kind", "hdr"); // floating TIFF
      std::erase_if (r.fields,
                     [] (const auto &field) { return field.second.empty (); });
      return std::move (r.fields);
    }
  catch (const Exiv2::Error &)
    {
    } // decoded formats such as PFM need not have an Exiv2 reader
  return {};
}
}
