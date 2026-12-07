// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#pragma once

#include <QString>
#include <exception>

#include "application/overlay/contracts/OverlayFilesTypes.h"

namespace uwf::app {
struct OverlayFilesFailure {
  enum class Kind { General, Unavailable, ResourcesOrUnsupported, Unexpected, Canceled, CompletionUnknown };
  Kind kind = Kind::General;
  QString detail;
};
[[nodiscard]] OverlayFilesFailure classifyOverlayFilesFailure(std::exception_ptr failure);
}  // namespace uwf::app
