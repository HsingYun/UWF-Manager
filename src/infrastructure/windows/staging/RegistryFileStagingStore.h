// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#pragma once

#include "application/staging/contracts/FileStagingStorage.h"

namespace uwf::windows {
class RegistryFileStagingStore final : public app::FileStagingStorage {
 public:
  [[nodiscard]] QList<app::FileStagingEntry> load() const override;
  void write(const QList<app::FileStagingEntry>& entries) override;
  void eraseTree(std::string_view key) override;
  [[nodiscard]] std::vector<std::string> deletionKeys() const override;
};
}  // namespace uwf::windows
