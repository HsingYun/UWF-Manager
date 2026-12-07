// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#include "presentation/platform/TrayController.h"

// Windows types must precede the Shell API declarations.
// clang-format off
#include <windows.h>
#include <shellapi.h>
// clang-format on

#include <QAbstractNativeEventFilter>
#include <QAction>
#include <QByteArray>
#include <QCoreApplication>
#include <QCursor>
#include <QEvent>
#include <QFile>
#include <QFont>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QIcon>
#include <QLabel>
#include <QLocale>
#include <QMenu>
#include <QMouseEvent>
#include <QObjectCleanupHandler>
#include <QPainter>
#include <QPixmap>
#include <QPoint>
#include <QPointer>
#include <QProgressBar>
#include <QRect>
#include <QScreen>
#include <QSvgRenderer>
#include <QSystemTrayIcon>
#include <QTimer>
#include <QVBoxLayout>
#include <QWidget>
#include <QWidgetAction>
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <utility>

#include "foundation/logging/Log.h"
#include "presentation/appearance/I18n.h"
#include "presentation/appearance/ThemeManager.h"
#include "presentation/controls/feedback/HoverToolTip.h"
#include "presentation/controls/layout/Surface.h"
#include "presentation/controls/text/TextLabel.h"
#include "presentation/design/theme/DesignProperties.h"
#include "presentation/viewmodels/overlay/OverlayUsagePresentation.h"
#include "presentation/viewmodels/overlay/OverlayViewModel.h"
#include "presentation/views/overlay/coordination/OverlayContextMenu.h"

namespace uwf::ui {

namespace {

// Uses a red gradient for alert states; asset failures retain the original icon.
QIcon makeAlertIcon() {
  QFile f(QStringLiteral(":/icons/app.svg"));
  if (!f.open(QIODevice::ReadOnly)) return QIcon(QStringLiteral(":/icons/app.svg"));
  QByteArray svg = f.readAll();
  svg.replace("#4C8BF5", "#E15A4C");
  svg.replace("#1A5DC7", "#B4271C");
  QSvgRenderer renderer(svg);
  if (!renderer.isValid()) return QIcon(QStringLiteral(":/icons/app.svg"));
  QIcon icon;
  for (const int sz : {16, 20, 24, 32, 48, 64}) {
    QPixmap pm(sz, sz);
    pm.fill(Qt::transparent);
    QPainter p(&pm);
    renderer.render(&p);
    p.end();
    icon.addPixmap(pm);
  }
  return icon;
}

}  // namespace

struct TrayController::Impl final : QAbstractNativeEventFilter {
  Impl() : iconNormal(QStringLiteral(":/icons/app.svg")), iconAlert(makeAlertIcon()) {}

  ~Impl() override {
    if (nativeFilterInstalled && QCoreApplication::instance()) QCoreApplication::instance()->removeNativeEventFilter(this);
  }

  void suppressNativeToolTip() {
    if (!callbackWindow) return;
    NOTIFYICONDATAW icon{};
    icon.cbSize = sizeof(icon);
    icon.hWnd = reinterpret_cast<HWND>(callbackWindow);
    icon.uID = callbackIcon;
    // Clear the shell tooltip and NIF_SHOWTIP; retain Qt's accessible text and
    // activation/context-menu handling on the original QSystemTrayIcon.
    icon.uFlags = NIF_TIP;
    Shell_NotifyIconW(NIM_MODIFY, &icon);
  }

  bool nativeEventFilter(const QByteArray& eventType, void* message, qintptr*) override {
    if (eventType != "windows_generic_MSG" && eventType != "windows_dispatcher_MSG") return false;
    const auto* native = static_cast<const MSG*>(message);
    if (!native || !tray) return false;
    static const UINT taskbarCreated = RegisterWindowMessageW(L"TaskbarCreated");
    if (taskbarCreated && native->message == taskbarCreated) {
      // Qt registers its icon again with Explorer, including the native tooltip.
      // Reapply the custom tooltip policy on the new registration's first callback.
      callbackWindow = 0;
      return false;
    }
    // Qt 6's Windows tray icon uses WM_APP + 101 for version-4 shell callbacks.
    if (native->message != WM_APP + 101) return false;
    if (!callbackWindow) {
      wchar_t className[256]{};
      DWORD process = 0;
      GetWindowThreadProcessId(native->hwnd, &process);
      GetClassNameW(native->hwnd, className, 256);
      if (process != GetCurrentProcessId() || !QString::fromWCharArray(className).contains(QStringLiteral("TrayIconMessageWindow"))) return false;
      callbackWindow = reinterpret_cast<quintptr>(native->hwnd);
      callbackIcon = HIWORD(native->lParam);
      suppressNativeToolTip();
    }
    if (reinterpret_cast<quintptr>(native->hwnd) != callbackWindow || HIWORD(native->lParam) != callbackIcon) return false;
    switch (LOWORD(native->lParam)) {
      case WM_MOUSEMOVE:
      case NIN_POPUPOPEN:
        hoverAnchor = QCursor::pos();
        if (!hoverDelay->isActive() && hoverSurface && !hoverSurface->isVisible()) hoverDelay->start();
        break;
      case NIN_POPUPCLOSE:
        hoverDelay->stop();
        hoverDismiss->stop();
        if (hoverSurface) hoverSurface->hide();
        break;
      default:
        break;
    }
    return false;
  }

