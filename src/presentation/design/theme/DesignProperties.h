// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#pragma once

#include <QByteArrayView>
#include <QColor>
#include <QIcon>
#include <QList>
#include <QMetaType>
#include <QString>
#include <optional>

#include "design/DesignTokens.h"
#include "presentation/design/painting/TextPainting.h"

class QAbstractScrollArea;
class QAction;
class QLineEdit;
class QScrollBar;
class QTabBar;
class QWidget;

namespace uwf::ui {

enum class ButtonRole {
  Default,
  Secondary,
  Primary,
  Destructive,
  DestructiveSecondary,
  DangerQuiet,
  Quiet,
  Link,
  Close,
};

enum class TextTone {
  Default,
  Muted,
};

enum class TabKind {
  Pages,
  Volumes,
  Entries,
};

struct TabDecoration {
  int count = -1;
  QString indicatorIcon;
  bool operator==(const TabDecoration&) const = default;
};

// Buttons & actions
void setButtonRole(QWidget* widget, ButtonRole role);
[[nodiscard]] ButtonRole buttonRole(const QWidget* widget);
void setActionRole(QAction* action, ButtonRole role);
[[nodiscard]] ButtonRole actionRole(const QAction* action);
void setButtonPaddingX(QWidget* widget, int padding);
[[nodiscard]] std::optional<int> buttonPaddingX(const QWidget* widget);
void setButtonCheckedIconOnly(QWidget* widget, bool enabled = true);
[[nodiscard]] bool isButtonCheckedIconOnly(const QWidget* widget);
void setButtonTrailingIcon(QWidget* widget, const QIcon& icon);
[[nodiscard]] QIcon buttonTrailingIcon(const QWidget* widget);
void setButtonIconColorRole(QWidget* widget, design::Color role);
void clearButtonIconColor(QWidget* widget);
[[nodiscard]] QColor buttonIconColor(const QWidget* widget);
void setButtonTextColorRole(QWidget* widget, design::Color role);
[[nodiscard]] QColor buttonTextColor(const QWidget* widget);
void setTextVerticalReference(QWidget* widget, TextVerticalReference reference);
[[nodiscard]] TextVerticalReference textVerticalReference(const QWidget* widget);
void setVerticalAlignmentOffset(QWidget* widget, qreal offset);
[[nodiscard]] qreal verticalAlignmentOffset(const QWidget* widget);

// Text, surfaces, fields & scrollbars
void setTextTone(QWidget* widget, TextTone tone);
[[nodiscard]] TextTone textTone(const QWidget* widget);
[[nodiscard]] bool isTextToneProperty(QByteArrayView propertyName);
[[nodiscard]] std::optional<design::Color> textToneColor(TextTone tone);
void syncScrollAreaSurface(QAbstractScrollArea* area);
void setTransparentSurface(QAbstractScrollArea* area, bool transparent = true);
[[nodiscard]] bool isTransparentSurface(const QWidget* widget);
void setPlainDocumentSurface(QAbstractScrollArea* area, bool plain = true);
[[nodiscard]] bool isPlainDocumentSurface(const QWidget* widget);
void setSoftSurface(QAbstractScrollArea* area, bool soft = true);
[[nodiscard]] bool isSoftSurface(const QWidget* widget);
void setPlainPathField(QLineEdit* edit, bool plain = true);
[[nodiscard]] bool isPlainPathField(const QWidget* widget);
void setThinScrollBar(QScrollBar* bar, bool thin = true);
[[nodiscard]] bool isThinScrollBar(const QWidget* widget);
void setFieldExpanded(QWidget* widget, bool expanded);
[[nodiscard]] bool isFieldExpanded(const QWidget* widget);
void setSpinBoxUnit(QWidget* spinBox, const QString& unit, bool childOwned = false);
[[nodiscard]] QString spinBoxUnit(const QWidget* widget);
[[nodiscard]] bool isSpinBoxUnitChild(const QWidget* widget);
void setProgressColor(QWidget* progress, const QColor& color);
[[nodiscard]] QColor progressColor(const QWidget* widget);

// Focus, menus, tabs & windows
void setFocusRadius(QWidget* widget, qreal radius);
[[nodiscard]] std::optional<qreal> focusRadius(const QWidget* widget);
void setFocusIndicatorEnabled(QWidget* widget, bool enabled = true);
[[nodiscard]] bool isFocusIndicatorEnabled(const QWidget* widget);
void setMenuHeading(QAction* action, bool heading = true);
[[nodiscard]] bool isMenuHeading(const QAction* action);
void setTabKind(QTabBar* bar, TabKind kind);
[[nodiscard]] TabKind tabKind(const QWidget* widget);
void setTabCompact(QTabBar* bar, bool compact);
[[nodiscard]] bool isTabCompact(const QWidget* widget);
void setAccentTab(QTabBar* bar, int index);
[[nodiscard]] int accentTab(const QWidget* widget);
void setTabDecorations(QTabBar* bar, const QList<TabDecoration>& decorations);
[[nodiscard]] TabDecoration tabDecoration(const QWidget* widget, int index);
void setWindowDragSurface(QWidget* widget, bool enabled = true);
[[nodiscard]] bool isWindowDragSurface(const QWidget* widget);
void setNativeCaptionHovered(QWidget* widget, bool hovered);
[[nodiscard]] bool isNativeCaptionHovered(const QWidget* widget);
void setDialogSurface(QWidget* dialog, bool enabled = true);
[[nodiscard]] bool isDialogSurface(const QWidget* widget);
void setDialogScrollHost(QWidget* widget, bool enabled = true);
[[nodiscard]] bool isDialogScrollHost(const QWidget* widget);
void setToolTipRequired(QWidget* widget, bool required = true);
[[nodiscard]] bool isToolTipRequired(const QWidget* widget);
void setPopupSurfaceConfigured(QWidget* popup);
[[nodiscard]] bool isPopupSurfaceConfigured(const QWidget* popup);
void setSystemBackdropActive(QWidget* window, bool active);
[[nodiscard]] bool isSystemBackdropActive(const QWidget* window);
[[nodiscard]] bool isSystemBackdropActiveProperty(QByteArrayView propertyName);
void setSystemBackdropRequested(QWidget* window, bool requested);
[[nodiscard]] bool isSystemBackdropRequested(const QWidget* window);
void setSystemBackdropForceSolid(QWidget* window, bool forceSolid);
[[nodiscard]] bool isSystemBackdropForceSolid(const QWidget* window);
void setSystemBackdropConfiguredType(QWidget* window, int type);
[[nodiscard]] int systemBackdropConfiguredType(const QWidget* window);
void setAccessibleLabel(QWidget* widget, const QString& name);
[[nodiscard]] QString accessibleLabel(const QWidget* widget);
void setAccessibleDetails(QWidget* widget, const QString& description);

}  // namespace uwf::ui

Q_DECLARE_METATYPE(uwf::ui::ButtonRole)
Q_DECLARE_METATYPE(uwf::ui::TextTone)
Q_DECLARE_METATYPE(uwf::ui::TabKind)
Q_DECLARE_METATYPE(uwf::ui::TabDecoration)
Q_DECLARE_METATYPE(QList<uwf::ui::TabDecoration>)
Q_DECLARE_METATYPE(uwf::ui::design::Color)
