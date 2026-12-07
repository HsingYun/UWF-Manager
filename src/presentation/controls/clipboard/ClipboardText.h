// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#pragma once

#include <QString>
#include <functional>

namespace uwf::ui {

enum class ClipboardWriteResult { Submitted, Failed };
using ClipboardTextWriter = std::function<ClipboardWriteResult(const QString&)>;

// Submitted means the GUI thread called QClipboard::setText once.
[[nodiscard]] ClipboardWriteResult writeClipboardText(const QString& text);

}  // namespace uwf::ui
