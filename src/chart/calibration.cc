/*
    This file is part of darktable,
    Copyright (C) 2016-2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "chart/calibration.h"
#include "develop/render/point.h"
#include "dt_hl_chart_compare_cpu.h"
#include "dt_hl_colorchecker_cpu.h"

#include <HalideBuffer.h>
#include <algorithm>
#include <charconv>
#include <cmath>
#include <iomanip>
#include <limits>
#include <map>
#include <numeric>
#include <set>
#include <sstream>
#include <stdexcept>

namespace dt::chart
{
namespace
{
constexpr std::string_view columns = "patch;L_source;a_source;b_source;L_reference;a_reference;b_reference";
constexpr int max_nodes = 20, max_anchors = 49;

void _require(bool condition)
{
  if(!condition) throw std::invalid_argument("invalid chart measurements");
}

void _validate(const calibration &value)
{
  const auto valid_text = [](const std::string &s) { return s.find_first_of("\r\n\0", 0, 3) == s.npos; };
  _require(valid_text(value.name) && valid_text(value.description)
           && !value.patches.empty() && value.patches.size() <= 65536);
  std::set<std::string_view> ids;
  for(const auto &p : value.patches)
  {
    _require(!p.name.empty() && valid_text(p.name) && p.name.find(';') == p.name.npos
             && ids.insert(p.name).second);
    for(const auto &color : {p.source, p.reference})
      for(float v : color) _require(std::isfinite(v));
  }
  const auto &t = value.tone;
  if(t.empty()) return;
  _require(t.size() >= 4 && t.size() % 2 == 0 && t.size() <= 2 * max_nodes
           && t[0] == 0 && t[1] == 0 && t[t.size() - 2] == 1 && t.back() == 1
           && value.patches.size() <= max_anchors);
  for(std::size_t i = 2; i < t.size(); i += 2)
    _require(t[i] > t[i-2] && t[i+1] > t[i-1]);
}

std::vector<float> _numbers(std::string_view line)
{
  std::vector<float> result;
  while(!line.empty())
  {
    _require(line.front() == ';');
    line.remove_prefix(1);
    while(!line.empty() && (line.front() == ' ' || line.front() == '\t')) line.remove_prefix(1);
    float value;
    const auto [end, status] = std::from_chars(line.data(), line.data() + line.size(), value);
    _require(status == std::errc{} && std::isfinite(value) && result.size() < 2 * max_nodes);
    result.push_back(value);
    line.remove_prefix(end - line.data());
  }
  return result;
}

// pool neighboring gray measurements that disagree on their ordering.
// strictly increasing knots make the compensation invertible
std::vector<float> _curve(const calibration &raw)
{
  struct pool { double x, y, weight; };
  std::vector<pool> samples;
  const auto neutral = [](const lab &v) {
    return v[0] > 0 && v[0] < 100 && v[1]*v[1] + v[2]*v[2] < 15;
  };
  for(const auto &p : raw.patches)
    if(neutral(p.source) && neutral(p.reference))
      samples.push_back({p.source[0] / 100., p.reference[0] / 100., 1});
  std::ranges::sort(samples, {}, &pool::x);
  std::vector<pool> blocks;
  for(auto p : samples)
  {
    while(!blocks.empty())
    {
      const auto &last = blocks.back();
      if(last.x < p.x && last.y < p.y) break;
      const double t = last.weight / (p.weight + last.weight);
      p = {std::lerp(p.x, last.x, t), std::lerp(p.y, last.y, t), p.weight + last.weight};
      blocks.pop_back();
    }
    blocks.push_back(p);
  }
  std::vector<float> t{0.f, 0.f};
  const auto count = std::min<std::size_t>(max_nodes - 2, blocks.size());
  for(std::size_t i = 0; i < count; ++i)
  {
    const auto &v = blocks[(2 * i + 1) * blocks.size() / (2 * count)];
    if(float(v.x) > t[t.size() - 2] && float(v.y) > t.back() && float(v.x) < 1 && float(v.y) < 1)
      t.insert(t.end(), {float(v.x), float(v.y)});
  }
  t.insert(t.end(), {1.f, 1.f});
  return t;
}

float _inverse(const std::vector<float> &t, float lightness)
{
  if(lightness <= 0 || lightness >= 100) return lightness;
  const float y = lightness / 100.f;
  std::size_t i = 3;
  while(t[i] < y) i += 2;
  return 100.f * std::lerp(t[i-3], t[i-1], (y - t[i-2]) / (t[i] - t[i-2]));
}
}

calibration read_csv(std::istream &stream)
{
  calibration result;
  std::string line;
  const auto next = [&] {
    if(!std::getline(stream, line)) return false;
    if(line.ends_with('\r')) line.pop_back();
    return true;
  };
  _require(next() && line.starts_with("name;"));
  result.name = line.substr(5);
  _require(next() && line.starts_with("description;"));
  result.description = line.substr(12);
  _require(next());
  if(line.starts_with("num_gray;")) _require(next());
  if(line.starts_with("tone;"))
  {
    result.tone = _numbers(std::string_view(line).substr(4));
    _require(next());
  }
  _require(line == columns);
  while(next())
  {
    const auto pos = line.find(';');
    _require(pos != line.npos && result.patches.size() < 65536);
    auto n = _numbers(std::string_view(line).substr(pos));
    _require(n.size() == 6);
    result.patches.push_back({line.substr(0, pos), {n[0], n[1], n[2]}, {n[3], n[4], n[5]}});
  }
  _require(stream.eof() && !stream.bad());
  _validate(result);
  return result;
}

void write_csv(std::ostream &stream, const calibration &value)
{
  _validate(value);
  std::ostringstream body;
  body.imbue(std::locale::classic());
  body << std::setprecision(std::numeric_limits<float>::max_digits10)
       << "name;" << value.name << "\ndescription;" << value.description << '\n';
  if(!value.tone.empty())
  {
    body << "tone";
    for(float v : value.tone) body << ';' << v;
    body << '\n';
  }
  body << columns << '\n';
  for(const auto &p : value.patches)
  {
    body << p.name;
    for(const auto &color : {p.source, p.reference}) for(float v : color) body << ';' << v;
    body << '\n';
  }
  if(!(stream << body.view())) throw std::runtime_error("cannot write chart calibration");
}

std::vector<float> checker_table(std::span<const patch> patches)
{
  _require(patches.size() <= max_anchors);
  const int n = int(patches.size()), width = n + 4;
  std::vector<float> table(3 * (n + width));
  for(int c = 0; c < 3; ++c) table[3*n + c*width + n + 1 + c] = 1;
  if(!n) return table;
  for(int i = 0; i < n; ++i)
  {
    for(const auto &color : {patches[i].source, patches[i].reference})
      for(float v : color) _require(std::isfinite(v));
    std::ranges::copy(patches[i].source, table.begin() + 3*i);
  }

  // independent columns of [1 L a b] keep the displacement defined for
  // collinear anchors and channels with no variation
  const auto feature = [&](int i, int j) { return j == 0 ? 1. : double(patches[i].source[j-1]); };
  std::vector<int> basis;
  std::vector<std::vector<double>> orthogonal;
  for(int j = 0; j < 4; ++j)
  {
    std::vector<double> v(n);
    for(int i = 0; i < n; ++i) v[i] = feature(i, j);
    for(const auto &u : orthogonal)
    {
      const double projection = std::inner_product(u.begin(), u.end(), v.begin(), 0.);
      for(int i = 0; i < n; ++i) v[i] -= projection * u[i];
    }
    const double norm = std::sqrt(std::inner_product(v.begin(), v.end(), v.begin(), 0.));
    if(norm <= 1e-7) continue;
    for(auto &x : v) x /= norm;
    orthogonal.push_back(std::move(v));
    basis.push_back(j);
  }

  // thin-plate interpolation system [K P; P^T 0] with three right-hand sides
  const int size = n + int(basis.size());
  std::vector<std::vector<double>> rows(size, std::vector<double>(size + 3));
  for(int i = 0; i < n; ++i)
  {
    for(int j = 0; j < i; ++j)
    {
      double r2 = 0;
      for(int c = 0; c < 3; ++c)
      {
        const double d = double(patches[i].source[c]) - patches[j].source[c];
        r2 += d*d;
      }
      if(!r2) throw std::invalid_argument("duplicate chart input color");
      rows[i][j] = rows[j][i] = r2 * std::log(std::max(1e-8, r2));
    }
    for(int j = n; j < size; ++j) rows[j][i] = rows[i][j] = feature(i, basis[j-n]);
    for(int c = 0; c < 3; ++c) rows[i][size+c] = double(patches[i].reference[c]) - patches[i].source[c];
  }
  for(int i = 0; i < size; ++i)
  {
    auto pivot = std::max_element(rows.begin() + i, rows.end(), [i](const auto &a, const auto &b) {
      return std::abs(a[i]) < std::abs(b[i]);
    });
    if(std::abs((*pivot)[i]) <= 1e-15) throw std::invalid_argument("singular chart calibration");
    rows[i].swap(*pivot);
    const double diagonal = rows[i][i];
    for(int j = i; j < size + 3; ++j) rows[i][j] /= diagonal;
    for(int k = 0; k < size; ++k)
      if(k != i)
      {
        const double factor = rows[k][i];
        for(int j = i; j < size + 3; ++j) rows[k][j] -= factor * rows[i][j];
      }
  }
  for(int i = 0; i < size; ++i)
    for(int c = 0; c < 3; ++c)
    {
      const int column = i < n ? i : n + basis[i-n];
      const float coefficient = float(rows[i][size+c]);
      _require(std::isfinite(coefficient));
      table[3*n + c*width + column] += coefficient;
    }
  // one patch scales each channel through zero. two add an intercept.
  // three also couple both other channels with the same coefficient.
  // keep the displacement fit for any axis that cannot span its targets
  if(n < 4)
    for(int c = 0; c < 3; ++c)
    {
      const auto x = [&](int i) { return double(patches[i].source[c]); };
      const auto y = [&](int i) { return double(patches[i].reference[c]); };
      const auto z = [&](int i) {
        return double(patches[i].source[(c + 1) % 3]) + patches[i].source[(c + 2) % 3];
      };
      const double dx = n == 1 ? x(0) : x(1) - x(0);
      const double dy = n == 1 ? y(0) : y(1) - y(0);
      const double dz = n < 3 ? 0 : z(1) - z(0);
      const double u = n < 3 ? 0 : x(2) - x(0);
      const double v = n < 3 ? 0 : y(2) - y(0);
      const double w = n < 3 ? 1 : z(2) - z(0);
      const double determinant = dx * w - dz * u;
      if(!determinant) continue;
      const double slope = (dy * w - dz * v) / determinant;
      const double other = (dx * v - dy * u) / determinant;
      const double intercept = n == 1 ? 0 : y(0) - slope * x(0) - other * z(0);
      if(!std::isfinite(float(slope)) || !std::isfinite(float(other)) || !std::isfinite(float(intercept))) continue;
      auto *row = table.data() + 3*n + c*width;
      std::fill_n(row, n, 0.f);
      row[n] = intercept;
      for(int j = 0; j < 3; ++j) row[n + j + 1] = j == c ? slope : other;
    }
  return table;
}

std::vector<difference> differences(const calibration &raw, const calibration *correction)
{
  _validate(raw);
  _require(raw.tone.empty());
  const int n = int(raw.patches.size());
  const pixel_rect rect{0, 0, n, 1};
  auto src = image_buffer::allocate(rect, {color_model::lab, channel_role::alpha});
  auto dst = image_buffer::allocate(rect, src.format());
  for(int i = 0; i < n; ++i)
  {
    std::ranges::copy(raw.patches[i].source, &src(i, 0, 0));
    std::ranges::copy(raw.patches[i].reference, &dst(i, 0, 0));
    src(i, 0, 3) = dst(i, 0, 3) = 1;
  }
  std::vector<float> tone{0, 0, 1, 1};
  if(correction)
  {
    _validate(*correction);
    auto table = checker_table(correction->patches);
    Halide::Runtime::Buffer<float> coeffs(table.data(), int(table.size()));
    auto corrected = image_buffer::allocate(rect, src.format());
    if(dt_hl_colorchecker_cpu(src.raw(), coeffs, int(correction->patches.size()), corrected.raw()))
      throw std::runtime_error("chart correction failed");
    src = std::move(corrected);
    if(!correction->tone.empty()) tone = correction->tone;
  }
  Halide::Runtime::Buffer<float> curve(tone.data(), 2, int(tone.size() / 2)), data(5, n);
  const auto &m = working_profile(DT_COLORSPACE_LIN_REC709).from_xyz;
  if(dt_hl_chart_compare_cpu(src.raw(), dst.raw(), curve, m[0], m[1], m[2], m[3], m[4], m[5],
                             m[6], m[7], m[8], data))
    throw std::runtime_error("chart comparison failed");
  std::vector<difference> values;
  for(int i = 0; i < n; ++i)
    values.push_back({data(0, i), data(1, i), {data(2, i), data(3, i), data(4, i)}});
  return values;
}

calibration fit(const calibration &raw, std::size_t max_patches)
{
  _validate(raw);
  _require(raw.tone.empty() && max_patches >= 3 && max_patches <= max_anchors);
  calibration out{raw.name, raw.description, {}, _curve(raw)};
  std::map<lab, lab> samples;
  std::set<std::string> names;
  for(const auto &p : raw.patches)
  {
    const auto [it, inserted] = samples.emplace(p.source, p.reference);
    if(!inserted && it->second != p.reference) throw std::invalid_argument("conflicting chart targets");
    names.insert(p.name);
  }
  // keep neutral highlights constrained above the photographed range
  for(const float l : {100.f, 200.f})
  {
    const lab white{l, 0, 0};
    std::string name = l == 100 ? "white" : "hdr";
    while(names.contains(name)) name += '_';
    auto it = samples.find(white);
    if(it == samples.end()) out.patches.push_back({name, white, white});
    else
    {
      auto p = *std::ranges::find(raw.patches, white, &patch::source);
      p.reference[0] = _inverse(out.tone, p.reference[0]);
      out.patches.push_back(p);
      samples.erase(it);
    }
  }
  // greedily minimize the worst residual using the same evaluator as the operation
  while(!samples.empty() && out.patches.size() < max_patches)
  {
    const auto errors = differences(raw, &out);
    std::size_t best = raw.patches.size();
    for(std::size_t i = 0; i < raw.patches.size(); ++i)
      if(samples.contains(raw.patches[i].source) && (best == raw.patches.size() || errors[i].cie2000 > errors[best].cie2000))
        best = i;
    auto p = raw.patches.at(best);
    p.reference[0] = _inverse(out.tone, p.reference[0]);
    samples.erase(p.source);
    out.patches.push_back(std::move(p));
  }
  return out;
}
}
