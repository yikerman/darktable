/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "core/buffer.h"

#include <HalideBuffer.h>
#include <climits>
#include <cmath>
#include <stdexcept>
#include <utility>

namespace dt
{
int
sample_format::channels () const
{
  if (model == color_model::none
      && (role == channel_role::sensor || role == channel_role::coverage
          || role == channel_role::gamut))
    return 1;
  if ((model == color_model::rgb || model == color_model::lab
       || model == color_model::xyz)
      && (role == channel_role::alpha || role == channel_role::padding))
    return 4;
  if (model == color_model::cmyk && role == channel_role::ink)
    return 4;
  throw std::invalid_argument ("channel role does not match color model");
}

void
sample_grid::validate () const
{
  if (!std::isfinite (scale) || scale <= 0 || !std::isfinite (offset_x)
      || !std::isfinite (offset_y))
    throw std::invalid_argument ("invalid sample grid");
}

template <typename T> struct sample_buffer<T>::view
{
  using buffer = Halide::Runtime::Buffer<T, 3>;
  std::shared_ptr<T[]> owner;
  buffer pixels;
  sample_format format;
  sample_grid grid;

  view (pixel_rect r, sample_format f, sample_grid g, int stride,
        std::shared_ptr<T[]> storage)
      : owner (std::move (storage)), format (f), grid (g)
  {
    r.validate ();
    g.validate ();

    const int lanes = f.channels ();
    if (r.width > INT_MAX / lanes)
      throw std::length_error ("row exceeds Halide stride");
    const int row = r.width * lanes;
    if (!owner)
      stride = row;
    if (stride < row)
      throw std::invalid_argument ("overlapping image rows");

    // the generated targets use Halide's default 32-bit buffer indexing
    const std::size_t samples = std::size_t (r.height - 1) * stride + row;
    if (samples > INT_MAX / sizeof (T))
      throw std::length_error ("image exceeds Halide buffer limit");

    const halide_dimension_t shape[] = { { r.x, r.width, lanes, 0 },
                                         { r.y, r.height, stride, 0 },
                                         { 0, lanes, 1, 0 } };
    pixels = buffer (owner.get (), 3, shape);
  }

  void
  check (int x, int y, int c) const
  {
    if (x < pixels.left () || x > pixels.right () || y < pixels.top ()
        || y > pixels.bottom () || c < 0 || c >= pixels.channels ())
      throw std::out_of_range ("sample outside image");
    if (pixels.device_dirty ())
      throw std::logic_error ("image requires a host transfer");
  }
};

template <typename T>
sample_buffer<T>::sample_buffer (std::shared_ptr<view> data)
    : data (std::move (data))
{
}

template <typename T>
sample_buffer<T>
sample_buffer<T>::allocate (pixel_rect r, sample_format f, sample_grid g,
                            std::size_t byte_limit)
{
  auto data = std::make_shared<view> (r, f, g, 0, nullptr);
  if (data->pixels.size_in_bytes () > byte_limit)
    throw std::bad_alloc ();
  // Halide constructs its allocation header directly in the allocator's result
  data->pixels.allocate ([] (std::size_t bytes)
                           { return ::operator new (bytes); },
                         [] (void *p) { ::operator delete (p); });
  return sample_buffer (std::move (data));
}

template <typename T>
sample_buffer<T>
sample_buffer<T>::borrow (std::shared_ptr<T[]> storage, std::size_t capacity,
                          int stride, pixel_rect r, sample_format f,
                          sample_grid g)
{
  if (!storage || !storage.use_count ())
    throw std::invalid_argument ("missing image storage owner");
  auto data = std::make_shared<view> (r, f, g, stride, std::move (storage));
  if (data->pixels.size_in_bytes () / sizeof (T) > capacity)
    throw std::invalid_argument ("short image storage");
  data->pixels.set_host_dirty ();
  return sample_buffer (std::move (data));
}

template <typename T>
pixel_rect
sample_buffer<T>::bounds () const
{
  const auto &p = data->pixels;
  return { p.left (), p.top (), p.width (), p.height () };
}

template <typename T>
sample_grid
sample_buffer<T>::grid () const
{
  return data->grid;
}
template <typename T>
sample_format
sample_buffer<T>::format () const
{
  return data->format;
}
template <typename T>
int
sample_buffer<T>::channels () const
{
  return data->pixels.channels ();
}
template <typename T>
int
sample_buffer<T>::row_stride () const
{
  return data->pixels.dim (1).stride ();
}

template <typename T>
sample_buffer<T>
sample_buffer<T>::crop (pixel_rect r) const
{
  r.validate ();
  data->check (r.x, r.y, 0);
  data->check (r.x + r.width - 1, r.y + r.height - 1, 0);
  auto sub = std::make_shared<view> (*data);
  sub->pixels.crop (0, r.x, r.width);
  sub->pixels.crop (1, r.y, r.height);
  return sample_buffer (std::move (sub));
}

template <typename T>
const T &
sample_buffer<T>::operator() (int x, int y, int c) const
{
  data->check (x, y, c);
  return std::as_const (data->pixels) (x, y, c);
}

template <typename T>
T &
sample_buffer<T>::operator() (int x, int y, int c)
{
  data->check (x, y, c);
  return data->pixels (x, y, c);
}

template <typename U>
static std::mdspan<U, std::dextents<int, 3>, std::layout_stride>
_samples (U *first, int height, int width, int channels, int stride)
{
  using shape = std::dextents<int, 3>;
  return { first,
           std::layout_stride::mapping (shape (height, width, channels),
                                        std::array{ stride, channels, 1 }) };
}

template <typename T>
auto
sample_buffer<T>::samples () & -> samples_view<T>
{
  const auto r = bounds ();
  return _samples (&(*this) (r.x, r.y), r.height, r.width, channels (),
                   row_stride ());
}

template <typename T>
auto
sample_buffer<T>::samples () const & -> samples_view<const T>
{
  const auto r = bounds ();
  return _samples (&(*this) (r.x, r.y), r.height, r.width, channels (),
                   row_stride ());
}

template <typename T>
halide_buffer_t *
sample_buffer<T>::raw () const &
{
  return data->pixels.raw_buffer ();
}

template class sample_buffer<float>;
template class sample_buffer<std::uint16_t>;
template class sample_buffer<std::uint8_t>;
}
