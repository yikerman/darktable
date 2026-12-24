/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "imageio/edited_export.h"
#include "imageio/input.h"
#include "develop/render/frame_output.h"
#include "dt_hl_pack_u8_cpu.h"
#include "dt_hl_pack_u16_cpu.h"

#include <fcntl.h>
#include <lcms2.h>
#include <tiffio.h>
#include <unistd.h>

#include <cerrno>
#include <system_error>

namespace dt
{
namespace
{
struct temporary
{
  std::string path;
  int fd;

  explicit temporary(const std::filesystem::path &directory)
    : path((directory / ".darktable-XXXXXX").string()), fd(mkstemp(path.data()))
  {
    if(fd < 0) throw std::system_error(errno, std::generic_category());
  }

  ~temporary()
  {
    close(fd);
    if(!path.empty()) unlink(path.c_str());
  }

  temporary(const temporary &) = delete;
};

pinned_asset _icc(const bound_target &target)
{
  if(target.profile) return *target.profile;
  if(target.settings.type != DT_COLORSPACE_SRGB) return linear_icc(target.settings.type);
  std::unique_ptr<void, decltype(&cmsCloseProfile)> profile(cmsCreate_sRGBProfile(), cmsCloseProfile);
  cmsUInt32Number n = 0;
  if(!profile || !cmsSaveProfileToMem(profile.get(), nullptr, &n))
    throw std::runtime_error("cannot create sRGB profile");
  std::vector<std::uint8_t> data(n);
  if(!cmsSaveProfileToMem(profile.get(), data.data(), &n))
    throw std::runtime_error("cannot encode sRGB profile");
  return pinned_asset(data);
}

template<typename T>
sample_buffer<T> _pack(const image_buffer &image, dither mode, auto kernel)
{
  auto packed = sample_buffer<T>::allocate(image.bounds(), image.format(), image.grid());
  if(kernel(image.raw(), mode == dither::automatic, packed.raw()))
    throw std::runtime_error("quantization failed");
  return packed;
}

template<typename T>
void _write_tiff(int fd, const sample_buffer<T> &pixels, const pinned_asset &profile,
                 const export_output &output, std::stop_token stop)
{
  const int copy = dup(fd);
  if(copy < 0) throw std::system_error(errno, std::generic_category());
  std::unique_ptr<TIFF, decltype(&TIFFClose)> t(TIFFFdOpen(copy, "output", "w"), TIFFClose);
  if(!t)
  {
    close(copy);
    throw std::runtime_error("cannot open TIFF");
  }
  const auto tag = [&](ttag_t id, auto... args) {
    if(!TIFFSetField(t.get(), id, args...)) throw std::runtime_error("cannot set TIFF field");
  };
  const auto r = pixels.bounds();
  tag(TIFFTAG_IMAGEWIDTH, r.width);
  tag(TIFFTAG_IMAGELENGTH, r.height);
  tag(TIFFTAG_BITSPERSAMPLE, int(sizeof(T) * 8));
  tag(TIFFTAG_SAMPLEFORMAT, std::is_same_v<T, float> ? SAMPLEFORMAT_IEEEFP : SAMPLEFORMAT_UINT);
  tag(TIFFTAG_SAMPLESPERPIXEL, 4);
  tag(TIFFTAG_PHOTOMETRIC, PHOTOMETRIC_RGB);
  tag(TIFFTAG_PLANARCONFIG, PLANARCONFIG_CONTIG);
  tag(TIFFTAG_ORIENTATION, ORIENTATION_TOPLEFT);
  tag(TIFFTAG_ROWSPERSTRIP, TIFFDefaultStripSize(t.get(), 0));
  std::uint16_t alpha = EXTRASAMPLE_UNASSALPHA;
  tag(TIFFTAG_EXTRASAMPLES, 1, &alpha);
  tag(TIFFTAG_ICCPROFILE, std::uint32_t(profile.bytes().size()), profile.bytes().data());
  tag(TIFFTAG_SOFTWARE, "darktable");
  static const std::map<std::string, ttag_t> fields{
    {"artist", TIFFTAG_ARTIST}, {"title", TIFFTAG_DOCUMENTNAME},
    {"description", TIFFTAG_IMAGEDESCRIPTION}, {"copyright", TIFFTAG_COPYRIGHT}
  };
  for(const auto &[key, value] : output.metadata)
  {
    if(!fields.contains(key) || value.find('\0') != std::string::npos)
      throw std::invalid_argument("unsupported TIFF metadata field");
    tag(fields.at(key), value.c_str());
  }
  for(int y = 0; y < r.height; ++y)
  {
    check_canceled(stop);
    auto *row = pixels.raw()->host + std::size_t(y) * pixels.row_stride() * sizeof(T);
    if(TIFFWriteScanline(t.get(), row, y) < 0) throw std::runtime_error("cannot write TIFF row");
  }
  if(!TIFFWriteDirectory(t.get()) || !TIFFFlush(t.get())) throw std::runtime_error("cannot finish TIFF");
}

void _encode(int fd, const pinned_export &job, const decoded_image *input, std::stop_token stop)
{
  const auto &request = *job.request;
  const auto &options = request.options;
  if(job.output.format != export_format::tiff || options.quality != render_quality::full
     || options.format != sample_format{color_model::rgb, channel_role::alpha})
    throw std::invalid_argument("unsupported TIFF output");
  const auto &image = *request.closure.root;
  std::optional<decoded_image> decoded;
  if(!input) input = &decoded.emplace(decode_source(request.original(), decode_quality::full, image.working));
  if(input->source != image.source || input->facts.working != image.working
     || input->facts.quality != decode_quality::full)
    throw std::invalid_argument("decoded image does not match export request");
  check_canceled(stop);
  auto evaluated = evaluate_cpu(prepare_render(job.request), {input->source, input->rgb()});
  auto pixels = encode_frame(make_frame(request, evaluated));
  const auto icc = _icc(request.delivery);
  check_canceled(stop);
  switch(options.depth)
  {
    case precision::f32: _write_tiff(fd, pixels, icc, job.output, stop); break;
    case precision::u8:
      _write_tiff(fd, _pack<std::uint8_t>(pixels, options.dithering, dt_hl_pack_u8_cpu),
                  icc, job.output, stop);
      break;
    case precision::u16:
      _write_tiff(fd, _pack<std::uint16_t>(pixels, options.dithering, dt_hl_pack_u16_cpu),
                  icc, job.output, stop);
      break;
  }
}
}

file_result reconcile_file(const std::filesystem::path &path, file_result result)
{
  if(result.status != file_status::unknown || !result.content) return result;
  const auto bytes = pinned_source::read(path);
  if(bytes && bytes->id() == result.content) return {file_status::delivered, result.content};
  return result;
}

static file_result _deliver(const pinned_export &job, const decoded_image *input, std::stop_token stop)
{
  const auto &path = job.output.path;
  check_canceled(stop);
  try
  {
    const auto parent = path.parent_path();
    temporary temp(parent);
    _encode(temp.fd, job, input, stop);
    if(fsync(temp.fd)) throw std::system_error(errno, std::generic_category());
    const auto bytes = pinned_source::read(temp.path);
    if(!bytes) throw std::runtime_error("cannot verify encoded file");
    const bool replace = job.output.collision == collision_policy::replace;
    if(replace && std::filesystem::exists(path))
    {
      if(!std::filesystem::is_regular_file(path)) throw std::invalid_argument("expected a regular file");
      const auto existing = pinned_source::read(path);
      if(!existing || job.request->closure.resources.originals.contains(existing->id()))
        throw std::invalid_argument("cannot replace an original or unreadable file");
    }

    file_result delivered{file_status::delivered, bytes->id(), "directory sync failed"};
    // rename publishes the file. once it succeeds, cancellation cannot undo delivery.
    check_canceled(stop);
    if(renameat2(AT_FDCWD, temp.path.c_str(), AT_FDCWD, path.c_str(), replace ? 0 : RENAME_NOREPLACE))
    {
      const int error = errno;
      if(error == EEXIST) return {file_status::skipped};
      const auto state = (error == EIO || error == ESTALE || error == ETIMEDOUT) ? file_status::unknown : file_status::failed;
      return {state, bytes->id(), std::generic_category().message(error)};
    }
    temp.path.clear();
    const int directory = open(parent.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    const bool durable = directory >= 0 && fsync(directory) == 0;
    if(directory >= 0) close(directory);
    if(durable) delivered.message.clear();
    return delivered;
  }
  catch(const job_canceled &) { throw; }
  catch(const std::exception &error) { return {file_status::failed, {}, error.what()}; }
}

file_result deliver_file(const pinned_export &job, std::stop_token stop)
{
  return _deliver(job, nullptr, stop);
}

file_result deliver_decoded(const pinned_export &job, const decoded_image &input, std::stop_token stop)
{
  return _deliver(job, &input, stop);
}
}