  void showHoverToolTip() {
    if (!hoverSurface || (menu && menu->isVisible())) return;
    const QRect icon = tray->geometry();
    hoverIconRect = icon;
    const QPoint anchor = QCursor::pos();
    if (icon.isValid() && !icon.contains(anchor)) return;
    auto* screen = QGuiApplication::screenAt(anchor);
    if (!screen) screen = QGuiApplication::primaryScreen();
    if (!screen) return;
    hoverText->setText(lastToolTip);
    hoverSurface->adjustSize();
    const QRect area = screen->availableGeometry();
    const QSize size = hoverSurface->size();
    const int x = std::clamp(anchor.x() + 12, area.left(), std::max(area.left(), area.right() - size.width() + 1));
    const int y = anchor.y() + size.height() + 22 <= area.bottom() ? anchor.y() + 22 : std::max(area.top(), anchor.y() - size.height() - 12);
    hoverSurface->move(x, y);
    hoverSurface->show();
    hoverDismiss->start();
  }

  void renderCommittedState() {
    if (!tray || !menu) return;
    auto& theme = ThemeManager::instance();
    QColor progressColor = theme.color(design::Color::Accent);
    const auto* const enabled = std::get_if<app::OverlayUsageEnabled>(&usageState);
    const bool stale = app::overlayUsageObservation(usageState).stale();
    const bool wantAlert = !enabled || stale;
    if (wantAlert != usingAlertIcon) {
      usingAlertIcon = wantAlert;
      tray->setIcon(wantAlert ? iconAlert : iconNormal);
      suppressNativeToolTip();
    }
    const QString toolTip = presentation::overlayUsageToolTip(usageState);
    usageProgress->setVisible(enabled != nullptr);
    usagePercent->setVisible(enabled != nullptr);
    usageLabel->setVisible(enabled != nullptr);
    usageTitle->setVisible(enabled == nullptr);
    if (enabled) {
      const std::uint32_t used = enabled->runtime.currentConsumptionMb;
      const std::uint64_t total = core::overlayTotalMb(enabled->runtime);
      const double percent = total == 0 ? 0.0 : static_cast<double>(used) * 100.0 / static_cast<double>(total);
      const QLocale numbers;
      const QString percentage = (stale ? QStringLiteral("~ ") : QString{}) + presentation::formatOverlayUsagePercent(used, total);
      usageTitle->setText(stale ? I18n::tr("Overlay (last observed)") : I18n::tr("Overlay"));
      usagePercent->setText(percentage);
      usageLabel->setText(presentation::formatOverlayUsageValue(used, total));
      usageProgress->setValue(static_cast<int>(std::lround(percent * 100.0)));
      usageAction->setText(total == 0 ? I18n::tr("Overlay")
                                      : I18n::tr("Used %1 MB / Total %2 MB").arg(numbers.toString(used), numbers.toString(static_cast<qulonglong>(total))));
      setAccessibleLabel(usagePane, stale ? I18n::tr("UWF: Enabled (last observed)") : I18n::tr("UWF: Enabled"));
      setAccessibleDetails(usagePane, toolTip);
      const auto severity = core::overlayUsageSeverity(used, enabled->config.warningThresholdMb, enabled->config.criticalThresholdMb);
      if (severity == core::OverlayUsageSeverity::Critical)
        progressColor = theme.color(design::Color::Danger);
      else if (severity == core::OverlayUsageSeverity::Warning)
        progressColor = theme.color(design::Color::Warning);
      if (stale) progressColor = theme.color(design::Color::Warning);
    } else {
      const QString status = (stale ? QStringLiteral("~ ") : QString{}) +
                             (std::holds_alternative<app::OverlayUsageDisabled>(usageState) ? I18n::tr("UWF: Disabled") : I18n::tr("UWF status unavailable"));
      usageTitle->setText(status);
      usageAction->setText(status);
      setAccessibleLabel(usagePane, status);
      setAccessibleDetails(usagePane, stale ? toolTip : QString{});
    }
    setProgressColor(usageProgress, progressColor);
    if (toolTip != lastToolTip) {
      lastToolTip = toolTip;
      if (hoverText) hoverText->setText(toolTip);
    }
  }

