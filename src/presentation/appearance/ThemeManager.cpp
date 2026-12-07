// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#include "presentation/appearance/ThemeManager.h"

#include <QAbstractEventDispatcher>
#if !defined(Q_OS_WIN) && QT_VERSION >= QT_VERSION_CHECK(6, 12, 0)
#include <QAccessibilityHints>
#endif
#include <QApplication>
#include <QApplicationStatic>
#include <QElapsedTimer>
#include <QEvent>
#include <QIcon>
#include <QPalette>
#include <QPointer>
#include <QScopeGuard>
#include <QStyleHints>
#include <QToolTip>
#include <utility>

#include "foundation/logging/Log.h"
#include "presentation/appearance/AppearanceTransition.h"
#include "presentation/appearance/I18n.h"
#include "presentation/controls/navigation/CommandMenu.h"
#include "presentation/controls/navigation/ContextMenus.h"
#include "presentation/controls/pagination/PagedWindowLayout.h"
#include "presentation/design/painting/IconPainting.h"
#include "presentation/design/theme/DesignStyle.h"
#include "presentation/design/theme/DesignSystem.h"
#include "presentation/platform/DesktopPlatform.h"
#include "presentation/platform/WindowAppearance.h"

namespace uwf::ui {

namespace detail {
struct ThemeManagerHolder {
  ThemeManager manager;
};
}  // namespace detail

Q_APPLICATION_STATIC(detail::ThemeManagerHolder, themeManagerHolder)

ThemeManager& ThemeManager::instance() { return themeManagerHolder->manager; }

ThemeManager::~ThemeManager() {
  if (m_appFilterInstalled && qApp) qApp->removeEventFilter(this);
  if (m_nativeFilterInstalled) {
    if (auto* dispatcher = QAbstractEventDispatcher::instance()) dispatcher->removeNativeEventFilter(this);
  }
}

void ThemeManager::initialize() { ensureInitialized(); }

void ThemeManager::ensureInitialized() {
  if (m_initialized) return;
  m_initialized = true;
  DesignSystem::instance().setAnimationsEnabled(platform::animationsEnabled());
#if !defined(Q_OS_WIN) && QT_VERSION >= QT_VERSION_CHECK(6, 12, 0)
  if (auto* hints = QGuiApplication::styleHints(); hints && hints->accessibility()) {
    connect(hints->accessibility(), &QAccessibilityHints::motionPreferenceChanged, this,
            [] { DesignSystem::instance().setAnimationsEnabled(platform::animationsEnabled()); });
  }
#endif
  QApplication::setStyle(new DesignStyle());
  installContextMenuPresentation();
  QApplication::setFont(DesignSystem::defaultFont());
  // QGuiApplication::setFont() posts ApplicationFontChange to qApp, and
  // QApplication::event() re-posts it to top-level widgets without a QWindow.
  // Flush both hops so any widget already constructed inherits the design font
  // synchronously before child widgets capture font() and lock WA_SetFont.
  QCoreApplication::sendPostedEvents(qApp, QEvent::ApplicationFontChange);
  QCoreApplication::sendPostedEvents(nullptr, QEvent::ApplicationFontChange);
  setWindowResizeConstraintProvider([](QWidget* window) -> WindowResizeConstraint {
    auto* layout = PagedWindowLayout::findForWindow(window);
    if (!layout) return {};
    const QPointer<PagedWindowLayout> guard(layout);
    return {
        [guard] { return guard && guard->hasPageHeightConstraint(); },
        [guard](const QSize requested, const bool anchorBottom) { return guard ? guard->constrainNativeResize(requested, anchorBottom) : requested; },
        [guard] {
          if (guard) guard->endNativeResize();
        },
    };
  });
  setWindowMenuPresenter([](QWidget* window, const QPoint& position, const WindowMenuState& state, std::function<void(WindowSystemCommand)> invoke) {
    const QPointer<CommandMenu> menu(new CommandMenu(window));
    const auto cleanup = qScopeGuard([menu] { delete menu.data(); });
    const auto add = [&](const QString& text, const QString& iconPath, const WindowSystemCommand command, const bool enabled) {
      auto* action = menu->addAction(QIcon(iconPath), text, menu.data(), [invoke, command] { invoke(command); });
      action->setEnabled(enabled);
    };
    add(I18n::tr("Restore"), QStringLiteral(":/icons/restore.svg"), WindowSystemCommand::Restore, state.canRestore);
    add(I18n::tr("Move"), QStringLiteral(":/icons/move.svg"), WindowSystemCommand::Move, state.canMove);
    add(I18n::tr("Size"), QStringLiteral(":/icons/resize.svg"), WindowSystemCommand::Size, state.canSize);
    add(I18n::tr("Minimize"), QStringLiteral(":/icons/minimize.svg"), WindowSystemCommand::Minimize, state.canMinimize);
    add(I18n::tr("Maximize"), QStringLiteral(":/icons/maximize.svg"), WindowSystemCommand::Maximize, state.canMaximize);
    menu->addSeparator();
    add(I18n::tr("Close"), QStringLiteral(":/icons/close.svg"), WindowSystemCommand::Close, state.canClose);
    menu->exec(position);
  });
  if (qApp) {
    qApp->installEventFilter(this);
    m_appFilterInstalled = true;
  }
  if (auto* dispatcher = QAbstractEventDispatcher::instance()) {
    dispatcher->installNativeEventFilter(this);
    m_nativeFilterInstalled = true;
  }
}

void ThemeManager::apply(const app::Theme t) {
  ensureInitialized();
  m_override = t;
  applyTheme(t);
}

void ThemeManager::applyTheme(const app::Theme t) {
  ensureInitialized();
  if (m_theme == t) return;
  AppearanceTransition::run(
      [&] {
        m_theme = t;
        QElapsedTimer elapsed;
        elapsed.start();

        const bool light = t == app::Theme::Light;
        auto& designSystem = DesignSystem::instance();
        qint64 paletteMs = 0;
        qint64 schemeMs = 0;
        qint64 deliveryMs = 0;
        designSystem.updateLight(light, [&] {
          const QPalette nextPalette = designSystem.palette();
          qApp->setPalette(nextPalette);
          paletteMs = elapsed.elapsed();

          // Native controls use the application color scheme. Updating the
          // palette first lets Qt's internal theme refresh see identical resolved
          // roles and avoid a duplicate ApplicationPaletteChange.
          QGuiApplication::styleHints()->setColorScheme(light ? Qt::ColorScheme::Light : Qt::ColorScheme::Dark);
          QToolTip::setPalette(nextPalette);
          schemeMs = elapsed.elapsed();

          // Qt queues palette changes to qApp and then to QWindow / top-level QWidgets,
          // resetting frameless HWNDs to light. Flush both hops before consumers restore
          // the application's native appearance.
          QCoreApplication::sendPostedEvents(qApp, QEvent::ApplicationPaletteChange);
          QCoreApplication::sendPostedEvents(nullptr, QEvent::ApplicationPaletteChange);
          deliveryMs = elapsed.elapsed();
        });
        emit themeChanged(t);
        UWF_LOG_D("appearance") << "theme updated: paletteMs=" << paletteMs << " schemeMs=" << schemeMs - paletteMs << " deliveryMs=" << deliveryMs - schemeMs
                                << " consumersMs=" << elapsed.elapsed() - deliveryMs;
      },
      false);
}

void ThemeManager::applyStartupTheme(const std::optional<app::Theme> overrideTheme, SystemThemePreferences preferences) {
  ensureInitialized();
  m_readShellTheme = std::move(preferences.shell);
  refreshSystemTheme();
  m_override = overrideTheme;
  applyTheme(overrideTheme ? *overrideTheme : preferences.application());
}

void ThemeManager::toggle() { apply(current() == app::Theme::Dark ? app::Theme::Light : app::Theme::Dark); }

void ThemeManager::requestToggle() {
  m_requestedTheme = m_requestedTheme.value_or(current()) == app::Theme::Dark ? app::Theme::Light : app::Theme::Dark;
  AppearanceTransition::request(
      this,
      [this] {
        const auto theme = std::exchange(m_requestedTheme, std::nullopt);
        if (theme) apply(*theme);
      },
      [this] { return m_requestedTheme && *m_requestedTheme != current(); });
}

bool ThemeManager::eventFilter(QObject* object, QEvent* event) {
  if (object == qApp && event->type() == QEvent::ThemeChange && m_theme) {
    QToolTip::setPalette(DesignSystem::instance().palette());
  }
  return QObject::eventFilter(object, event);
}

bool ThemeManager::nativeEventFilter(const QByteArray& eventType, void* message, qintptr*) {
  if (platform::isThemeChangeEvent(eventType, message)) {
    DesignSystem::instance().setAnimationsEnabled(platform::animationsEnabled());
    refreshSystemTheme();
  }
  return false;
}

void ThemeManager::refreshSystemTheme() {
  if (!m_readShellTheme) return;
  const app::Theme next = m_readShellTheme();
  if (next == m_systemTheme) return;
  m_systemTheme = next;
  emit systemThemeChanged(next);
}

QColor ThemeManager::color(design::Color role) const { return DesignSystem::instance().color(role); }

QIcon ThemeManager::icon(const QString& resourcePath, Qt::Alignment align) const {
  const QColor fg = color(design::Color::Text);
  return iconWithColor(resourcePath, fg, align);
}

QIcon ThemeManager::iconWithColor(const QString& resourcePath, const QColor& fg, Qt::Alignment align) { return coloredSvgIcon(resourcePath, fg, align); }

}  // namespace uwf::ui

#include "moc_ThemeManager.cpp"
