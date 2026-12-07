// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#include "presentation/platform/WindowAppearanceCommon.h"

#include <QAbstractButton>
#include <QApplicationStatic>
#include <QCoreApplication>
#include <QHash>
#include <QLayout>
#include <QMainWindow>
#include <QMenu>
#include <QPointer>
#include <QScopeGuard>
#include <QScreen>
#include <QTimer>
#include <QVariant>
#include <QWidget>
#include <QWindow>
#include <utility>

#include "design/DesignTokens.h"
#include "presentation/design/surfaces/SurfaceShadow.h"
#include "presentation/design/theme/DesignProperties.h"

namespace uwf::ui {
namespace {

constexpr const char* kNativeCaptionCommandsProp = "nativeCaptionCommands";

struct WindowPlatformHooks {
  WindowMenuPresenter menuPresenter;
  WindowResizeConstraintProvider resizeConstraintProvider;
  QHash<const QWidget*, WindowCloseAvailability> closeAvailability;
};

Q_APPLICATION_STATIC(WindowPlatformHooks, windowPlatformHooks)

bool isWindowCloseAvailable(const QWidget* window) {
  if (!window) return false;
  if (!windowPlatformHooks.exists()) return true;
  const auto it = windowPlatformHooks->closeAvailability.constFind(window);
  return it == windowPlatformHooks->closeAvailability.cend() || !(*it) || (*it)();
}

}  // namespace

void setWindowMenuPresenter(WindowMenuPresenter presenter) {
  if (!QCoreApplication::instance() || QCoreApplication::closingDown()) return;
  windowPlatformHooks->menuPresenter = std::move(presenter);
}

void setWindowResizeConstraintProvider(WindowResizeConstraintProvider provider) {
  if (!QCoreApplication::instance() || QCoreApplication::closingDown()) return;
  windowPlatformHooks->resizeConstraintProvider = std::move(provider);
}

void setWindowCloseAvailability(QWidget* window, WindowCloseAvailability canClose) {
  if (!window || !QCoreApplication::instance() || QCoreApplication::closingDown()) return;
  auto& entries = windowPlatformHooks->closeAvailability;
  const bool inserted = !entries.contains(window);
  entries.insert(window, std::move(canClose));
  if (inserted) {
    QObject::connect(window, &QObject::destroyed, [window] {
      if (windowPlatformHooks.exists()) windowPlatformHooks->closeAvailability.remove(window);
    });
  }
}

void installWindowShadow(QWidget* window) {
  if (window) installSurfaceShadow(window, ShadowKind::Window);
}

namespace detail {

WindowResizeConstraintProvider windowResizeConstraintProvider() {
  if (!windowPlatformHooks.exists()) return {};
  return windowPlatformHooks->resizeConstraintProvider;
}

void setNativeCaptionCommandsEnabled(QWidget* window, const bool enabled) {
  if (!window) return;
  window->setProperty(kNativeCaptionCommandsProp, enabled ? QVariant(true) : QVariant{});
}

bool isNativeCaptionCommandsEnabled(const QWidget* window) { return window && window->property(kNativeCaptionCommandsProp).toBool(); }

void presentWindowMenu(QWidget* window, const QPoint& position, std::function<void(QWidget*, WindowSystemCommand)> executeNativeCommand) {
  if (!window || !QCoreApplication::instance() || QCoreApplication::closingDown()) return;
  const bool normal = !window->isMaximized() && !window->isMinimized() && !window->isFullScreen();
  const bool nativeCommands = static_cast<bool>(executeNativeCommand);
  WindowMenuState state;
  state.canRestore = !normal;
  state.canMove = nativeCommands && normal;
  state.canSize = nativeCommands && normal && (window->minimumWidth() < window->maximumWidth() || window->minimumHeight() < window->maximumHeight());
  state.canMinimize = window->windowFlags().testFlag(Qt::WindowMinimizeButtonHint) && !window->isMinimized();
  state.canMaximize = window->windowFlags().testFlag(Qt::WindowMaximizeButtonHint) && !window->isMaximized();
  state.canClose = window->isEnabled() && isWindowCloseAvailable(window);
  const QPointer<QWidget> owner(window);
  auto dispatch = [owner, executeNativeCommand = std::move(executeNativeCommand)](const WindowSystemCommand command) {
    if (!owner) return;
    QTimer::singleShot(0, owner, [owner, command, executeNativeCommand] {
      if (!owner) return;
      switch (command) {
        case WindowSystemCommand::Restore:
          owner->showNormal();
          break;
        case WindowSystemCommand::Minimize:
          owner->showMinimized();
          break;
        case WindowSystemCommand::Maximize:
          owner->showMaximized();
          break;
        case WindowSystemCommand::Close:
          owner->close();
          break;
        case WindowSystemCommand::Move:
        case WindowSystemCommand::Size:
          if (executeNativeCommand) executeNativeCommand(owner, command);
          break;
      }
    });
  };
  if (const auto presenter = windowPlatformHooks.exists() ? windowPlatformHooks->menuPresenter : WindowMenuPresenter{}) {
    presenter(window, position, state, std::move(dispatch));
    return;
  }
  const QPointer<QMenu> menu(new QMenu(window));
  const auto cleanup = qScopeGuard([menu] { delete menu.data(); });
  auto* restore = menu->addAction(QCoreApplication::translate("uwf", "Restore"), window, [dispatch] { dispatch(WindowSystemCommand::Restore); });
  restore->setEnabled(state.canRestore);
  auto* minimize = menu->addAction(QCoreApplication::translate("uwf", "Minimize"), window, [dispatch] { dispatch(WindowSystemCommand::Minimize); });
  minimize->setEnabled(state.canMinimize);
  auto* maximize = menu->addAction(QCoreApplication::translate("uwf", "Maximize"), window, [dispatch] { dispatch(WindowSystemCommand::Maximize); });
  maximize->setEnabled(state.canMaximize);
  menu->addSeparator();
  auto* close = menu->addAction(QCoreApplication::translate("uwf", "Close"), window, [dispatch] { dispatch(WindowSystemCommand::Close); });
  close->setEnabled(state.canClose);
  menu->exec(position);
}

bool isWindowDragTarget(QObject* object) {
  auto* widget = qobject_cast<QWidget*>(object);
  for (auto* current = widget; current; current = current->parentWidget()) {
    if (qobject_cast<QAbstractButton*>(current) || qobject_cast<QMenu*>(current)) return false;
    if (isWindowDragSurface(current)) return true;
  }
  return false;
}

QRect computeWindowStartupGeometry(const QRect& available, const QMargins& frameMargins, const QSize& minimumClientSize) {
  if (available.isEmpty()) return {};
  const QSize frame(frameMargins.left() + frameMargins.right(), frameMargins.top() + frameMargins.bottom());
  const QSize availableClient = (available.size() - frame).expandedTo(QSize(1, 1));
  // The native frame remains within the work area, reducing margins on small screens.
  const QSize preferred(design::mainWidth, design::mainHeight);
  const QSize comfortable = (QSize(qRound(available.width() * 0.9), qRound(available.height() * 0.9)) - frame).expandedTo(QSize(1, 1));
  const QSize minimum = minimumClientSize.expandedTo(QSize(1, 1)).boundedTo(availableClient);
  const QSize client = preferred.boundedTo(comfortable).expandedTo(minimum).boundedTo(availableClient);
  const QSize outer = client + frame;
  return {available.topLeft() +
              QPoint((available.width() - outer.width()) / 2 + frameMargins.left(), (available.height() - outer.height()) / 2 + frameMargins.top()),
          client};
}

void initializeWindowGeometry(QMainWindow* window, const bool requireWindowHandle) {
  if (!window || window->isMaximized() || window->isFullScreen()) return;
  auto* screen = window->screen();
  auto* handle = window->windowHandle();
  if (!screen || (requireWindowHandle && !handle)) return;
  const QMargins margins = handle ? handle->frameMargins() : QMargins{};
  const QRect available = screen->availableGeometry();
  if (available.isEmpty()) return;
  const QSize maximum = (available.size() - QSize(margins.left() + margins.right(), margins.top() + margins.bottom())).expandedTo(QSize(1, 1));
  const auto minimumAtWidth = [&](const int width) {
    QSize minimum = window->minimumSizeHint().expandedTo(window->minimumSize());
    if (auto* central = window->centralWidget(); central && central->layout()) {
      const bool hasLaidOutCentral =
          window->isVisible() && !central->size().isEmpty() && central->width() <= window->width() && central->height() <= window->height();
      const QSize chrome = hasLaidOutCentral ? window->size() - central->size() : QSize{};
      const int contentHeight = central->layout()->totalMinimumHeightForWidth(qMax(1, width - chrome.width()));
      if (contentHeight >= 0) minimum.setHeight(qMax(minimum.height(), contentHeight + chrome.height()));
    }
    return minimum;
  };
  auto geometry = computeWindowStartupGeometry(available, margins, window->minimumSizeHint().expandedTo(window->minimumSize()));
  auto minimum = minimumAtWidth(geometry.width());
  if (minimum.height() > maximum.height()) {
    minimum = minimumAtWidth(maximum.width());
    minimum.setWidth(maximum.width());
  }
  geometry = computeWindowStartupGeometry(available, margins, minimum);
  if (geometry.isEmpty()) return;
  // The work area also bounds windows whose layout minimum exceeds the screen.
  window->setMinimumSize(window->minimumSize().boundedTo(geometry.size()));
  window->setGeometry(geometry);
}

void raiseWindowToFront(QMainWindow* window) {
  if (!window) return;
  if (window->isMinimized()) window->setWindowState((window->windowState() & ~Qt::WindowMinimized) | Qt::WindowActive);
  window->show();
  window->raise();
  window->activateWindow();
  refreshWindowBackdrop(window);
}

}  // namespace detail
}  // namespace uwf::ui
