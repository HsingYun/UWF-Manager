// SPDX-License-Identifier: GPL-3.0-or-later
#include "../PreviewHost.h"

#include "presentation/controls/navigation/CaptionButton.h"
#include "presentation/views/overlay/hud/OverlayFloatingWidget.h"

namespace uwf::preview::host {
bool defaultInteractive() { return true; }
void activateForCapture(QWidget* root, QWidget*, bool) {
  if (!root) return;
  root->raise();
  root->activateWindow();
}
void setCaptionStyle(QWidget*, const QString&) {}
bool isForeground(QWidget* root) { return root && root->isActiveWindow(); }
bool isMaximizeButton(QWidget* button) {
  const auto* caption = qobject_cast<const ui::CaptionButton*>(button);
  return caption && caption->kind() == ui::CaptionButton::Kind::Maximize;
}
QJsonObject materialProperties(QWidget* root) { return root ? QJsonObject{{QStringLiteral("qtActive"), root->isActiveWindow()}} : QJsonObject{}; }
void flushCompositor() {}
std::unique_ptr<QWidget> overlayComponent(const QString& component, const app::OverlayUsageEnabled& usage, bool) {
  if (component == QLatin1String("floating")) {
    auto widget = std::make_unique<ui::OverlayFloatingWidget>();
    widget->applyUsageState(usage);
    return widget;
  }
  return {};
}
bool taskbarPresented() { return false; }
}  // namespace uwf::preview::host
