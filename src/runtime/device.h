/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "ir/backend.h"
#include "runtime/lifetime.h"

#include <HalideBuffer.h>
#include <array>
#include <climits>
#include <memory>
#include <new>
#include <optional>
#include <stdexcept>
#include <tuple>
#include <unordered_map>

namespace dt
{
bool backend_built (backend target);

template <typename Function> using kernel_set = std::array<Function, 3>;

struct device_stats
{
  backend target;
  std::size_t submitted = 0, uploaded = 0, downloaded = 0;
  int retry_code
      = 0; // Halide failure of the first attempt, if replayed on CPU
};

// the kernels of one evaluation, on a device or on the host. an image lives as
// long as something outside refers to it. what the evaluation has let go makes
// room on the device as soon as the budget needs it
class device_chain
{
public:
  device_chain (device_stats &stats, memory_budget budget,
                std::stop_token stop);
  device_chain (const device_chain &) = delete;
  ~device_chain ();

  backend
  target () const
  {
    return stats.target;
  }

  template <typename T = float>
  sample_buffer<T>
  allocate (pixel_rect bounds, sample_format format, sample_grid grid = {})
  {
    auto image = with_room (
        [&] { return budget.allocate<T> (bounds, format, grid, stop); });
    bind (image.raw (), image.lifetime (), true);
    return image;
  }

  // reductions can produce tables without a pixel grid or channel model
  template <typename T>
  auto
  array (const std::vector<int> &extents)
  {
    std::size_t count = 1;
    for (int n : extents)
      {
        if (n <= 0 || count > INT_MAX / sizeof (T) / n)
          throw std::length_error ("invalid array extent");
        count *= n;
      }
    struct storage
    {
      memory_budget::claim held;
      std::unique_ptr<T[]> host;
      Halide::Runtime::Buffer<T> buffer;
    };
    auto data = std::make_shared<storage> ();
    data->held = with_room (
        [&] { return budget.reserve (count * sizeof (T), stop); });
    data->host = std::make_unique_for_overwrite<T[]> (count);
    data->buffer = Halide::Runtime::Buffer<T> (data->host.get (), extents);
    auto table
        = std::shared_ptr<Halide::Runtime::Buffer<T>> (data, &data->buffer);
    bind (table->raw_buffer (), table, true);
    return table;
  }

  // generated signatures end with the outputs. each must be a fresh or
  // reused allocation of this attempt, including during a CPU replay.
  template <std::size_t Outputs = 1, typename Function, typename... Args>
  void
  submit (const kernel_set<Function> &kernels, const Args &...args)
  {
    static_assert (Outputs > 0 && Outputs <= sizeof...(args));
    check_canceled (stop);
    const auto kernel = kernels[static_cast<std::size_t> (target ())];
    if (!kernel)
      throw std::invalid_argument ("kernel unavailable for selected backend");
    auto values = [&]<std::size_t... I> (std::index_sequence<I...>)
      {
        return std::tuple{ argument (args,
                                     I >= sizeof...(args) - Outputs)... };
      }(std::index_sequence_for<Args...>{});
    pending = interface != nullptr;
    ++stats.submitted;
    check (std::apply (kernel, values));
  }

  // iterations and in-place updates write a buffer again. its samples stay
  // until the next kernel replaces some or all of them
  template <typename T>
  void
  reuse (const sample_buffer<T> &image)
  {
    reuse (image.raw ());
  }
  template <typename T>
  void
  reuse (const std::shared_ptr<Halide::Runtime::Buffer<T>> &table)
  {
    reuse (table->raw_buffer ());
  }

  template <typename T>
  void
  complete (const sample_buffer<T> &result)
  {
    finish (result.raw ());
  }
  template <typename T>
  void
  complete (const std::shared_ptr<Halide::Runtime::Buffer<T>> &result)
  {
    finish (result->raw_buffer ());
  }

