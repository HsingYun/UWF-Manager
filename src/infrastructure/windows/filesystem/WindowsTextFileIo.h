// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#pragma once

#include "application/files/contracts/TextFileIo.h"

namespace uwf::windows {
[[nodiscard]] app::TextFileWriteResult writeUtf8TextFile(const QString& path, const QString& text);
[[nodiscard]] app::TextFileReadResult readBoundedTextFile(const QString& path, qint64 maximumBytes);
[[nodiscard]] app::TextFileCreationResult createUtf8TextFile(const QString& path, const QString& text);
}  // namespace uwf::windows
