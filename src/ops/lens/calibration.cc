/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ops/lens/calibration.h"
#include <algorithm>
#include <lensfun.h>
#include <mutex>
#include <set>

namespace dt::ops
{
namespace
{
// queries write match scores into the database, even on const objects
struct catalog
{
  lfDatabase profiles;
  mutable std::mutex queries;
  catalog () { profiles.Load (); }
};

const catalog &
_database ()
{
  static const catalog profiles;
  return profiles;
}

const lfCamera *
_discover (const std::string &model, const std::string &make = {})
{
  if (model.empty () && make.empty ())
    return nullptr;
  const std::unique_ptr<const lfCamera *, decltype (&lf_free)> list (
      _database ().profiles.FindCamerasExt (
          make.empty () ? nullptr : make.c_str (), model.c_str ()),
      lf_free);
  return list ? *list : nullptr;
}

auto
_lenses (const lfCamera *camera, const std::string &model, int flags = 0)
{
  return std::unique_ptr<const lfLens *, decltype (&lf_free)> (
      _database ().profiles.FindLenses (
          camera, nullptr, model.empty () ? nullptr : model.c_str (), flags),
      lf_free);
}

lens_camera
_id (const lfCamera &c)
{
  return { c.Maker, c.Model, c.Variant ? c.Variant : "" };
}

// only EXIF and search text are approximate. a persisted choice names one
// model, even when the database gains another one with a similar name
const lfCamera *
_camera (const lens_camera &camera)
{
  if (camera.model.empty ())
    return nullptr;
  for (auto i = _database ().profiles.GetCameras (); i && *i; ++i)
    if (camera.model == (*i)->Model && camera == _id (**i))
      return *i;
  return nullptr;
}

const lfLens *
_lens (const lfCamera *camera, const lens_settings &p)
{
  const auto list = _lenses (camera, p.lens);
  for (auto i = list.get (); i && *i; ++i)
    if (p.lens == (*i)->Model && p.lens_maker == (*i)->Maker)
      return *i;
  return nullptr;
}

lens_target
_target (const lfLens &lens)
{
  return lens_target (std::max (0, int (lens.Type) - int (LF_RECTILINEAR)));
}

int
_flags (int requested)
{
  return LF_MODIFY_GEOMETRY | LF_MODIFY_SCALE
         | (requested & 1 ? LF_MODIFY_TCA : 0)
         | (requested & 2 ? LF_MODIFY_VIGNETTING : 0)
         | (requested & 4 ? LF_MODIFY_DISTORTION : 0);
}

grid_map
_sensor (const operation_frame &f)
{
  pixel_rect sensor{ 0, 0, f.bounds.width, f.bounds.height };
  if (f.facts->exif_orientation >= 5)
    std::swap (sensor.width, sensor.height);
  return { sensor,
           f.facts->exif_orientation,
           { 1, -double (f.bounds.x), -double (f.bounds.y) } };
}

int
_initialize (lfModifier &mod, const lfLens &lens, const lens_settings &p,
             bool reverse)
{
  return mod.Initialize (
      &lens, LF_PF_F32, p.focal, p.aperture, p.distance, p.scale,
      lfLensType (int (p.target_geom) + int (LF_RECTILINEAR)),
      _flags (p.modify_flags), (p.inverse == lens_mode::distort) != reverse);
}
}

std::vector<camera_match>
lens_cameras (const std::string &model)
{
  const std::lock_guard lock (_database ().queries);
  const std::unique_ptr<const lfCamera *, decltype (&lf_free)> list (
      model.empty ()
          ? nullptr
          : _database ().profiles.FindCamerasExt (nullptr, model.c_str ()),
      lf_free);
  const auto *cameras
      = model.empty () ? _database ().profiles.GetCameras () : list.get ();
  std::vector<camera_match> result;
  for (auto i = cameras; i && *i; ++i)
    {
      const auto &cam = **i;
      std::string label = lf_mlstr_get (cam.Model);
      if (cam.Variant)
        label += " (" + std::string (lf_mlstr_get (cam.Variant)) + ")";
      result.push_back ({ _id (cam), lf_mlstr_get (cam.Maker),
                          std::move (label), cam.Mount, cam.CropFactor });
    }
  return result;
}

std::vector<lens_match>
lens_models (const lens_camera &camera, const std::string &model)
{
  const std::lock_guard lock (_database ().queries);
  const auto *body = _camera (camera);
  const auto list = _lenses (body, model, LF_SEARCH_SORT_AND_UNIQUIFY);
  // Lensfun 0.3.4 returns no results for a query without constraints
  const bool all = !body && model.empty ();
  const auto *models = all ? _database ().profiles.GetLenses () : list.get ();
  std::set<std::pair<std::string_view, std::string_view>> seen;
  std::vector<lens_match> result;
  for (auto i = models; i && *i; ++i)
    {
      const auto &l = **i;
      if (all && !seen.emplace (l.Maker, l.Model).second)
        continue;
      result.push_back ({ camera, l.Maker, l.Model, lf_mlstr_get (l.Model),
                          l.MinFocal, l.MaxFocal, l.MinAperture, l.MaxAperture,
                          _target (l) });
    }
  return result;
}

bool
select_lens (lens_settings &p, const lens_match &match, pixel_rect bounds)
{
  if (p.camera != match.camera)
    return false;
  p.lens = match.model;
  p.lens_maker = match.maker;
  if (match.min_focal >= match.max_focal)
    p.focal = match.min_focal;
  p.scale = lens_autoscale (p, bounds);
  return true;
}

float
lens_autoscale (const lens_settings &p, pixel_rect bounds)
{
  if (p.lens.empty () || bounds.width < 2 || bounds.height < 2)
    return 1;
  const std::lock_guard lock (_database ().queries);
  const auto *cam = _camera (p.camera);
  if (!cam)
    return 1;
  const auto *lens = _lens (cam, p);
  if (!lens)
    return 1;
  lfModifier mod (lens, cam->CropFactor, bounds.width, bounds.height);
  auto unit = p;
  unit.scale = 1;
  _initialize (mod, *lens, unit, false);
  const auto scale = mod.GetAutoScale (p.inverse == lens_mode::distort);
  return std::isfinite (scale) ? std::clamp (scale, .1f, 2.f) : 1;
}

lens_settings
resolve_lens (lens_settings p, const input_facts &facts, pixel_rect bounds)
{
  if (p.method == lens_method::automatic || p.method == lens_method::metadata)
    p.method = std::holds_alternative<std::monostate> (facts.correction)
                   ? lens_method::lensfun
                   : lens_method::metadata;
  if (facts.kind () == input_kind::monochrome)
    p.modify_flags &= ~1;
  if (!p.focal)
    p.focal = std::min (facts.focal_length, 100000.f);
  if (!p.aperture)
    p.aperture = std::min (facts.aperture, 1000.f);
  if (!p.distance)
    p.distance
        = facts.focus_distance ? std::min (facts.focus_distance, 1e10f) : 1000;
  if (p.method != lens_method::lensfun || !p.camera.model.empty ()
      || !p.lens.empty ())
    return p;
  p.camera = { facts.make, facts.model };
  p.lens = facts.lens.substr (
      0, std::min (facts.lens.find (" or "), facts.lens.find (" (")));
  if (p.camera.model.empty () && facts.make.empty ())
    return p;
  {
    const std::lock_guard lock (_database ().queries);
    const auto *cam = _discover (p.camera.model, facts.make);
    if (!cam)
      cam = _discover (p.camera.model);
    if (!cam)
      return p;
    p.camera = _id (*cam);
    const bool fixed = cam->Mount[0] >= 'a' && cam->Mount[0] <= 'z';
    if (!fixed && p.lens.empty ())
      return p;
    auto list = _lenses (cam, p.lens);
    if (!list && fixed)
      {
        p.lens.clear ();
        list = _lenses (cam, {});
      }
    if (!list)
      return p;
    auto best = *list;
    if (fixed && p.lens.empty ())
      for (auto i = list.get (); *i; ++i)
        if (std::string_view ((*i)->Model).size ()
            < std::string_view (best->Model).size ())
          best = *i;
    p.lens = best->Model;
    p.lens_maker = best->Maker;
    if (p.target_geom == lens_target::rectilinear)
      p.target_geom = _target (*best);
    if (best->MinFocal >= best->MaxFocal)
      p.focal = best->MinFocal;
  }
  if (p.scale == 1)
    p.scale = lens_autoscale (p, bounds);
  return p;
}

struct lens_calibration::modifier
{
  lfLens lens;
  lfModifier reverse, forward;
  int flags;

