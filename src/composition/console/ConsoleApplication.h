// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#pragma once

#include <QString>
#include <QStringList>

namespace uwf::composition {
using ConsoleGraphicalOutput = void (*)(const QString& title, const QString& text);

int runConsoleApplication(const QStringList& arguments, ConsoleGraphicalOutput showGraphical);
int reportConsoleStartupFailure(const QString& message, ConsoleGraphicalOutput showGraphical) noexcept;
}  // namespace uwf::composition
