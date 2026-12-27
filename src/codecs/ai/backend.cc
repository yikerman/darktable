/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "codecs/ai/backend.hpp"
#include "core/work_queue.h"

#include <algorithm>
#include <climits>
#include <stdexcept>

#ifdef DT_ORT_LIBRARY
#include "dt_hl_tensor_pack_cpu.h"
#include "dt_hl_tensor_unpack_cpu.h"
#include <HalideBuffer.h>
#include <dlfcn.h>
#include <onnxruntime_c_api.h>
#endif

namespace dt::ai
{
#ifdef DT_ORT_LIBRARY
namespace
{
template <typename T> using handle = std::unique_ptr<T, void (*) (T *)>;

void
_check (const OrtApi &api, OrtStatus *status)
{
  if (!status)
    return;
  const handle<OrtStatus> owner (status, api.ReleaseStatus);
  throw std::runtime_error (api.GetErrorMessage (status));
}

port
_describe (const OrtApi &api, const OrtTensorTypeAndShapeInfo *info,
           const char *name)
{
  if (!info)
    throw std::invalid_argument ("model requires a non-tensor value");
  ONNXTensorElementDataType element;
  _check (api, api.GetTensorElementType (info, &element));
  type kind;
  switch (element)
    {
    case ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT:
      kind = type::f32;
      break;
    case ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT16:
      kind = type::f16;
      break;
    case ONNX_TENSOR_ELEMENT_DATA_TYPE_UINT8:
      kind = type::u8;
      break;
    case ONNX_TENSOR_ELEMENT_DATA_TYPE_INT8:
      kind = type::i8;
      break;
    case ONNX_TENSOR_ELEMENT_DATA_TYPE_INT32:
      kind = type::i32;
      break;
    case ONNX_TENSOR_ELEMENT_DATA_TYPE_INT64:
      kind = type::i64;
      break;
    default:
      throw std::invalid_argument ("unsupported tensor type");
    }
  std::size_t rank;
  _check (api, api.GetDimensionsCount (info, &rank));
  port description{ name, kind, std::vector<std::int64_t> (rank) };
  if (rank)
    _check (api, api.GetDimensions (info, description.shape.data (), rank));
  return description;
}

std::vector<port>
_ports (const OrtApi &api, OrtSession *session, bool input)
{
  std::size_t count;
  _check (api, (input ? api.SessionGetInputCount
                      : api.SessionGetOutputCount) (session, &count));
  OrtAllocator *allocator;
  _check (api, api.GetAllocatorWithDefaultOptions (&allocator));
  std::vector<port> ports;
  for (std::size_t i = 0; i < count; ++i)
    {
      OrtTypeInfo *info;
      _check (api, (input ? api.SessionGetInputTypeInfo
                          : api.SessionGetOutputTypeInfo) (session, i, &info));
      const handle<OrtTypeInfo> owner (info, api.ReleaseTypeInfo);
      const OrtTensorTypeAndShapeInfo *shape;
      _check (api, api.CastTypeInfoToTensorInfo (info, &shape));
      char *name;
      _check (api,
              (input ? api.SessionGetInputName : api.SessionGetOutputName) (
                  session, i, allocator, &name));
      auto release = [allocator] (char *p) { allocator->Free (allocator, p); };
      const std::unique_ptr<char, decltype (release)> owned_name (name,
                                                                  release);
      ports.push_back (_describe (api, shape, name));
    }
  return ports;
}

template <typename From, typename To>
void
_convert (const From *src, To *dest, std::size_t count, auto convert)
{
  if (!count)
    return;
  if (count > INT_MAX)
    throw std::length_error ("tensor exceeds conversion limits");
  Halide::Runtime::Buffer<const From> input (src, int (count));
  Halide::Runtime::Buffer<To> output (dest, int (count));
  if (convert (input.raw_buffer (), output.raw_buffer ()))
    throw std::runtime_error ("tensor conversion failed");
}

handle<OrtValue>
_input (const OrtApi &api, OrtMemoryInfo *memory, const port &spec,
        const tensor &input, std::vector<std::uint16_t> &half)
{
  if (input.shape.size () != spec.shape.size ())
    throw std::invalid_argument ("incorrect tensor rank");
  std::size_t count = 1;
  for (std::size_t i = 0; i < input.shape.size (); ++i)
    {
      const auto n = input.shape[i];
      if (n <= 0 || (spec.shape[i] >= 0 && n != spec.shape[i])
          || count > SIZE_MAX / n)
        throw std::invalid_argument ("incorrect tensor dimensions");
      count *= n;
    }
  auto view = [&]<typename T> (ONNXTensorElementDataType kind,
                               const std::vector<T> *buffer)
    {
      if (!buffer || buffer->size () != count)
        throw std::invalid_argument ("incorrect tensor storage");
      OrtValue *value;
      // ORT borrows this buffer. Run takes constant inputs and returns
      // separately owned outputs
      _check (api, api.CreateTensorWithDataAsOrtValue (
                       memory, const_cast<T *> (buffer->data ()),
                       count * sizeof (T), input.shape.data (),
                       input.shape.size (), kind, &value));
      return handle<OrtValue> (value, api.ReleaseValue);
    };
  switch (spec.element)
    {
    case type::f16:
      {
        const auto *f = std::get_if<std::vector<float>> (&input.values);
        if (!f || f->size () != count)
          throw std::invalid_argument ("expected float tensor");
        half.resize (count);
        _convert (f->data (), half.data (), count, dt_hl_tensor_pack_cpu);
        return view (ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT16, &half);
      }
    case type::f32:
      return view (ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT,
                   std::get_if<std::vector<float>> (&input.values));
    case type::u8:
      return view (ONNX_TENSOR_ELEMENT_DATA_TYPE_UINT8,
                   std::get_if<std::vector<std::uint8_t>> (&input.values));
    case type::i8:
      return view (ONNX_TENSOR_ELEMENT_DATA_TYPE_INT8,
                   std::get_if<std::vector<std::int8_t>> (&input.values));
    case type::i32:
      return view (ONNX_TENSOR_ELEMENT_DATA_TYPE_INT32,
                   std::get_if<std::vector<std::int32_t>> (&input.values));
    case type::i64:
      return view (ONNX_TENSOR_ELEMENT_DATA_TYPE_INT64,
                   std::get_if<std::vector<std::int64_t>> (&input.values));
    }
  throw std::invalid_argument ("unsupported tensor type");
}

tensor
_output (const OrtApi &api, OrtValue *value)
{
  OrtTensorTypeAndShapeInfo *info;
  _check (api, api.GetTensorTypeAndShape (value, &info));
  const handle<OrtTensorTypeAndShapeInfo> owner (
      info, api.ReleaseTensorTypeAndShapeInfo);
  auto desc = _describe (api, info, "");
  std::size_t count;
  _check (api, api.GetTensorShapeElementCount (info, &count));
  void *data;
  _check (api, api.GetTensorMutableData (value, &data));
  tensor result{ std::move (desc.shape), {} };
  auto copy = [&]<typename T> ()
    {
      auto &v = result.values.emplace<std::vector<T>> (count);
      if (count)
        std::copy_n (static_cast<const T *> (data), count, v.begin ());
    };
  switch (desc.element)
    {
    case type::f16:
      {
        auto &floats = result.values.emplace<std::vector<float>> (count);
        _convert (static_cast<const std::uint16_t *> (data), floats.data (),
                  count, dt_hl_tensor_unpack_cpu);
        break;
      }
    case type::f32:
      copy.template operator()<float> ();
      break;
    case type::u8:
      copy.template operator()<std::uint8_t> ();
      break;
    case type::i8:
      copy.template operator()<std::int8_t> ();
      break;
    case type::i32:
      copy.template operator()<std::int32_t> ();
      break;
    case type::i64:
      copy.template operator()<std::int64_t> ();
      break;
    }
  return result;
}
}

struct runtime::environment
{
  // do not load vendor drivers during startup or search arbitrary module
  // directories. unloading the library would lose what it allocates once for
  // the process
  std::unique_ptr<void, int (*) (void *)> library{ nullptr, dlclose };
  const OrtApi *api;
  handle<OrtEnv> owner{ nullptr, nullptr };
  std::vector<inference_provider> providers;
  const OrtEpDevice *const *devices{};

