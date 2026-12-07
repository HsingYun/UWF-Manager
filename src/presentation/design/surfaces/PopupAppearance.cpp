// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#include "presentation/design/surfaces/PopupAppearance.h"

#include <QAbstractButton>
#include <QEvent>
#include <QMenu>
#include <QPainter>
#include <QWidget>

#include "design/DesignTokens.h"
#include "presentation/design/controls/ControlShape.h"
#include "presentation/design/surfaces/SurfaceShadow.h"
#include "presentation/design/theme/DesignProperties.h"
#include "presentation/design/theme/DesignSystem.h"

namespace uwf::ui {
namespace {

class MenuTriggerRepainter final : public QObject {
 public:
  explicit MenuTriggerRepainter(QMenu* menu) : QObject(menu), m_menu(menu) { menu->installEventFilter(this); }

 protected:
  bool eventFilter(QObject* object, QEvent* event) override {
    if (object == m_menu && (event->type() == QEvent::Show || event->type() == QEvent::Hide)) {
      if (auto* trigger = qobject_cast<QAbstractButton*>(m_menu->parentWidget())) trigger->update();
    }
    return false;
  }

 private:
  QMenu* m_menu;
};

}  // namespace

void configurePopupAppearance(QWidget* popup) {
  if (!popup || isPopupSurfaceConfigured(popup)) return;
  setPopupSurfaceConfigured(popup);
  if (auto* menu = qobject_cast<QMenu*>(popup)) {
    menu->setMinimumWidth(216);
    new MenuTriggerRepainter(menu);
  }
  // Leave WA_SetLayoutDirection unset so popups inherit dynamic RTL/LTR changes.
  popup->setWindowFlags(popup->windowFlags() | Qt::FramelessWindowHint | Qt::NoDropShadowWindowHint);
  popup->setAttribute(Qt::WA_TranslucentBackground);
  popup->setAutoFillBackground(false);
  installSurfaceShadow(popup, ShadowKind::Popup);
}

void paintPopupSurface(QPainter& painter, const QRectF& bounds) {
  const auto& designSystem = DesignSystem::instance();
  paintControlShape(painter, bounds, design::menuRadius, designSystem.color(design::Color::Surface), designSystem.color(design::Color::Line));
}

}  // namespace uwf::ui
