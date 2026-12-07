// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#include "infrastructure/windows/process/UiElevation.h"

// Shell API declarations require the Win32 types first.
// clang-format off
#include <windows.h>
#include <shellapi.h>
// clang-format on

#include <cstdlib>
#include <filesystem>

#include "foundation/logging/Log.h"
#include "infrastructure/windows/errors/WindowsSystemError.h"
#include "infrastructure/windows/resources/ComApartment.h"
#include "infrastructure/windows/resources/UniqueHandle.h"
#include "infrastructure/windows/security/ExecutableIdentity.h"

namespace uwf::windows {

int relaunchUiElevated(const bool quiet) {
  const ScopedComApartment apartment(ComApartmentMode::SingleThreaded);
  const auto image = currentExecutablePath();
  const auto directory = std::filesystem::path(image).parent_path().native();
  SHELLEXECUTEINFOW launch{};
  launch.cbSize = sizeof(launch);
  launch.fMask = SEE_MASK_NOCLOSEPROCESS | SEE_MASK_NOASYNC | SEE_MASK_FLAG_NO_UI;
  launch.lpVerb = L"runas";
  launch.lpFile = image.c_str();
  launch.lpParameters = quiet ? L"--quiet" : nullptr;
  launch.lpDirectory = directory.empty() ? nullptr : directory.c_str();
  launch.nShow = SW_SHOWNORMAL;
  if (!ShellExecuteExW(&launch)) {
    const auto error = GetLastError();
    if (error == ERROR_CANCELLED) {
      UWF_LOG_I("main") << "UI elevation canceled";
      return EXIT_FAILURE;
    }
    throw WindowsSystemError(error, "launch elevated UI process");
  }
  const UniqueHandle process(launch.hProcess);
  UWF_LOG_I("main") << "elevated UI process launched: mode=" << (quiet ? "quiet" : "interactive");
  return EXIT_SUCCESS;
}
}  // namespace uwf::windows
