/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "runtime/hdr_alignment.h"
#include "core/work_queue.h"
#include "dt_hl_hdr_accumulate_cpu.h"
#include "dt_hl_rawprepare_mosaic_cpu.h"
#include "dt_hl_sensor_codes_cpu.h"
#include "runtime/mosaic.h"

#include <algorithm>
#include <cmath>
#include <numbers>

#ifdef DT_HDR_OPENCV
#include "dt_hl_hdr_proxy_cpu.h"
#include "dt_hl_hdr_warp_cpu.h"

#include <HalideBuffer.h>
#include <cstdlib>
#include <format>
#include <fstream>
#include <opencv2/calib3d.hpp>
#include <opencv2/features2d.hpp>
#include <opencv2/imgproc.hpp>
#include <set>
#endif

namespace dt
{
namespace
{
constexpr sample_format sensor{ color_model::none, channel_role::sensor };

void
_check (int status)
{
  if (status)
    throw std::runtime_error ("HDR processing failed");
}

std::pair<float, float>
_exposure (const metadata_fields &camera)
{
  auto value = [&] (const char *key, float fallback)
    {
      auto it = camera.find (key);
      auto v = it == camera.end ()
                   ? 0.f
                   : float (fact_number (it->second).value_or (0));
      return v > 0 ? v : fallback;
    };
  const float radius
      = .5f * value ("focal_length", 8) / value ("aperture", 22);
  const float photons
      = std::numbers::pi_v<float> * radius * radius * value ("exposure", 1);
  const float gain = 100.f / value ("iso", 100);
  if (!(photons > 0 && gain > 0 && std::isfinite (gain * photons)
        && std::isfinite (gain / photons)))
    throw std::invalid_argument ("invalid bracket exposure");
  return { gain / photons, gain * photons };
}

#ifdef DT_HDR_OPENCV
struct features
{
  cv::Mat proxy, descriptors;
  std::vector<cv::KeyPoint> keys;
};

void
_dump (const cv::Mat &img, std::size_t index, const char *name)
{
  auto dir = std::getenv ("DT_HDR_DEBUG_IMAGE_DIR");
  auto folder = dir && *dir ? std::filesystem::path (dir)
                            : std::filesystem::temp_directory_path ()
                                  / "darktable_hdr_align_debug";
  std::filesystem::create_directories (folder);
  const bool mono = img.channels () == 1;
  std::ofstream file (
      folder / std::format ("{:03}-{}.{}", index, name, mono ? "pgm" : "ppm"),
      std::ios::binary);
  file << (mono ? "P5\n" : "P6\n") << img.cols << " " << img.rows << "\n255\n";
  cv::Mat data = img;
  if (!mono)
    cv::cvtColor (img, data, cv::COLOR_BGR2RGB);
  file.write (reinterpret_cast<const char *> (data.data),
              std::streamsize (data.total () * data.elemSize ()));
}

int
_cell (cv::Point2f pt, cv::Size size, int cols, int rows)
{
  return std::clamp (int (pt.y / size.height * rows), 0, rows - 1) * cols
         + std::clamp (int (pt.x / size.width * cols), 0, cols - 1);
}

features
_features (const image_buffer &raw, const hdr_settings &s, std::size_t index,
           bool probe = false)
{
  const auto b = raw.bounds ();
  const double scale
      = probe ? std::min (.625, 1500. / std::max (b.width, b.height))
              : s.proxy_scale;
  const int w = int (std::lround (scale * b.width)),
            h = int (std::lround (scale * b.height));
  if (w < 8 || h < 8)
    return {};
  features out;
  out.proxy.create (h, w, CV_8UC1);
  Halide::Runtime::Buffer<uint8_t> dest (out.proxy.data, w, h);
  _check (dt_hl_hdr_proxy_cpu (raw.raw (), w, h,
                               probe ? 2.2f : float (s.feature_gamma),
                               dest.raw_buffer ()));
  auto sift = cv::SIFT::create (0, 3, .04, 10, 1.6);
  if (probe)
    {
      sift->detect (out.proxy, out.keys);
      return out;
    }
  if (s.clahe_clip > 0)
    cv::createCLAHE (s.clahe_clip)->apply (out.proxy, out.proxy);
  std::vector<cv::KeyPoint> all;
  cv::Mat descriptors;
  sift->detectAndCompute (out.proxy, cv::noArray (), all, descriptors);
  const int cols = std::max (
      1, int (std::lround (std::sqrt (double (s.sift_keypoints) * w / h))));
  const int rows
      = std::max (1, int (std::lround (double (s.sift_keypoints) / cols)));
  std::vector<std::vector<int>> cells (rows * cols);
  for (std::size_t i = 0; i < all.size (); ++i)
    if (all[i].size >= 6)
      cells[_cell (all[i].pt, out.proxy.size (), cols, rows)].push_back (
          int (i));
  for (auto &cell : cells)
    std::ranges::sort (cell, std::greater{},
                       [&] (int k) { return all[k].response; });
  for (std::size_t n = 0; out.keys.size () < std::size_t (s.sift_keypoints);
       ++n)
    {
      auto before = out.keys.size ();
      for (auto &cell : cells)
        if (n < cell.size ())
          {
            out.keys.push_back (all[cell[n]]);
            out.descriptors.push_back (descriptors.row (cell[n]));
            if (out.descriptors.rows == s.sift_keypoints)
              break;
          }
      if (before == out.keys.size ())
        break;
    }
  if (s.debug_images)
    {
      _dump (out.proxy, index, "proxy");
      cv::Mat drawn;
      cv::drawKeypoints (out.proxy, out.keys, drawn);
      _dump (drawn, index, "features");
    }
  return out;
}

std::vector<cv::DMatch>
_pairs (const features &a, const features &b)
{
  auto nearest = [] (const cv::Mat &from, const cv::Mat &to)
    {
      cv::FlannBasedMatcher matcher (
          cv::makePtr<cv::flann::KDTreeIndexParams> (5),
          cv::makePtr<cv::flann::SearchParams> (50));
      std::vector<std::vector<cv::DMatch>> found;
      matcher.knnMatch (from, to, found, 2);
      std::vector<cv::DMatch> best (from.rows);
      for (auto &pair : found)
        if (pair.size () == 2 && pair[0].distance < .75 * pair[1].distance)
          best[pair[0].queryIdx] = pair[0];
      return best;
    };
  auto ab = nearest (a.descriptors, b.descriptors),
       ba = nearest (b.descriptors, a.descriptors);
  std::erase_if (
      ab, [&] (auto &p)
        { return p.trainIdx < 0 || ba[p.trainIdx].trainIdx != p.queryIdx; });
  if (ab.size () > 1800)
    {
      std::ranges::sort (ab, {}, &cv::DMatch::distance);
      std::array<int, 36> counts{};
      std::erase_if (ab,
                     [&] (auto &p)
                       {
                         return ++counts[_cell (a.keys[p.queryIdx].pt,
                                                a.proxy.size (), 6, 6)]
                                > 50;
                       });
    }
  return ab;
}

cv::Mat
_fit (const features &a, const features &b, const hdr_settings &s,
      std::size_t index)
{
  if (a.keys.size () < 25 || b.keys.size () < 25)
    return {};
  auto matches = _pairs (a, b);
  if (matches.size () < 25)
    return {};
  std::vector<cv::Point2f> from, to;
  for (auto &pair : matches)
    {
      from.push_back (a.keys[pair.queryIdx].pt);
      to.push_back (b.keys[pair.trainIdx].pt);
    }
  cv::Mat inliers,
      h = cv::findHomography (from, to, cv::RANSAC, 2.5, inliers, 5000, .995);
  if (h.empty ()
      || cv::countNonZero (inliers) < std::max (50., .4 * matches.size ()))
    {
      auto affine = cv::estimateAffine2D (from, to, inliers, cv::RANSAC, 2.5,
                                          5000, .995);
      if (affine.empty ())
        return {};
      h = cv::Mat::eye (3, 3, CV_64F);
      affine.copyTo (h.rowRange (0, 2));
    }
  if (cv::countNonZero (inliers) < 50)
    return {};
  std::set<int> occupied;
  std::vector<float> dx, dy;
  for (std::size_t i = 0; i < matches.size (); ++i)
    if (inliers.at<uint8_t> (int (i)))
      {
        occupied.insert (_cell (from[i], a.proxy.size (), 6, 6));
        dx.push_back (to[i].x - from[i].x);
        dy.push_back (to[i].y - from[i].y);
      }
  if (occupied.size () <= 2)
    {
      auto median = [] (std::vector<float> &v)
        {
          auto m = v.begin () + v.size () / 2;
          std::nth_element (v.begin (), m, v.end ());
          return *m;
        };
      auto shift = std::array{ median (dx), median (dy) };
      for (auto &v : dx)
        v = std::abs (v - shift[0]);
      for (auto &v : dy)
        v = std::abs (v - shift[1]);
      if (std::max (median (dx), median (dy)) <= 5)
        {
          h = cv::Mat::eye (3, 3, CV_64F);
          h.at<double> (0, 2) = shift[0];
          h.at<double> (1, 2) = shift[1];
        }
    }
  if (s.debug_images)
    {
      cv::Mat drawn;
      for (int i = 0; i < 2; ++i)
        {
          std::vector<char> mask;
          for (int k = 0; k < inliers.rows; ++k)
            mask.push_back (inliers.at<uint8_t> (k) == i);
          auto flag = cv::DrawMatchesFlags::NOT_DRAW_SINGLE_POINTS;
          if (i)
            flag |= cv::DrawMatchesFlags::DRAW_OVER_OUTIMG;
          cv::drawMatches (a.proxy, a.keys, b.proxy, b.keys, matches, drawn,
                           i ? cv::Scalar (0, 255, 0) : cv::Scalar (0, 0, 255),
                           cv::Scalar::all (-1), mask, flag);
        }
      _dump (drawn, index, "matches");
    }
  return h;
}

image_buffer
_align (const features &reference, const image_buffer &raw,
        const input_facts &camera, const hdr_settings &s, std::size_t i)
{
  const auto b = raw.bounds ();
  auto m = _fit (reference, _features (raw, s, i), s, i);
  if (m.empty ())
    return raw;
  const std::array<double, 3> scale{ double (b.width) / reference.proxy.cols,
                                     double (b.height) / reference.proxy.rows,
                                     1 };
  std::array<float, 9> h;
  for (int j = 0; j < 9; ++j)
    h[j] = float (m.at<double> (j / 3, j % 3) * scale[j / 3] / scale[j % 3]);
  if (!std::ranges::all_of (h, [] (float f) { return std::isfinite (f); })
      || std::hypot (h[2], h[5]) > .3 * std::hypot (b.width, b.height))
    return raw;
  for (int k : { 0, 1 })
    {
      auto norm = std::hypot (h[k], h[k + 3]);
      if (norm < .5 || norm > 2)
        return raw;
    }
  float drift = 0;
  for (float x : { 0.f, float (b.width) })
    for (float y : { 0.f, float (b.height) })
      {
        const float w = x * h[6] + y * h[7] + h[8];
        if (w <= 1e-6f)
          return raw;
        drift = std::max (drift,
                          std::hypot ((x * h[0] + y * h[1] + h[2]) / w - x,
                                      (x * h[3] + y * h[4] + h[5]) / w - y));
      }
  if (drift <= .5f)
    return raw;
  auto warped = image_buffer::allocate (b, sensor);
  const mosaic_pattern sites (camera);
  const auto [d, e, f] = sites.words;
  _check (dt_hl_hdr_warp_cpu (raw.raw (), sites.filters, d, e, f, h[0], h[1],
                              h[2], h[3], h[4], h[5], h[6], h[7], h[8],
                              warped.raw ()));
  return warped;
}
#endif
}

bool
hdr_alignment_available ()
{
#ifdef DT_HDR_OPENCV
  return true;
#else
  return false;
#endif
}

image_buffer
normalized_mosaic (const decoded_image &raw)
{
  const auto &f = raw.facts;
  if (!raw.integer_mosaic ()
      || (f.kind () != input_kind::bayer && f.kind () != input_kind::xtrans
          && f.kind () != input_kind::four_color))
    throw std::invalid_argument (
        "expected an integer raw exposure with a color filter array");
  auto codes = image_buffer::allocate (f.active, sensor),
       result = image_buffer::allocate (f.active, sensor);
  _check (dt_hl_sensor_codes_cpu (raw.raw ().raw (), codes.raw ()));
  const auto &b = f.black;
  _check (dt_hl_rawprepare_mosaic_cpu (
      codes.raw (), 0, 0, 0, 0, b[0], b[1], b[2], b[3], f.white - b[0],
      f.white - b[1], f.white - b[2], f.white - b[3], result.raw ()));
  return result;
}

hdr_result
merge_hdr (std::size_t count,
           const std::function<hdr_frame (std::size_t)> &read,
           const hdr_settings &s, std::stop_token stop)
{
  if (!count)
    throw std::invalid_argument ("select at least one raw exposure");
  std::size_t ref = 0;
#ifdef DT_HDR_OPENCV
  if (!(s.proxy_scale >= .25 && s.proxy_scale <= 1 && s.feature_gamma >= 1
        && s.feature_gamma <= 6 && s.clahe_clip >= 0 && s.clahe_clip <= 16
        && s.sift_keypoints >= 500 && s.sift_keypoints <= 20000))
    throw std::invalid_argument ("invalid HDR alignment preferences");
  if (s.auto_align && s.auto_reference && count > 1)
    {
      std::size_t best = 0;
      for (std::size_t i = 0; i < count; ++i)
        {
          check_canceled (stop);
          auto n
              = _features (normalized_mosaic (read (i).original), s, i, true)
                    .keys.size ();
          if (n > best)
            {
              best = n;
              ref = i;
            }
        }
    }
  features reference;
#else
  (void)s;
#endif
  std::optional<hdr_result> merged;
  std::optional<image_buffer> weights;
  float white = 0;
  for (std::size_t k = 0; k < count; ++k)
    {
      check_canceled (stop);
      const auto i = k == 0 ? ref : k <= ref ? k - 1 : k;
      auto [frame, metadata] = read (i);
      const auto &f = frame.facts;
      auto raw = normalized_mosaic (frame);
      if (!merged)
        {
          merged.emplace (raw, f, ref, metadata);
#ifdef DT_HDR_OPENCV
          if (s.auto_align && count > 1)
            reference = _features (raw, s, i);
#endif
        }
      else
        {
          auto &seed = merged->camera;
          if (f.active != seed.active
              || f.exif_orientation != seed.exif_orientation
              || f.kind () != seed.kind () || f.cfa != seed.cfa
              || f.xtrans != seed.xtrans)
            throw std::invalid_argument (
                "images must have matching dimensions, sensor layout and "
                "orientation");
#ifdef DT_HDR_OPENCV
          if (!reference.keys.empty ())
            raw = _align (reference, raw, f, s, i);
#endif
        }
      check_canceled (stop);
      const auto [cal, photons] = _exposure (metadata);
      white = std::max (white, cal);
      auto &sum = merged->mosaic;
      auto next = image_buffer::allocate (f.active, sensor),
           total = image_buffer::allocate (f.active, sensor);
      _check (dt_hl_hdr_accumulate_cpu (
          raw.raw (), k ? sum.raw () : raw.raw (),
          k ? weights->raw () : raw.raw (), cal, photons, white, k == 0,
          k + 1 == count, next.raw (), total.raw ()));
      sum = std::move (next);
      weights = std::move (total);
    }
  return std::move (*merged);
}
}
