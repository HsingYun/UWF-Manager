// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#pragma once

#include <memory>

#include "application/registry/contracts/RegistryBrowser.h"

namespace uwf::windows {
[[nodiscard]] std::shared_ptr<const app::RegistryBrowser> systemRegistryBrowser();
}  // namespace uwf::windows
