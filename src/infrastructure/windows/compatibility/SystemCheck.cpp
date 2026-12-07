// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#include "infrastructure/windows/compatibility/SystemCheck.h"

#include <string>

#include "foundation/text/StringUtil.h"
#include "infrastructure/windows/compatibility/WindowsCompatibility.h"
#include "infrastructure/windows/compatibility/WindowsVersion.h"

namespace uwf::windows {

namespace {

bool editionSupported(const std::string& editionId) {
  const std::string e = toLowerAscii(editionId);
  if (e.empty()) return false;
  if (e.find("enterprise") != std::string::npos) return true;
  // Match Education / EducationN without accepting ProfessionalEducation (Pro SKU lacks UWF).
  return e.starts_with("education");
}

bool windowsFamilySupported(const app::WindowsFamily family) { return family == app::WindowsFamily::Windows10 || family == app::WindowsFamily::Windows11; }

}  // namespace

SystemCheckResult runSystemChecks() {
  SystemCheckResult r;
  const app::WindowsVersionInfo& version = windowsVersionInfo();
  r.editionId = version.editionId;
  r.productName = version.productName;

  if (!windowsFamilySupported(version.family) || !editionSupported(r.editionId)) {
    r.status = CheckStatus::UnsupportedSystem;
    return r;
  }
  r.status = CheckStatus::Ok;
  return r;
}

}  // namespace uwf::windows
