/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#define NOMINMAX
#include "ui/platform/display.hpp"

#include <windows.h>

#include <dxgi1_6.h>
#include <gdk/win32/gdkwin32.h>
#include <icm.h>

#include <filesystem>
#include <string_view>
#include <utility>
#include <vector>

namespace dt::platform
{
namespace
{
struct release
{
  void
  operator() (auto *object) const noexcept
  {
    object->Release ();
  }
};

std::optional<DXGI_OUTPUT_DESC1>
_output (HMONITOR monitor)
{
  std::unique_ptr<IDXGIFactory1, release> factory;
  if (FAILED (CreateDXGIFactory1 (IID_IDXGIFactory1,
                                  std::out_ptr<void *> (factory))))
    return {};
  std::unique_ptr<IDXGIAdapter1, release> adapter;
  for (UINT i = 0;
       SUCCEEDED (factory->EnumAdapters1 (i, std::out_ptr (adapter))); ++i)
    {
      std::unique_ptr<IDXGIOutput, release> output;
      for (UINT j = 0;
           SUCCEEDED (adapter->EnumOutputs (j, std::out_ptr (output))); ++j)
        {
          std::unique_ptr<IDXGIOutput6, release> panel;
          DXGI_OUTPUT_DESC1 desc{};
          if (SUCCEEDED (output->QueryInterface (IID_IDXGIOutput6,
                                                 std::out_ptr<void *> (panel)))
              && SUCCEEDED (panel->GetDesc1 (&desc))
              && desc.Monitor == monitor)
            return desc;
        }
    }
  return {};
}

std::optional<managed>
_advanced_color (HMONITOR monitor, std::wstring_view device)
{
  UINT32 paths = 0, modes = 0;
  if (GetDisplayConfigBufferSizes (QDC_ONLY_ACTIVE_PATHS, &paths, &modes)
      != ERROR_SUCCESS)
    return {};
  std::vector<DISPLAYCONFIG_PATH_INFO> active (paths);
  std::vector<DISPLAYCONFIG_MODE_INFO> info (modes);
  if (QueryDisplayConfig (QDC_ONLY_ACTIVE_PATHS, &paths, active.data (),
                          &modes, info.data (), nullptr)
      != ERROR_SUCCESS)
    return {};
  active.resize (paths);
  for (const auto &path : active)
    {
      DISPLAYCONFIG_SOURCE_DEVICE_NAME name{};
      name.header = { DISPLAYCONFIG_DEVICE_INFO_GET_SOURCE_NAME, sizeof (name),
                      path.sourceInfo.adapterId, path.sourceInfo.id };
      if (DisplayConfigGetDeviceInfo (&name.header) != ERROR_SUCCESS
          || device != name.viewGdiDeviceName)
        continue;
      const auto &target = path.targetInfo;
      DISPLAYCONFIG_GET_ADVANCED_COLOR_INFO color{};
      color.header = { DISPLAYCONFIG_DEVICE_INFO_GET_ADVANCED_COLOR_INFO,
                       sizeof (color), target.adapterId, target.id };
      if (DisplayConfigGetDeviceInfo (&color.header) != ERROR_SUCCESS
          || !color.advancedColorEnabled)
        continue;
      managed result{};
      if (const auto panel = _output (monitor))
        {
          result.gamut
              = display_gamut{ panel->RedPrimary[0],   panel->RedPrimary[1],
                               panel->GreenPrimary[0], panel->GreenPrimary[1],
                               panel->BluePrimary[0],  panel->BluePrimary[1],
                               panel->WhitePoint[0],   panel->WhitePoint[1] };
          DISPLAYCONFIG_SDR_WHITE_LEVEL white{};
          white.header = { DISPLAYCONFIG_DEVICE_INFO_GET_SDR_WHITE_LEVEL,
                           sizeof (white), target.adapterId, target.id };
          if (panel->ColorSpace == DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020
              && DisplayConfigGetDeviceInfo (&white.header) == ERROR_SUCCESS
              && white.SDRWhiteLevel)
            result.headroom
                = panel->MaxLuminance / (80. * white.SDRWhiteLevel / 1000.);
        }
      return result;
    }
  return {};
}

monitor_icc
_profile (const wchar_t *device)
{
  DISPLAY_DEVICEW display{};
  display.cb = sizeof (display);
  if (!EnumDisplayDevicesW (device, 0, &display, 0))
    return {};
  BOOL per_user = FALSE;
  constexpr DWORD monitor_class = 0x6D6E7472; // 'mntr'
  const auto scope
      = WcsGetUsePerUserProfiles (display.DeviceKey, monitor_class, &per_user)
                && per_user
            ? WCS_PROFILE_MANAGEMENT_SCOPE_CURRENT_USER
            : WCS_PROFILE_MANAGEMENT_SCOPE_SYSTEM_WIDE;
  DWORD size = 0;
  if (!WcsGetDefaultColorProfileSize (scope, display.DeviceKey, CPT_ICC,
                                      CPST_NONE, 0, &size)
      || !size)
    return {};
  std::vector<wchar_t> name (size / sizeof (wchar_t) + 1);
  if (!WcsGetDefaultColorProfile (scope, display.DeviceKey, CPT_ICC, CPST_NONE,
                                  0, size, name.data ()))
    return {};
  std::filesystem::path path (name.data ());
  if (path.is_relative ())
    {
      std::array<wchar_t, MAX_PATH> directory{};
      DWORD length = sizeof (directory);
      if (!GetColorDirectoryW (nullptr, directory.data (), &length))
        return {};
      path = std::filesystem::path (directory.data ()) / path;
    }
  if (auto bytes = pinned_asset::read (path))
    return monitor_profile (std::move (*bytes));
  return {};
}

observation
_query (HWND window)
{
  auto monitor = MonitorFromWindow (window, MONITOR_DEFAULTTONEAREST);
  MONITORINFOEXW info{};
  info.cbSize = sizeof (info);
  if (!GetMonitorInfoW (monitor, &info))
    return {};
  if (auto advanced = _advanced_color (monitor, info.szDevice))
    return *advanced;
  return _profile (info.szDevice);
}
}

observer
observe (GdkSurface *surface, report publish)
{
  // querying a child can create a native window and steal focus
  HWND window = gdk_win32_surface_get_handle (surface);
  return [window, publish = std::move (publish),
          pending = lookup{}] (display_profile_source) mutable
    {
      pending.start ([window] (GCancellable *) { return _query (window); },
                     publish);
    };
}
}
