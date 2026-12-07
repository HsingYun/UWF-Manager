// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#pragma once

#include <string>
#include <string_view>
#include <vector>

#include "application/staging/contracts/FileStagingTypes.h"

namespace uwf::app {
// Raw persistence, without UWF policy or provider calls. Writing an empty list
// must retain a real record; deleting its backing metadata is a separate step.
class FileStagingStorage {
 public:
  virtual ~FileStagingStorage() = default;
  [[nodiscard]] virtual QList<FileStagingEntry> load() const = 0;
  virtual void write(const QList<FileStagingEntry>& entries) = 0;
  virtual void eraseTree(std::string_view key) = 0;
  // Visible metadata keys in child-first order for nonrecursive UWF deletion.
  [[nodiscard]] virtual std::vector<std::string> deletionKeys() const = 0;
};
}  // namespace uwf::app
