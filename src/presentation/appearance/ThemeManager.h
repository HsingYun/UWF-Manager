// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#pragma once

#include <QAbstractNativeEventFilter>
#include <QIcon>
#include <QObject>
#include <QSize>
#include <QString>
#include <functional>
#include <optional>

#include "application/settings/UiPreferences.h"
#include "design/DesignTokens.h"

namespace uwf::ui {

namespace detail {
struct ThemeManagerHolder;
}

struct SystemThemePreferences {
  std::function<app::Theme()> application;
  std::function<app::Theme()> shell;
};

// GUI-thread owner of the application palette, style and themed assets.
class ThemeManager : public QObject, private QAbstractNativeEventFilter {
  Q_OBJECT
  friend struct detail::ThemeManagerHolder;

 public:
  static ThemeManager& instance();
  ~ThemeManager() override;

  // Idempotent application-style and platform-hook bootstrap; called automatically
  // by apply() and applyStartupTheme() rather than during lazy singleton construction.
  void initialize();

  [[nodiscard]] app::Theme current() const { return m_theme.value_or(app::Theme::Dark); }
  [[nodiscard]] std::optional<app::Theme> configuredOverride() const { return m_override; }
  [[nodiscard]] bool isLight() const { return current() == app::Theme::Light; }
  [[nodiscard]] app::Theme systemTheme() const { return m_systemTheme; }

  void apply(app::Theme t);
  // The application preference is used at startup. Shell surfaces follow the host independently.
  void applyStartupTheme(std::optional<app::Theme> overrideTheme, SystemThemePreferences preferences);
  void toggle();
  void requestToggle();

  // Recolors the SVG foreground marker (#E8EAED); align positions it within the icon slot.
  [[nodiscard]] QIcon icon(const QString& resourcePath, Qt::Alignment align = Qt::AlignLeft | Qt::AlignVCenter) const;

  static QIcon iconWithColor(const QString& resourcePath, const QColor& fg, Qt::Alignment align = Qt::AlignLeft | Qt::AlignVCenter);

  [[nodiscard]] QColor color(design::Color role) const;

 signals:
  // Fully qualified parameter names preserve type identity in queued connections.
  void themeChanged(uwf::app::Theme t);
  void systemThemeChanged(uwf::app::Theme t);

 private:
  ThemeManager() = default;
  void ensureInitialized();
  bool eventFilter(QObject* object, QEvent* event) override;
  bool nativeEventFilter(const QByteArray& eventType, void* message, qintptr* result) override;
  void applyTheme(app::Theme t);
  void refreshSystemTheme();

  bool m_initialized = false;
  bool m_appFilterInstalled = false;
  bool m_nativeFilterInstalled = false;
  std::optional<app::Theme> m_theme;
  std::optional<app::Theme> m_override;
  app::Theme m_systemTheme = app::Theme::Dark;
  std::function<app::Theme()> m_readShellTheme;
  std::optional<app::Theme> m_requestedTheme;
};

}  // namespace uwf::ui
