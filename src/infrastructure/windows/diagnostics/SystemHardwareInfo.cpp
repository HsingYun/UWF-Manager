// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#include "infrastructure/windows/diagnostics/SystemHardwareInfo.h"

#include <dxgi1_2.h>
#include <windows.h>

#include <limits>
#include <optional>
#include <string>

#include "foundation/logging/Log.h"
#include "infrastructure/windows/management/ManagementMta.h"
#include "infrastructure/windows/management/wmi/WmiException.h"
#include "infrastructure/windows/management/wmi/WmiRowUtil.h"
#include "infrastructure/windows/management/wmi/WmiRuntime.h"
#include "infrastructure/windows/registry/RegistryKey.h"
#include "infrastructure/windows/resources/ComPtr.h"
#include "infrastructure/windows/text/UnicodeConversion.h"

namespace uwf::windows {

namespace {

std::uint64_t visibleMemoryBytes() {
  MEMORYSTATUSEX memory{};
  memory.dwLength = sizeof(memory);
  return GlobalMemoryStatusEx(&memory) ? memory.ullTotalPhys : 0;
}

std::optional<std::uint32_t> readNullableUInt(const windows::wmi::WmiRow& row, const char* field) {
  const auto it = row.find(field);
  if (it == row.end()) throw windows::wmi::WmiDecodeError("decode physical memory information", std::string("field '") + field + "' is missing");
  if (!it->second.isValid()) return std::nullopt;
  return windows::wmi::row::requireUInt(row, field);
}

std::string cpuModel() {
  try {
    return regkey::readString(R"(HKEY_LOCAL_MACHINE\HARDWARE\DESCRIPTION\System\CentralProcessor\0)", "ProcessorNameString").value_or(std::string{});
  } catch (const std::exception& error) {
    UWF_LOG_D("hardware") << "CPU model unavailable: error=" << error.what();
    return {};
  }
}

std::wstring primaryDisplayDeviceName() {
  const HMONITOR monitor = MonitorFromPoint(POINT{0, 0}, MONITOR_DEFAULTTOPRIMARY);
  MONITORINFOEXW info{};
  info.cbSize = sizeof(info);
  if (!monitor || !GetMonitorInfoW(monitor, &info)) return {};
  return info.szDevice;
}

app::GraphicsAdapterInfo fallbackGraphicsAdapter(const std::wstring& primaryDeviceName) {
  DISPLAY_DEVICEW device{};
  device.cb = sizeof(device);
  app::GraphicsAdapterInfo firstAttached;
  for (DWORD index = 0; EnumDisplayDevicesW(nullptr, index, &device, 0); ++index) {
    if ((device.StateFlags & DISPLAY_DEVICE_ATTACHED_TO_DESKTOP) != 0) {
      app::GraphicsAdapterInfo candidate{wideToUtf8(device.DeviceString), 0};
      if (firstAttached.name.empty()) firstAttached = candidate;
      if (!primaryDeviceName.empty() && primaryDeviceName == device.DeviceName) return candidate;
    }
    device = {};
    device.cb = sizeof(device);
  }
  return firstAttached;
}

bool adapterDrivesDisplay(IDXGIAdapter1* adapter, const std::wstring& displayDeviceName) {
  if (!adapter || displayDeviceName.empty()) return false;
  for (UINT index = 0;; ++index) {
    windows::ComPtr<IDXGIOutput> output;
    const HRESULT enumerateResult = adapter->EnumOutputs(index, output.put());
    if (enumerateResult == DXGI_ERROR_NOT_FOUND) break;
    if (FAILED(enumerateResult)) break;

    DXGI_OUTPUT_DESC description{};
    if (SUCCEEDED(output->GetDesc(&description)) && description.AttachedToDesktop && displayDeviceName == description.DeviceName) return true;
  }
  return false;
}

app::GraphicsAdapterInfo graphicsAdapter() {
  const std::wstring primaryDeviceName = primaryDisplayDeviceName();
  windows::ComPtr<IDXGIFactory1> factory;
  if (FAILED(CreateDXGIFactory1(IID_IDXGIFactory1, factory.putVoid()))) return fallbackGraphicsAdapter(primaryDeviceName);

  std::optional<app::GraphicsAdapterInfo> firstHardware;
  for (UINT index = 0;; ++index) {
    windows::ComPtr<IDXGIAdapter1> adapter;
    const HRESULT enumerateResult = factory->EnumAdapters1(index, adapter.put());
    if (enumerateResult == DXGI_ERROR_NOT_FOUND) break;
    if (FAILED(enumerateResult)) break;

    DXGI_ADAPTER_DESC1 description{};
    if (FAILED(adapter->GetDesc1(&description)) || (description.Flags & static_cast<UINT>(DXGI_ADAPTER_FLAG_SOFTWARE | DXGI_ADAPTER_FLAG_REMOTE)) != 0) {
      continue;
    }

    app::GraphicsAdapterInfo info{wideToUtf8(description.Description), static_cast<std::uint64_t>(description.DedicatedVideoMemory)};
    if (!firstHardware) firstHardware = info;
    if (adapterDrivesDisplay(adapter.get(), primaryDeviceName)) return info;
  }
  if (auto displayFallback = fallbackGraphicsAdapter(primaryDeviceName); !displayFallback.name.empty()) return displayFallback;
  return firstHardware.value_or(app::GraphicsAdapterInfo{});
}

void queryPhysicalMemoryInfo(app::SystemHardwareInfo& info, const std::stop_token stop) {
  if (stop.stop_requested()) return;
  std::optional<std::vector<windows::wmi::WmiRow>> modules;
  std::optional<std::vector<windows::wmi::WmiRow>> arrays;
  try {
    managementMtaExecutor()->invoke([&] {
      if (stop.stop_requested()) return;
      auto& session = wmi::cimv2WmiSession();
      try {
        modules = session.query("SELECT Capacity, ConfiguredClockSpeed, SMBIOSMemoryType FROM Win32_PhysicalMemory", stop);
      } catch (const std::exception& error) {
        UWF_LOG_D("hardware") << "memory module information unavailable: error=" << error.what();
      }
      if (stop.stop_requested()) return;
      try {
        arrays = session.query("SELECT MemoryDevices FROM Win32_PhysicalMemoryArray WHERE Use = 3", stop);
      } catch (const std::exception& error) {
        UWF_LOG_D("hardware") << "memory slot information unavailable: error=" << error.what();
      }
    });
  } catch (const std::exception& error) {
    UWF_LOG_D("hardware") << "physical memory WMI queries unavailable: error=" << error.what();
    return;
  }

  if (modules) {
    try {
      std::vector<app::PhysicalMemoryModuleInfo> decodedModules;
      decodedModules.reserve(modules->size());
      for (const windows::wmi::WmiRow& row : *modules) {
        const auto capacity = windows::wmi::row::requireUInt64(row, "Capacity");
        const auto speed = readNullableUInt(row, "ConfiguredClockSpeed");
        const auto type = readNullableUInt(row, "SMBIOSMemoryType");
        app::PhysicalMemoryModuleInfo module;
        module.capacityBytes = capacity;
        // Modern DDR SMBIOS data reports transfer rate despite the WMI field's
        // ConfiguredClockSpeed name; presentation uses MT/s.
        module.configuredSpeedMtPerSecond = speed.value_or(0);
        module.memoryType = static_cast<app::SmbiosMemoryType>(type.value_or(0));
        if (module.capacityBytes != 0) decodedModules.push_back(module);
      }
      // Publish only a completely decoded module inventory.
      info.memoryModules = std::move(decodedModules);
    } catch (const std::exception& error) {
      UWF_LOG_D("hardware") << "memory module information unavailable: error=" << error.what();
    }
  }

  if (arrays) {
    try {
      std::uint64_t totalSlots = 0;
      bool allSlotCountsKnown = !arrays->empty();
      for (const windows::wmi::WmiRow& row : *arrays) {
        const auto slots = readNullableUInt(row, "MemoryDevices");
        if (!slots) {
          allSlotCountsKnown = false;
          continue;
        }
        if (totalSlots > std::numeric_limits<std::uint32_t>::max() - *slots) {
          throw windows::wmi::WmiDecodeError("decode physical memory information", "slot count overflow");
        }
        totalSlots += *slots;
      }
      if (allSlotCountsKnown) info.totalMemorySlots = static_cast<std::uint32_t>(totalSlots);
    } catch (const std::exception& error) {
      UWF_LOG_D("hardware") << "memory slot information unavailable: error=" << error.what();
    }
  }
}

}  // namespace

uint32_t systemTotalRamMb() { return static_cast<uint32_t>(visibleMemoryBytes() / (1024ULL * 1024ULL)); }

app::SystemHardwareInfo systemHardwareInfo(const std::stop_token stop) {
  app::SystemHardwareInfo info;
  info.cpuModel = cpuModel();
  if (!stop.stop_requested()) {
    try {
      info.graphicsAdapter = graphicsAdapter();
    } catch (const std::exception& error) {
      UWF_LOG_D("hardware") << "graphics adapter information unavailable: error=" << error.what();
    }
  }
  queryPhysicalMemoryInfo(info, stop);
  std::uint64_t installedMemoryBytes = 0;
  bool installedMemoryOverflow = false;
  if (info.memoryModules) {
    for (const app::PhysicalMemoryModuleInfo& module : *info.memoryModules) {
      if (module.capacityBytes > std::numeric_limits<std::uint64_t>::max() - installedMemoryBytes) {
        installedMemoryOverflow = true;
        break;
      }
      installedMemoryBytes += module.capacityBytes;
    }
  }
  const std::uint64_t visibleBytes = visibleMemoryBytes();
  info.visibleMemoryBytes = visibleBytes;
  info.totalMemoryBytes = !installedMemoryOverflow && installedMemoryBytes != 0 ? installedMemoryBytes : visibleBytes;
  return info;
}

}  // namespace uwf::windows