  modifier (const lfLens &source, float crop, pixel_rect bounds,
            const lens_settings &p)
      : lens (source), reverse (&lens, crop, bounds.width, bounds.height),
        forward (&lens, crop, bounds.width, bounds.height)
  {
    if (p.tca_override)
      {
        lfLensCalibTCA tca{};
        tca.Model = LF_TCA_MODEL_LINEAR;
        tca.Terms[0] = p.tca_r;
        tca.Terms[1] = p.tca_b;
        while (lens.CalibTCA && lens.CalibTCA[0])
          lens.RemoveCalibTCA (0);
        lens.AddCalibTCA (&tca);
      }
    flags = _initialize (reverse, lens, p, false);
    _initialize (forward, lens, p, true);
  }
};

lens_calibration::lens_calibration (const lens_settings &p,
                                    const operation_frame &f)
    : settings (resolve_lens (p, *f.facts, f.facts->active)),
      sensor (_sensor (f)),
      // a reduced grid samples the full-resolution field at the center
      // of each block, as in vignette/process.cc
      center (sensor.forward ({ (sensor.area.width + f.scale - 1) * .5,
                                (sensor.area.height + f.scale - 1) * .5 })),
      inv_radius (
          2
          / std::hypot (float (sensor.area.width), float (sensor.area.height)))
{
  const auto retain = [&] (std::size_t extra)
    {
      // both directions share one copy, including any calibration tables
      if (warp && f.retain_geometry)
        (*f.retain_geometry) (
            sizeof (lens_calibration) + extra + settings.camera.maker.size ()
            + settings.camera.model.size () + settings.camera.variant.size ()
            + settings.lens.size () + settings.lens_maker.size () + 5);
    };
  if (settings.method == lens_method::metadata && settings.modify_flags)
    {
      embedded = embedded_profile (settings, f.facts->correction, sensor.area,
                                   center, inv_radius);
      applied = embedded->applied;
      // DNG can couple all three planes to a single warp coefficient
      warp = settings.scale_md != 1
             || std::ranges::any_of (embedded->factors,
                                     [] (float v) { return v != 1; });
      retain (sizeof (float)
              * (embedded->radii.size () + embedded->factors.size ()
                 + embedded->vig_radii.size () + embedded->vignette.size ()));
    }
  if (settings.method != lens_method::lensfun || settings.lens.empty ()
      || sensor.area.width < 2 || sensor.area.height < 2)
    return;
  {
    const std::lock_guard lock (_database ().queries);
    const auto *cam = _camera (settings.camera);
    if (!cam || !(cam->CropFactor > 0))
      return;
    const auto *lens = _lens (cam, settings);
    if (!lens)
      return;
    profile = std::make_shared<modifier> (*lens, cam->CropFactor, sensor.area,
                                          settings);
  }
  const auto flags = profile->flags;
  applied = (flags & LF_MODIFY_TCA ? 1 : 0)
            | (flags & LF_MODIFY_VIGNETTING ? 2 : 0)
            | (flags & LF_MODIFY_DISTORTION ? 4 : 0);
  warp = flags
         & (LF_MODIFY_TCA | LF_MODIFY_DISTORTION | LF_MODIFY_GEOMETRY
            | LF_MODIFY_SCALE);
  retain (sizeof (modifier));
}

std::array<float, 6>
lens_calibration::coordinates (pixel_point q) const
{
  const auto u = sensor.reverse (q);
  alignas (16) std::array<float, 6> coords;
  profile->reverse.ApplySubpixelGeometryDistortion (u.x, u.y, 1, 1,
                                                    coords.data ());
  for (int i = 0; i < 6; i += 2)
    {
      const auto z = sensor.forward ({ coords[i], coords[i + 1] });
      coords[i] = z.x;
      coords[i + 1] = z.y;
    }
  return coords;
}

std::array<float, 4>
lens_calibration::gain (pixel_point q) const
{
  const auto u = sensor.reverse (q);
  alignas (16) std::array<float, 4> result{ 1, 1, 1, 1 };
  profile->reverse.ApplyColorModification (result.data (), u.x, u.y, 1, 1,
                                           LF_CR_4 (RED, GREEN, BLUE, UNKNOWN),
                                           sizeof (result));
  return result;
}

frame_change
lens_calibration::geometry (input_area bounds) const
{
  if (!warp)
    return unchanged (bounds);
  auto remap = [owner = std::make_shared<const lens_calibration> (*this)] (
                   pixel_point q, bool invert) -> pixel_point
    {
      const auto &cal = *owner;
      if (cal.embedded)
        {
          const auto &curve = *cal.embedded;
          if (!invert)
            return curve.map (q, 1);
          const double dx = q.x - curve.center.x, dy = q.y - curve.center.y;
          // inside a spline segment the radius multiplier is linear, so
          // the smallest knot value bounds every inverse radius
          const auto n = curve.radii.size ();
          const auto green = std::span (curve.factors).subspan (n, n);
          double lo = 0, hi = curve.scale / std::ranges::min (green);
          for (int i = 0; i < 44; ++i)
            {
              const auto mid = (lo + hi) / 2;
              const auto test = curve.map (
                  { curve.center.x + mid * dx, curve.center.y + mid * dy }, 1);
              if ((test.x - q.x) * dx + (test.y - q.y) * dy < 0)
                lo = mid;
              else
                hi = mid;
            }
          return { curve.center.x + lo * dx, curve.center.y + lo * dy };
        }
      if (invert)
        {
          const auto u = cal.sensor.reverse (q);
          alignas (16) std::array<float, 6> coords;
          if (!cal.profile->forward.ApplySubpixelGeometryDistortion (
                  u.x, u.y, 1, 1, coords.data ()))
            return q;
          return cal.sensor.forward ({ coords[2], coords[3] });
        }
      const auto v = cal.coordinates (q);
      return { v[2], v[3] };
    };
  return { tag<space::output> (bounds), [remap] (point_in<space::input> p)
             { return tag<space::output> (remap (p, true)); },
           [remap] (point_in<space::output> q)
             { return tag<space::input> (remap (q, false)); } };
}

input_area
lens_calibration::needs (input_area bounds, output_area window) const
{
  auto result = next (window);
  if (!warp || result == bounds)
    return result;
  // a change of projection can fold across the viewing horizon
  if (profile && (profile->flags & LF_MODIFY_GEOMETRY))
    return bounds;
  frame_change change{};
  for (int c = 0; c < 3; ++c)
    {
      change.reverse
          = [&] (point_in<space::output> q) -> point_in<space::input>
        {
          if (embedded)
            return tag<space::input> (embedded->map (q, c));
          const auto v = coordinates (q);
          return { v[2 * c], v[2 * c + 1] };
        };
      result = hull (result, source_area (change, bounds, window, 4));
    }
  return result;
}
}
