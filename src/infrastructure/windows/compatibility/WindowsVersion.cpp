// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#include "infrastructure/windows/compatibility/WindowsVersion.h"

#include <algorithm>
#include <exception>
#include <functional>
#include <string_view>
#include <utility>

#include "foundation/logging/Log.h"
#include "foundation/text/StringUtil.h"
#include "infrastructure/windows/compatibility/NativeWindowsVersion.h"
#include "infrastructure/windows/compatibility/WindowsCompatibility.h"
#include "infrastructure/windows/registry/RegistryKey.h"

namespace uwf::windows {

namespace {

constexpr app::WindowsFamily classifyFamily(const std::uint32_t major, const std::uint32_t build, const bool workstation) {
  if (!workstation) return app::WindowsFamily::WindowsServer;
  if (major != 10) return app::WindowsFamily::Unknown;
  return build >= static_cast<std::uint32_t>(windows::kWindows11MinBuildNumber) ? app::WindowsFamily::Windows11 : app::WindowsFamily::Windows10;
}

static_assert(classifyFamily(10, 19045, true) == app::WindowsFamily::Windows10);
static_assert(classifyFamily(10, 22000, true) == app::WindowsFamily::Windows11);
static_assert(classifyFamily(10, 28000, true) == app::WindowsFamily::Windows11);
static_assert(classifyFamily(10, 26100, false) == app::WindowsFamily::WindowsServer);
static_assert(classifyFamily(11, 30000, true) == app::WindowsFamily::Unknown);

bool isLtscEdition(const std::string& editionId) {
  const std::string normalized = toLowerAscii(editionId);
  return std::ranges::any_of(windows::kLtscEditionIds, [&normalized](const std::string_view id) { return normalized == id; });
}

std::string correctedProductName(std::string productName, const app::WindowsFamily family) {
  if (productName.empty()) {
    switch (family) {
      case app::WindowsFamily::Windows10:
        return "Windows 10";
      case app::WindowsFamily::Windows11:
        return "Windows 11";
      case app::WindowsFamily::WindowsServer:
        return "Windows Server";
      case app::WindowsFamily::Unknown:
        return "Windows";
    }
  }
  if (family != app::WindowsFamily::Windows11) return productName;
  const auto pos = productName.find(windows::kProductNameWin10Token);
  if (pos != std::string::npos) productName.replace(pos, windows::kProductNameWin10Token.size(), windows::kProductNameWin11Token);
  return productName;
}

template <typename T, typename Read>
T readVersionMetadata(const std::string_view valueName, T fallback, Read&& read) {
  try {
    auto value = std::invoke(std::forward<Read>(read));
    return value ? std::move(*value) : fallback;
  } catch (const std::exception& error) {
    // Registry display and edition metadata is optional; preserve the native
    // version observation if it cannot be read.
    UWF_LOG_W("system") << "Windows version metadata unavailable: value=" << valueName << " error=" << error.what();
    return fallback;
  }
}

app::WindowsVersionInfo queryWindowsVersion() {
  app::WindowsVersionInfo result;

  const auto& native = nativeWindowsVersion();
  if (native.observed) {
    result.family = classifyFamily(native.major, native.build, native.workstation);
    result.major = native.major;
    result.minor = native.minor;
    result.build = native.build;
  }

  constexpr std::string_view kCurrentVersion = windows::kRegPathWindowsCurrentVersion;
  result.revision = native.revision;
  result.editionId = readVersionMetadata("EditionID", std::string{}, [=] { return regkey::readString(kCurrentVersion, "EditionID"); });
  result.productName = correctedProductName(
      readVersionMetadata("ProductName", std::string{}, [=] { return regkey::readString(kCurrentVersion, "ProductName"); }), result.family);
  result.displayVersion = readVersionMetadata("DisplayVersion", std::string{}, [=] { return regkey::readString(kCurrentVersion, "DisplayVersion"); });
  if (result.displayVersion.empty()) {
    result.displayVersion = readVersionMetadata("ReleaseId", std::string{}, [=] { return regkey::readString(kCurrentVersion, "ReleaseId"); });
  }
  result.longTermServicing = isLtscEdition(result.editionId);
  return result;
}

}  // namespace

const app::WindowsVersionInfo& windowsVersionInfo() {
  static const app::WindowsVersionInfo version = queryWindowsVersion();
  return version;
}

}  // namespace uwf::windows
