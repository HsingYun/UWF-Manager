// SPDX-License-Identifier: GPL-3.0-or-later
#include "presentation/platform/DesktopPlatform.h"

#include <QGuiApplication>
#include <QStyleHints>
#if QT_VERSION >= QT_VERSION_CHECK(6, 12, 0)
#include <QAccessibilityHints>
#endif
#include <QWidget>
#include <QWindow>

namespace uwf::ui::platform {
void configureCaptionButton(QWidget*, CaptionCommand) {}
int nativeCaptionHit(const QWidget*) { return 0; }
void invokeCaptionCommand(QWidget* window, const CaptionCommand command) {
  switch (command) {
    case CaptionCommand::Minimize:
      window->showMinimized();
      break;
    case CaptionCommand::Maximize:
      window->isMaximized() ? window->showNormal() : window->showMaximized();
      break;
    case CaptionCommand::Close:
      window->close();
      break;
  }
}
bool isThemeChangeEvent(const QByteArray&, void*) { return false; }
bool animationsEnabled() {
#if QT_VERSION >= QT_VERSION_CHECK(6, 12, 0)
  const auto* hints = QGuiApplication::styleHints();
  const auto* accessibility = hints ? hints->accessibility() : nullptr;
  return !accessibility || accessibility->motionPreference() != Qt::MotionPreference::ReducedMotion;
#else
  return true;
#endif
}
bool isWindowPresented(const QWidget& window) {
  const auto* handle = window.windowHandle();
  return handle && handle->isVisible() && !handle->geometry().isEmpty();
}
}  // namespace uwf::ui::platform