  explicit environment (const std::filesystem::path &path)
  {
    if (!path.empty ()
        && (!path.is_absolute () || path.native ().contains ('\0')))
      throw std::invalid_argument ("expected an absolute ONNX Runtime path");
    library.reset (dlopen (path.empty () ? DT_ORT_LIBRARY : path.c_str (),
                           RTLD_NOW | RTLD_LOCAL | RTLD_NODELETE));
    if (!library)
      throw std::runtime_error (dlerror ());
    const auto entry = reinterpret_cast<decltype (&OrtGetApiBase)> (
        dlsym (library.get (), "OrtGetApiBase"));
    if (!entry)
      throw std::runtime_error (dlerror ());
    const auto *base = entry ();
    api = base->GetApi (ORT_API_VERSION);
    if (!api)
      throw std::runtime_error ("incompatible ONNX Runtime");
    OrtEnv *env;
    _check (*api, api->CreateEnv (ORT_LOGGING_LEVEL_ERROR, "darktable", &env));
    owner = handle<OrtEnv> (env, api->ReleaseEnv);
    std::size_t count;
    _check (*api, api->GetEpDevices (env, &devices, &count));
    std::map<std::string, int> indices;
    for (std::size_t i = 0; i < count; ++i)
      {
        std::string_view name (api->EpDevice_EpName (devices[i]));
        constexpr std::string_view suffix = "ExecutionProvider";
        if (name.ends_with (suffix))
          name.remove_suffix (suffix.size ());
        const std::string label (name);
        providers.push_back (
            { label, base->GetVersionString (), indices[label]++ });
      }
  }
};

struct session::model
{
  std::shared_ptr<runtime::environment> env;
  bound_model source;
  handle<OrtSession> instance;
  std::vector<port> inputs, outputs;

