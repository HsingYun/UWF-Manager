// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#pragma once

#include "application/staging/contracts/FileStagingTypes.h"

namespace uwf::app {
class FileStagingPersistence {
 public:
  virtual ~FileStagingPersistence() = default;
  [[nodiscard]] virtual FileStagingWriteOperation prepareWrite(const FileStagingChanges& changes) const = 0;
  virtual void acceptWrite(const FileStagingWriteResult& result) = 0;
};
}  // namespace uwf::app
