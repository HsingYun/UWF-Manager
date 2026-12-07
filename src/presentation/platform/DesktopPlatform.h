// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <QByteArray>

class QWidget;

namespace uwf::ui::platform {
enum class CaptionCommand { Minimize, Maximize, Close };
void configureCaptionButton(QWidget* button, CaptionCommand command);
[[nodiscard]] int nativeCaptionHit(const QWidget* widget);
void invokeCaptionCommand(QWidget* window, CaptionCommand command);
bool isThemeChangeEvent(const QByteArray& eventType, void* message);
bool animationsEnabled();
bool isWindowPresented(const QWidget& window);
}  // namespace uwf::ui::platform
