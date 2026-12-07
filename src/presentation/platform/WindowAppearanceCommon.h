// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#pragma once

#include <QMargins>
#include <QRect>
#include <QSize>
#include <functional>

#include "presentation/platform/WindowAppearance.h"

class QMainWindow;
class QObject;

namespace uwf::ui::detail {

[[nodiscard]] WindowResizeConstraintProvider windowResizeConstraintProvider();
void setNativeCaptionCommandsEnabled(QWidget* window, bool enabled = true);
[[nodiscard]] bool isNativeCaptionCommandsEnabled(const QWidget* window);
void presentWindowMenu(QWidget* window, const QPoint& position, std::function<void(QWidget*, WindowSystemCommand)> executeNativeCommand = {});
[[nodiscard]] bool isWindowDragTarget(QObject* object);
[[nodiscard]] QRect computeWindowStartupGeometry(const QRect& available, const QMargins& frameMargins, const QSize& minimumClientSize);
void initializeWindowGeometry(QMainWindow* window, bool requireWindowHandle);
void raiseWindowToFront(QMainWindow* window);

}  // namespace uwf::ui::detail
