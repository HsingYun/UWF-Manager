// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#include "infrastructure/windows/process/ProcessBootstrap.h"

// Shell API declarations require the Win32 types first.
// clang-format off
#include <windows.h>
#include <shellapi.h>
// clang-format on

#include <memory>
#include <system_error>
#include <utility>

#include "infrastructure/windows/resources/ComApartment.h"

namespace uwf::windows {

void restrictDllSearchPath() {
  // Release builds restrict static imports with /DEPENDENTLOADFLAG:0x800.
  // Restrict subsequent default DLL searches to System32; packaged builds are self-contained.
  if (!SetDefaultDllDirectories(LOAD_LIBRARY_SEARCH_SYSTEM32)) {
    throw std::system_error(static_cast<int>(GetLastError()), std::system_category(), "restrict process DLL search path");
  }
}

void initializeProcessComSecurity() noexcept {
  // Configure process-wide COM security before Qt initializes OLE/STA so WMI
  // calls never inherit an incompatible implicit default security blanket.
  const ScopedComApartment apartment(ComApartmentMode::Multithreaded);
  static_cast<void>(initializeDefaultComSecurity());
}

QStringList nativeStartupArguments() {
  int count = 0;
  const auto release = [](wchar_t** arguments) { LocalFree(arguments); };
  const std::unique_ptr<wchar_t*, decltype(release)> native(CommandLineToArgvW(GetCommandLineW(), &count), release);
  if (!native) throw std::system_error(static_cast<int>(GetLastError()), std::system_category(), "Read native command-line arguments");
  QStringList arguments;
  arguments.reserve(count);
  for (int index = 0; index < count; ++index) {
    auto value = QString::fromWCharArray(native.get()[index]);
    arguments.append(std::move(value));
  }
  return arguments;
}

void showFatalStartupError(const QString& title, const QString& message) noexcept {
  try {
    MessageBoxW(nullptr, message.toStdWString().c_str(), title.toStdWString().c_str(), MB_OK | MB_ICONERROR);
  } catch (...) {
  }
}

}  // namespace uwf::windows