  QIcon iconNormal;
  QIcon iconAlert;
  QSystemTrayIcon* tray = nullptr;  // Null when the system tray is unavailable.
  QPointer<OverlayContextMenu> menu;
  QAction* usageAction = nullptr;
  QPointer<QWidget> usagePane;
  QWidget* usageCard = nullptr;
  QProgressBar* usageProgress = nullptr;
  TextLabel* usageTitle = nullptr;
  TextLabel* usagePercent = nullptr;
  TextLabel* usageLabel = nullptr;
  QPointer<QWidget> hoverSurface;
  QObjectCleanupHandler ownedWidgets;
  QLabel* hoverText = nullptr;
  QTimer* hoverDelay = nullptr;
  QTimer* hoverDismiss = nullptr;
  QPoint hoverAnchor;
  QRect hoverIconRect;
  quintptr callbackWindow = 0;
  unsigned int callbackIcon = 0;
  bool nativeFilterInstalled = false;
  bool usingAlertIcon = true;
  QString lastToolTip;

  // One supplied state drives retranslation and repaint, including stale observations.
  app::OverlayUsageState usageState{app::OverlayUsageUnavailable{}};
};

TrayController::TrayController(QWidget* ownerWindow, QObject* parent) : QObject(parent), m_impl(std::make_unique<Impl>()) {
  if (!QSystemTrayIcon::isSystemTrayAvailable()) {
    UWF_LOG_W("tray") << "system tray unavailable: action=tray-disabled";
    return;
  }

  auto& d = *m_impl;
  d.menu = new OverlayContextMenu(ownerWindow);
  d.ownedWidgets.add(d.menu);
  d.menu->setHubState(false, false);
  d.menu->setOperationAvailability(false, true);
  connect(d.menu, &OverlayContextMenu::showMainWindowRequested, this, &TrayController::activateWindowRequested);
  connect(d.menu, &OverlayContextMenu::toggleHubRequested, this, &TrayController::toggleHubRequested);
  connect(d.menu, &OverlayContextMenu::safeShutdownRequested, this, &TrayController::safeShutdownRequested);
  connect(d.menu, &OverlayContextMenu::safeRestartRequested, this, &TrayController::safeRestartRequested);
  connect(d.menu, &OverlayContextMenu::exitApplicationRequested, this, &TrayController::exitApplicationRequested);

  d.usagePane = new QWidget(d.menu);
  d.usagePane->setObjectName(QStringLiteral("trayUsageItem"));
  d.usagePane->setAttribute(Qt::WA_Hover, true);
  d.usagePane->setAttribute(Qt::WA_StyledBackground, true);
  d.usagePane->setCursor(Qt::PointingHandCursor);
  d.usagePane->setMinimumWidth(240);
  d.usagePane->installEventFilter(this);
  auto* outer = new QVBoxLayout(d.usagePane);
  outer->setContentsMargins(11, 3, 11, 11);
  d.usageCard = new Surface(design::Color::Surface, d.usagePane);
  d.usageCard->setObjectName(QStringLiteral("trayUsageCard"));
  d.usageCard->setAttribute(Qt::WA_TransparentForMouseEvents, true);
  auto* card = new QVBoxLayout(d.usageCard);
  card->setContentsMargins(0, 0, 0, 0);
  card->setSpacing(11);
  auto* heading = new QHBoxLayout;
  heading->setSpacing(12);
  d.usageTitle = new TextLabel({}, TextStyle::Caption, d.usageCard);
  d.usageTitle->setObjectName(QStringLiteral("trayUsageTitle"));
  d.usagePercent = new TextLabel({}, TextStyle::Section, d.usageCard);
  d.usagePercent->setObjectName(QStringLiteral("trayUsagePercent"));
  d.usagePercent->setLayoutDirection(Qt::LeftToRight);
  QFont percentFont = d.usagePercent->font();
  percentFont.setPixelSize(17);
  percentFont.setWeight(QFont::DemiBold);
  d.usagePercent->setFont(percentFont);
  heading->addWidget(d.usageTitle);
  heading->addWidget(d.usagePercent);
  heading->addStretch();
  d.usageLabel = new TextLabel({}, TextStyle::Eyebrow, d.usageCard);
  d.usageLabel->setObjectName(QStringLiteral("trayUsageNumeric"));
  d.usageLabel->setLayoutDirection(Qt::LeftToRight);
  auto numericFont = d.usageLabel->font();
  numericFont.setPixelSize(10);
  d.usageLabel->setFont(numericFont);
  d.usageLabel->setColorRole(design::Color::Muted);
  heading->addWidget(d.usageLabel, 0, Qt::AlignBottom);
  card->addLayout(heading);
  d.usageProgress = new QProgressBar(d.usageCard);
  d.usageProgress->setObjectName(QStringLiteral("trayUsageProgress"));
  d.usageProgress->setRange(0, 10000);
  d.usageProgress->setTextVisible(false);
  d.usageProgress->setFixedHeight(5);
  card->addWidget(d.usageProgress);
  outer->addWidget(d.usageCard);
  d.usageAction = d.menu->addUsageWidget(d.usagePane);
  connect(d.menu, &QMenu::aboutToShow, this, [this] {
    m_impl->menu->retranslate();
    m_impl->renderCommittedState();
    if (!std::holds_alternative<app::OverlayUsageDisabled>(m_impl->usageState)) emit refreshRequested();
  });
  connect(&ThemeManager::instance(), &ThemeManager::themeChanged, this, [this](app::Theme) { m_impl->renderCommittedState(); });
  connect(&I18n::events(), &LanguageEvents::changed, this, [this] {
    if (m_impl->menu) m_impl->menu->retranslate();
    m_impl->renderCommittedState();
  });

  d.tray = new QSystemTrayIcon(d.iconAlert, this);
  auto* toolTip = new HoverToolTip(ownerWindow);
  d.ownedWidgets.add(toolTip);
  toolTip->setObjectName(QStringLiteral("trayHoverToolTip"));
  d.hoverText = toolTip->textLabel();
  d.hoverSurface = toolTip;
  d.hoverDelay = new QTimer(this);
  d.hoverDelay->setSingleShot(true);
  d.hoverDelay->setInterval(HoverToolTip::delayMs);
  connect(d.hoverDelay, &QTimer::timeout, this, [this] { m_impl->showHoverToolTip(); });
  d.hoverDismiss = new QTimer(this);
  d.hoverDismiss->setInterval(design::hoverPollIntervalMs);
  connect(d.hoverDismiss, &QTimer::timeout, this, [this] {
    const QPoint cursor = QCursor::pos();
    if ((m_impl->hoverIconRect.isValid() && m_impl->hoverIconRect.contains(cursor)) ||
        (!m_impl->hoverIconRect.isValid() && (cursor - m_impl->hoverAnchor).manhattanLength() < 20))
      return;
    if (m_impl->hoverSurface) m_impl->hoverSurface->hide();
    m_impl->hoverDismiss->stop();
  });
  QCoreApplication::instance()->installNativeEventFilter(m_impl.get());
  d.nativeFilterInstalled = true;
  // Cursor positioning avoids unreliable tray-icon geometry in the overflow area.
  connect(d.tray, &QSystemTrayIcon::activated, this, [this](QSystemTrayIcon::ActivationReason reason) {
    m_impl->hoverDelay->stop();
    if (m_impl->hoverSurface) m_impl->hoverSurface->hide();
    if (reason == QSystemTrayIcon::Trigger || reason == QSystemTrayIcon::DoubleClick)
      emit activateWindowRequested();
    else if (reason == QSystemTrayIcon::Context && m_impl->menu) {
      const HWND owner = m_impl->callbackWindow ? reinterpret_cast<HWND>(m_impl->callbackWindow) : reinterpret_cast<HWND>(m_impl->menu->winId());
      (void)SetForegroundWindow(owner);
      m_impl->menu->popup(QCursor::pos());
    }
  });
  d.menu->retranslate();
  d.tray->show();
  d.renderCommittedState();
}

TrayController::~TrayController() {
  if (m_impl) {
    if (m_impl->usagePane) m_impl->usagePane->removeEventFilter(this);
    m_impl->ownedWidgets.clear();
  }
}

void TrayController::applyUsageState(app::OverlayUsageState state) {
  if (!m_impl->tray) return;
  m_impl->usageState = std::move(state);
  m_impl->renderCommittedState();
}

void TrayController::setHubState(const bool available, const bool enabled) {
  if (m_impl->menu) m_impl->menu->setHubState(available, enabled);
}

void TrayController::setOperationAvailability(const bool powerAllowed, const bool exitAllowed) {
  if (m_impl->menu) m_impl->menu->setOperationAvailability(powerAllowed, exitAllowed);
}

bool TrayController::eventFilter(QObject* obj, QEvent* ev) {
  if (m_impl && obj == m_impl->usagePane && ev->type() == QEvent::MouseButtonRelease && static_cast<QMouseEvent*>(ev)->button() == Qt::LeftButton) {
    if (m_impl->menu) m_impl->menu->close();
    emit activateWindowRequested();
    return true;
  }
  return QObject::eventFilter(obj, ev);
}

}  // namespace uwf::ui

#include "presentation/platform/moc_TrayController.cpp"