  model (std::shared_ptr<runtime::environment> env, bound_model source,
         const session_options &options)
      : env (std::move (env)), source (std::move (source)),
        instance (nullptr, this->env->api->ReleaseSession)
  {
    const auto &api = *this->env->api;
    const auto &available = this->env->providers;
    auto match = std::ranges::find (available, this->source.provider);
    if (match == available.end ())
      throw std::invalid_argument ("inference provider unavailable");
    if (!options.threads || options.threads > INT_MAX)
      throw std::invalid_argument ("invalid thread count");
    OrtSessionOptions *params;
    _check (api, api.CreateSessionOptions (&params));
    const handle<OrtSessionOptions> owner (params, api.ReleaseSessionOptions);
    _check (api, api.SetIntraOpNumThreads (params, int (options.threads)));
    _check (api,
            api.SetSessionGraphOptimizationLevel (
                params, options.level == optimization::full ? ORT_ENABLE_ALL
                        : options.level == optimization::basic
                            ? ORT_ENABLE_BASIC
                            : ORT_DISABLE_ALL));
    for (const auto &[key, value] : options.dimensions)
      {
        if (value <= 0 || key.empty () || key.find ('\0') != key.npos)
          throw std::invalid_argument ("invalid tensor dimension");
        _check (api, api.AddFreeDimensionOverrideByName (params, key.c_str (),
                                                         value));
      }
    if (match->name != "CPU")
      {
        _check (api, api.SessionOptionsAppendExecutionProvider_V2 (
                         params, this->env->owner.get (),
                         this->env->devices + (match - available.begin ()), 1,
                         nullptr, nullptr, 0));
        _check (api, api.AddSessionConfigEntry (
                         params, "session.disable_cpu_ep_fallback", "1"));
      }
    std::vector<const char *> names;
    std::vector<char *> contents;
    std::vector<std::size_t> sizes;
    for (const auto &[name, file] : this->source.files)
      {
        names.push_back (name.c_str ());
        contents.push_back (reinterpret_cast<char *> (
            const_cast<std::uint8_t *> (file.bytes ().data ())));
        sizes.push_back (file.bytes ().size ());
      }
    if (!names.empty ())
      _check (api, api.AddExternalInitializersFromFilesInMemory (
                       params, names.data (), contents.data (), sizes.data (),
                       names.size ()));
    auto graph = this->source.graph.bytes ();
    OrtSession *value;
    _check (api,
            api.CreateSessionFromArray (this->env->owner.get (), graph.data (),
                                        graph.size (), params, &value));
    instance.reset (value);
    inputs = _ports (api, value, true);
    outputs = _ports (api, value, false);
  }
};

runtime::runtime (const std::filesystem::path &path)
    : env (std::make_shared<environment> (path))
{
}
bool
inference_available ()
{
  return true;
}
std::span<const inference_provider>
runtime::providers () const
{
  return env->providers;
}

session
runtime::load (bound_model model, const session_options &options) const
{
  return session (
      std::make_shared<session::model> (env, std::move (model), options));
}

std::span<const port>
session::inputs () const
{
  return data->inputs;
}
std::span<const port>
session::outputs () const
{
  return data->outputs;
}

std::vector<tensor>
session::run (std::span<const tensor> values, std::stop_token stop) const
{
  check_canceled (stop);
  if (values.size () != inputs ().size ())
    throw std::invalid_argument ("incorrect input count");
  const auto &api = *data->env->api;
  OrtMemoryInfo *memory;
  _check (api, api.CreateCpuMemoryInfo (OrtArenaAllocator, OrtMemTypeDefault,
                                        &memory));
  const handle<OrtMemoryInfo> allocator (memory, api.ReleaseMemoryInfo);
  std::vector<const char *> in, out;
  std::vector<std::vector<std::uint16_t>> half (values.size ());
  std::vector<handle<OrtValue>> storage;
  std::vector<const OrtValue *> tensors;
  for (std::size_t i = 0; i < values.size (); ++i)
    {
      in.push_back (inputs ()[i].name.c_str ());
      storage.push_back (
          _input (api, memory, inputs ()[i], values[i], half[i]));
      tensors.push_back (storage.back ().get ());
    }
  for (auto &p : outputs ())
    out.push_back (p.name.c_str ());
  std::vector<OrtValue *> raw (out.size ());
  auto release = [&] (auto *items)
    {
      for (auto *value : *items)
        if (value)
          api.ReleaseValue (value);
    };
  const std::unique_ptr<decltype (raw), decltype (release)> owner (&raw,
                                                                   release);
  OrtRunOptions *options;
  _check (api, api.CreateRunOptions (&options));
  const handle<OrtRunOptions> run (options, api.ReleaseRunOptions);
  std::stop_callback cancel (stop,
                             [&]
                               {
                                 if (auto *error
                                     = api.RunOptionsSetTerminate (options))
                                   api.ReleaseStatus (error);
                               });
  auto *error
      = api.Run (data->instance.get (), options, in.data (), tensors.data (),
                 in.size (), out.data (), out.size (), raw.data ());
  if (stop.stop_requested ())
    {
      if (error)
        api.ReleaseStatus (error);
      throw job_canceled{};
    }
  _check (api, error);
  std::vector<tensor> result;
  for (auto *item : raw)
    result.push_back (_output (api, item));
  check_canceled (stop);
  return result;
}

#else

runtime::runtime (const std::filesystem::path &) {}
bool
inference_available ()
{
  return false;
}
std::span<const inference_provider>
runtime::providers () const
{
  return {};
}
session
runtime::load (bound_model, const session_options &) const
{
  throw std::runtime_error ("inference support not built");
}
std::span<const port>
session::inputs () const
{
  return {};
}
std::span<const port>
session::outputs () const
{
  return {};
}
std::vector<tensor>
session::run (std::span<const tensor>, std::stop_token) const
{
  throw std::runtime_error ("inference support not built");
}
#endif
}
