/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "codecs/render_assets.h"

#include <stop_token>
#include <vector>

namespace dt::ai
{
enum class type
{
  f32,
  f16,
  u8,
  i8,
  i32,
  i64
};
enum class optimization
{
  none,
  basic,
  full
};

struct port
{
  std::string name;
  type element;
  std::vector<std::int64_t> shape;
};

// half-precision ports accept and return floats. a tensor owns its storage
// so a dynamic output cannot exceed a buffer sized for a previous inference
struct tensor
{
  std::vector<std::int64_t> shape;
  std::variant<std::vector<float>, std::vector<std::uint8_t>,
               std::vector<std::int8_t>, std::vector<std::int32_t>,
               std::vector<std::int64_t>>
      values;
};

struct session_options
{
  optimization level = optimization::full;
  std::map<std::string, std::int64_t> dimensions{};
  std::size_t threads = 1;
};

class session;

class runtime
{
public:
  explicit runtime (const std::filesystem::path &library = {});
  std::span<const inference_provider> providers () const;
  session load (bound_model model, const session_options &options = {}) const;

private:
  struct environment;
  std::shared_ptr<environment> env;
  friend class session;
};

class session
{
public:
  std::span<const port> inputs () const;
  std::span<const port> outputs () const;
  std::vector<tensor> run (std::span<const tensor> inputs,
                           std::stop_token stop = {}) const;

private:
  struct model;
  std::shared_ptr<model> data;
  explicit session (std::shared_ptr<model> value) : data (std::move (value)) {}
  friend class runtime;
};
}
