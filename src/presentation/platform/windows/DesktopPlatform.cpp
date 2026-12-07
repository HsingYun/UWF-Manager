// SPDX-License-Identifier: GPL-3.0-or-later
#include "presentation/platform/DesktopPlatform.h"

#include <windows.h>

#include <QVariant>
#include <QWidget>
#include <cwchar>

namespace uwf::ui::platform {
namespace {
constexpr const char* kNativeCaptionHitProp = "nativeCaptionHit";
}  // namespace
void configureCaptionButton(QWidget* button, const CaptionCommand command) {
  button->setProperty(kNativeCaptionHitProp, command == CaptionCommand::Minimize ? HTMINBUTTON : command == CaptionCommand::Maximize ? HTMAXBUTTON : HTCLOSE);
}
int nativeCaptionHit(const QWidget* widget) { return widget ? widget->property(kNativeCaptionHitProp).toInt() : 0; }
void invokeCaptionCommand(QWidget* window, const CaptionCommand command) {
  switch (command) {
    case CaptionCommand::Minimize:
      SendMessageW(reinterpret_cast<HWND>(window->winId()), WM_SYSCOMMAND, SC_MINIMIZE, 0);
      break;
    case CaptionCommand::Maximize:
      SendMessageW(reinterpret_cast<HWND>(window->winId()), WM_SYSCOMMAND, window->isMaximized() ? SC_RESTORE : SC_MAXIMIZE, 0);
      break;
    case CaptionCommand::Close:
      SendMessageW(reinterpret_cast<HWND>(window->winId()), WM_SYSCOMMAND, SC_CLOSE, 0);
      break;
  }
}
bool isThemeChangeEvent(const QByteArray& eventType, void* message) {
  if (eventType != "windows_generic_MSG" && eventType != "windows_dispatcher_MSG") return false;
  const auto* msg = static_cast<const MSG*>(message);
  if (!msg) return false;
  if (msg->message == WM_THEMECHANGED) return true;
  if (msg->message == WM_SETTINGCHANGE) {
    if (msg->wParam == SPI_SETCLIENTAREAANIMATION) return true;
    if (msg->wParam == 0 && msg->lParam != 0) return std::wcscmp(reinterpret_cast<const wchar_t*>(msg->lParam), L"ImmersiveColorSet") == 0;
  }
  return false;
}
bool animationsEnabled() {
  BOOL enabled = TRUE;
  return !SystemParametersInfoW(SPI_GETCLIENTAREAANIMATION, 0, &enabled, 0) || enabled;
}
bool isWindowPresented(const QWidget& window) {
  const auto hwnd = reinterpret_cast<HWND>(window.internalWinId());
  RECT bounds{};
  return hwnd && IsWindowVisible(hwnd) && GetWindowRect(hwnd, &bounds) && bounds.right > bounds.left && bounds.bottom > bounds.top;
}
}  // namespace uwf::ui::platform
