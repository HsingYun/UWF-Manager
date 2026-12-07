// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#pragma once

#include <QString>
#include <QStringList>

namespace uwf::windows {

void restrictDllSearchPath();
void initializeProcessComSecurity() noexcept;
[[nodiscard]] QStringList nativeStartupArguments();
void showFatalStartupError(const QString& title, const QString& message) noexcept;

}  // namespace uwf::windows