  // sparse topology planning can consume an external input or a completed
  // intermediate
  template <typename T>
  void
  read_host (const sample_buffer<T> &input)
  {
    read_host (input.raw ());
  }
  template <typename T>
  void
  read_host (const std::shared_ptr<Halide::Runtime::Buffer<T>> &input)
  {
    read_host (input->raw_buffer ());
  }

  struct failure
  {
    int code;
  };

private:
  struct binding
  {
    std::weak_ptr<const void> host;
    memory_budget::claim memory;
    halide_buffer_t view;
    enum class state
    {
      external,
      empty,
      written
    } use;
  };

  template <typename T>
  halide_buffer_t *
  argument (const sample_buffer<T> &image, bool output)
  {
    if (auto *view = lookup (image.raw (), output))
      return view;
    return bind (image.raw (), image.lifetime (), false);
  }

  template <typename T>
  halide_buffer_t *
  argument (const std::shared_ptr<Halide::Runtime::Buffer<T>> &table,
            bool output)
  {
    if (auto *view = lookup (table->raw_buffer (), output))
      return view;
    return bind (table->raw_buffer (), table, false);
  }

  template <typename T>
    requires (std::is_arithmetic_v<T> || std::is_enum_v<T>)
  static T
  argument (T scalar, bool)
  {
    return scalar;
  }

  halide_buffer_t *lookup (halide_buffer_t *image, bool output);
  halide_buffer_t *bind (halide_buffer_t *image,
                         std::weak_ptr<const void> host, bool output);

  auto
  with_room (const auto &reserve)
  {
    try
      {
        return reserve ();
      }
    catch (const std::bad_alloc &)
      {
        if (!reclaim ())
          throw;
      }
    return reserve ();
  }
  bool reclaim ();
  void upload (halide_buffer_t &view);
  void reuse (halide_buffer_t *image);
  void read_host (halide_buffer_t *input);
  void check (int status) const;
  int synchronize ();
  void finish (halide_buffer_t *result);

  device_stats &stats;
  memory_budget budget;
  std::stop_token stop;
  const halide_device_interface_t *interface;
  std::unordered_map<halide_buffer_t *, binding> buffers;
  bool pending = false;
};

template <typename Buffer> struct device_result
{
  Buffer pixels;
  device_stats stats;
};

// brings a result to the host. a type with several images overloads it
template <typename Result>
void
complete (device_chain &chain, const Result &result)
{
  chain.complete (result);
}
template <typename T>
void
complete (device_chain &chain, const std::optional<sample_buffer<T>> &result)
{
  if (result)
    chain.complete (*result);
}

// evaluate replays the same immutable inputs. publication follows completion
// of the terminal transfer, including any deferred device error.
template <typename Evaluate>
auto
run_device (backend target, const memory_budget &budget, std::stop_token stop,
            const Evaluate &evaluate)
{
  device_stats stats{ target };
  auto attempt = [&]
    {
      check_canceled (stop);
      device_chain chain (stats, budget, stop);
      auto result = evaluate (chain);
      complete (chain, result);
      return device_result{ std::move (result), stats };
    };
  try
    {
      return attempt ();
    }
  catch (const device_chain::failure &failure)
    {
      stats.retry_code = failure.code;
    }
  catch (const std::bad_alloc &)
    {
      if (target == backend::cpu)
        throw;
      stats.retry_code = halide_error_code_out_of_memory;
    }
  stats.target = backend::cpu;
  return attempt ();
}

// on the host, for a caller without a chain
template <typename Evaluate>
auto
on_host (const Evaluate &evaluate)
{
  return run_device (backend::cpu, memory_budget (SIZE_MAX), {}, evaluate)
      .pixels;
}

template <typename F, typename... Args>
image_buffer
invoke_image (device_chain &chain, pixel_rect bounds, sample_format format,
              sample_grid grid, const kernel_set<F> &kernels,
              const Args &...args)
{
  auto out = chain.allocate (bounds, format, grid);
  chain.submit (kernels, args..., out);
  return out;
}
}
