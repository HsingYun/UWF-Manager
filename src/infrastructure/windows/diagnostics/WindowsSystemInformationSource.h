// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#pragma once

#include "application/diagnostics/contracts/SystemInformationSource.h"

namespace uwf::windows {
class WindowsSystemInformationSource final : public app::SystemInformationSource {
 public:
  [[nodiscard]] uint32_t totalRamMb() const override;
  [[nodiscard]] QString systemDriveLetter() const override;
  [[nodiscard]] const app::WindowsVersionInfo& windowsVersion() const override;
  [[nodiscard]] app::SystemHardwareInfo hardware(std::stop_token stop = {}) const override;
  [[nodiscard]] app::SystemDiagnosticFacts diagnostics() const override;
};
}  // namespace uwf::windows
