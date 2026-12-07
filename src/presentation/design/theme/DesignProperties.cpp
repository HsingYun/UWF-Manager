// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#include "presentation/design/theme/DesignProperties.h"

#include <QAbstractScrollArea>
#include <QAction>
#include <QCoreApplication>
#include <QEvent>
#include <QFrame>
#include <QHeaderView>
#include <QLabel>
#include <QLineEdit>
#include <QListView>
#include <QPalette>
#include <QPlainTextEdit>
#include <QPointer>
#include <QScrollArea>
#include <QScrollBar>
#include <QTabBar>
#include <QTableView>
#include <QTextEdit>
#include <QTreeView>
#include <QVariant>
#include <QWidget>
#include <algorithm>

#include "presentation/design/theme/DesignSystem.h"

namespace uwf::ui {
namespace {

constexpr const char* kButtonRoleProp = "designRole";
constexpr const char* kButtonPaddingXProp = "designPaddingX";
constexpr const char* kButtonCheckedIconOnlyProp = "designCheckedIconOnly";
constexpr const char* kButtonTrailingIconProp = "designTrailingIcon";
constexpr const char* kButtonIconColorProp = "designIconColor";
constexpr const char* kButtonTextColorProp = "designTextColor";
constexpr const char* kTextVerticalReferenceProp = "designTextVerticalReference";
constexpr const char* kVerticalAlignmentOffsetProp = "designVerticalAlignmentOffset";
constexpr const char* kTextToneProp = "designTone";
constexpr const char* kTransparentSurfaceProp = "designTransparent";
constexpr const char* kPlainDocumentProp = "designPlainDocument";
constexpr const char* kSoftSurfaceProp = "designSoftSurface";
constexpr const char* kPlainPathFieldProp = "designPlainPathField";
constexpr const char* kThinScrollBarProp = "designThinScrollBar";
constexpr const char* kFieldExpandedProp = "designExpanded";
constexpr const char* kSpinBoxUnitProp = "unitText";
constexpr const char* kSpinBoxUnitChildProp = "designUnitChild";
constexpr const char* kProgressColorProp = "designProgressColor";
constexpr const char* kFocusRadiusProp = "designRadius";
constexpr const char* kFocusIndicatorProp = "designFocusIndicator";
constexpr const char* kMenuHeadingProp = "designMenuHeading";
constexpr const char* kTabKindProp = "designTabKind";
constexpr const char* kTabCompactProp = "designCompact";
constexpr const char* kAccentTabProp = "designAccentTab";
constexpr const char* kTabDecorationsProp = "designTabDecorations";
constexpr const char* kWindowDragSurfaceProp = "windowDragSurface";
constexpr const char* kNativeCaptionHoverProp = "nativeCaptionHover";
constexpr const char* kDialogSurfaceProp = "designDialogSurface";
constexpr const char* kDialogScrollHostProp = "dialogScrollHost";
constexpr const char* kToolTipRequiredProp = "toolTipRequired";
constexpr const char* kPopupSurfaceProp = "designPopupSurface";
constexpr const char* kSystemBackdropActiveProp = "systemBackdropActive";
constexpr const char* kSystemBackdropRequestedProp = "systemBackdropRequested";
constexpr const char* kSystemBackdropForceSolidProp = "systemBackdropForceSolid";
constexpr const char* kSystemBackdropConfiguredTypeProp = "systemBackdropConfiguredType";
constexpr const char* kTonePaletteSyncedProp = "_uwfTonePaletteSynced";
constexpr const char* kPathPaletteSyncedProp = "_uwfPathPaletteSynced";

ButtonRole readButtonRole(const QObject* object) {
  if (!object) return ButtonRole::Default;
  const auto value = object->property(kButtonRoleProp);
  return value.isValid() && value.userType() == qMetaTypeId<ButtonRole>() ? value.value<ButtonRole>() : ButtonRole::Default;
}

void syncPlainLabelTonePalette(QLabel* label) {
  if (!label || label->metaObject() != &QLabel::staticMetaObject) return;
  const auto role = textToneColor(textTone(label));
  if (!role) {
    label->setPalette(QPalette());
    return;
  }
  auto palette = label->palette();
  const QColor ink = DesignSystem::instance().color(*role);
  palette.setColor(QPalette::Active, QPalette::WindowText, ink);
  palette.setColor(QPalette::Inactive, QPalette::WindowText, ink);
  label->setPalette(palette);
}

void syncPlainPathPalette(QLineEdit* edit) {
  if (!edit) return;
  if (!isPlainPathField(edit)) {
    edit->setPalette(QPalette());
    return;
  }
  auto palette = edit->palette();
  const QColor ink = DesignSystem::instance().color(design::Color::Muted);
  palette.setColor(QPalette::Active, QPalette::Text, ink);
  palette.setColor(QPalette::Inactive, QPalette::Text, ink);
  edit->setPalette(palette);
}

void refreshTabBar(QTabBar* bar) {
  // FontChange clears QTabBar's cached tab sizes and relayouts without causing
  // QFocusFrame::eventFilter to hide an active keyboard focus ring.
  QEvent fontChange(QEvent::FontChange);
  QCoreApplication::sendEvent(bar, &fontChange);
}

}  // namespace

void setButtonRole(QWidget* widget, const ButtonRole role) {
  if (!widget || buttonRole(widget) == role) return;
  widget->setProperty(kButtonRoleProp, role == ButtonRole::Default ? QVariant{} : QVariant::fromValue(role));
  widget->updateGeometry();
  widget->update();
}

ButtonRole buttonRole(const QWidget* widget) { return readButtonRole(widget); }

void setActionRole(QAction* action, const ButtonRole role) {
  if (!action || actionRole(action) == role) return;
  action->setProperty(kButtonRoleProp, role == ButtonRole::Default ? QVariant{} : QVariant::fromValue(role));
}

ButtonRole actionRole(const QAction* action) { return readButtonRole(action); }

void setButtonPaddingX(QWidget* widget, const int padding) {
  if (!widget) return;
  const auto current = buttonPaddingX(widget);
  if (current && *current == padding) return;
  widget->setProperty(kButtonPaddingXProp, padding);
  widget->updateGeometry();
  widget->update();
}

std::optional<int> buttonPaddingX(const QWidget* widget) {
  if (!widget) return std::nullopt;
  const auto value = widget->property(kButtonPaddingXProp);
  return value.isValid() ? std::optional<int>(value.toInt()) : std::nullopt;
}

void setButtonCheckedIconOnly(QWidget* widget, const bool enabled) {
  if (!widget || isButtonCheckedIconOnly(widget) == enabled) return;
  widget->setProperty(kButtonCheckedIconOnlyProp, enabled ? QVariant(true) : QVariant{});
  widget->update();
}

bool isButtonCheckedIconOnly(const QWidget* widget) { return widget && widget->property(kButtonCheckedIconOnlyProp).toBool(); }

void setButtonTrailingIcon(QWidget* widget, const QIcon& icon) {
  if (!widget) return;
  const QIcon existing = buttonTrailingIcon(widget);
  if (existing.isNull() && icon.isNull()) return;
  if (!existing.isNull() && !icon.isNull() && existing.cacheKey() == icon.cacheKey()) return;
  widget->setProperty(kButtonTrailingIconProp, icon.isNull() ? QVariant{} : QVariant::fromValue(icon));
  widget->updateGeometry();
  widget->update();
}

QIcon buttonTrailingIcon(const QWidget* widget) { return widget ? widget->property(kButtonTrailingIconProp).value<QIcon>() : QIcon{}; }

void setButtonIconColorRole(QWidget* widget, const design::Color role) {
  if (!widget) return;
  const auto existing = widget->property(kButtonIconColorProp);
  if (existing.userType() == qMetaTypeId<design::Color>() && existing.value<design::Color>() == role) return;
  widget->setProperty(kButtonIconColorProp, QVariant::fromValue(role));
  widget->update();
}

void clearButtonIconColor(QWidget* widget) {
  if (!widget || !widget->property(kButtonIconColorProp).isValid()) return;
  widget->setProperty(kButtonIconColorProp, QVariant{});
  widget->update();
}

QColor buttonIconColor(const QWidget* widget) {
  if (!widget) return {};
  const auto value = widget->property(kButtonIconColorProp);
  if (!value.isValid() || value.userType() != qMetaTypeId<design::Color>()) return {};
  return DesignSystem::instance().color(value.value<design::Color>());
}

void setButtonTextColorRole(QWidget* widget, const design::Color role) {
  if (!widget) return;
  const auto existing = widget->property(kButtonTextColorProp);
  if (existing.userType() == qMetaTypeId<design::Color>() && existing.value<design::Color>() == role) return;
  widget->setProperty(kButtonTextColorProp, QVariant::fromValue(role));
  widget->update();
}

QColor buttonTextColor(const QWidget* widget) {
  if (!widget) return {};
  const auto value = widget->property(kButtonTextColorProp);
  if (!value.isValid() || value.userType() != qMetaTypeId<design::Color>()) return {};
  return DesignSystem::instance().color(value.value<design::Color>());
}

void setTextVerticalReference(QWidget* widget, const TextVerticalReference reference) {
  if (!widget || textVerticalReference(widget) == reference) return;
  widget->setProperty(kTextVerticalReferenceProp, QVariant::fromValue(reference));
  widget->update();
}

TextVerticalReference textVerticalReference(const QWidget* widget) {
  if (!widget) return TextVerticalReference::GlyphBounds;
  const auto value = widget->property(kTextVerticalReferenceProp);
  return value.isValid() ? value.value<TextVerticalReference>() : TextVerticalReference::GlyphBounds;
}

void setVerticalAlignmentOffset(QWidget* widget, const qreal offset) {
  if (!widget) return;
  if (qFuzzyCompare(verticalAlignmentOffset(widget) + 1.0, offset + 1.0)) return;
  widget->setProperty(kVerticalAlignmentOffsetProp, offset);
  widget->update();
}

qreal verticalAlignmentOffset(const QWidget* widget) { return widget ? widget->property(kVerticalAlignmentOffsetProp).toReal() : 0.0; }

std::optional<design::Color> textToneColor(const TextTone tone) {
  return tone == TextTone::Muted ? std::optional<design::Color>(design::Color::Muted) : std::nullopt;
}

void setTextTone(QWidget* widget, const TextTone tone) {
  if (!widget) return;
  if (textTone(widget) != tone) widget->setProperty(kTextToneProp, tone == TextTone::Default ? QVariant{} : QVariant::fromValue(tone));
  if (auto* label = qobject_cast<QLabel*>(widget); label && label->metaObject() == &QLabel::staticMetaObject) {
    syncPlainLabelTonePalette(label);
    if (tone != TextTone::Default && !label->property(kTonePaletteSyncedProp).toBool()) {
      label->setProperty(kTonePaletteSyncedProp, true);
      QObject::connect(&DesignSystem::instance(), &DesignSystem::changed, label, [target = QPointer<QLabel>(label)] { syncPlainLabelTonePalette(target); });
    }
  }
  widget->update();
}

TextTone textTone(const QWidget* widget) {
  if (!widget) return TextTone::Default;
  const auto value = widget->property(kTextToneProp);
  return value.isValid() && value.userType() == qMetaTypeId<TextTone>() ? value.value<TextTone>() : TextTone::Default;
}

bool isTextToneProperty(const QByteArrayView propertyName) { return propertyName == kTextToneProp; }

void syncScrollAreaSurface(QAbstractScrollArea* area) {
  if (!area) return;
  const bool soft = isSoftSurface(area);
  const bool plainDocument = isPlainDocumentSurface(area);
  const bool isItemView = qobject_cast<QListView*>(area) || qobject_cast<QTreeView*>(area) || qobject_cast<QTableView*>(area);
  const bool isTextEdit = qobject_cast<QTextEdit*>(area) || qobject_cast<QPlainTextEdit*>(area);
  const bool transparent = isTransparentSurface(area) || plainDocument || qobject_cast<QHeaderView*>(area) || (!soft && qobject_cast<QScrollArea*>(area));
  const bool frameless = qobject_cast<QScrollArea*>(area) || isItemView || (isTextEdit && plainDocument);
  if (frameless) area->setFrameShape(QFrame::NoFrame);
  if (transparent) {
    area->setAutoFillBackground(false);
    area->setAttribute(Qt::WA_StyledBackground, false);
    if (auto* viewport = area->viewport()) {
      viewport->setAutoFillBackground(false);
      viewport->setAttribute(Qt::WA_StyledBackground, false);
    }
  } else if (soft) {
    area->setBackgroundRole(QPalette::Midlight);
    area->setAutoFillBackground(false);
    area->setAttribute(Qt::WA_StyledBackground, true);
    if (auto* viewport = area->viewport()) {
      viewport->setBackgroundRole(QPalette::Midlight);
      viewport->setAutoFillBackground(false);
      viewport->setAttribute(Qt::WA_StyledBackground, true);
    }
  } else if (isItemView) {
    area->setBackgroundRole(QPalette::Base);
    area->setAutoFillBackground(false);
    area->setAttribute(Qt::WA_StyledBackground, false);
    if (auto* viewport = area->viewport()) {
      viewport->setBackgroundRole(QPalette::Base);
      viewport->setAutoFillBackground(false);
      viewport->setAttribute(Qt::WA_StyledBackground, true);
    }
  } else if (isTextEdit) {
    area->setBackgroundRole(QPalette::Base);
    area->setAutoFillBackground(true);
    area->setAttribute(Qt::WA_StyledBackground, false);
    if (auto* viewport = area->viewport()) {
      viewport->setBackgroundRole(QPalette::Base);
      viewport->setAutoFillBackground(true);
      viewport->setAttribute(Qt::WA_StyledBackground, false);
    }
  }
  area->update();
}

void setTransparentSurface(QAbstractScrollArea* area, const bool transparent) {
  if (!area) return;
  area->setProperty(kTransparentSurfaceProp, transparent ? QVariant(true) : QVariant{});
  syncScrollAreaSurface(area);
}

bool isTransparentSurface(const QWidget* widget) { return widget && widget->property(kTransparentSurfaceProp).toBool(); }

void setPlainDocumentSurface(QAbstractScrollArea* area, const bool plain) {
  if (!area) return;
  area->setProperty(kPlainDocumentProp, plain ? QVariant(true) : QVariant{});
  syncScrollAreaSurface(area);
}

bool isPlainDocumentSurface(const QWidget* widget) { return widget && widget->property(kPlainDocumentProp).toBool(); }

void setSoftSurface(QAbstractScrollArea* area, const bool soft) {
  if (!area) return;
  area->setProperty(kSoftSurfaceProp, soft ? QVariant(true) : QVariant{});
  syncScrollAreaSurface(area);
}

bool isSoftSurface(const QWidget* widget) { return widget && widget->property(kSoftSurfaceProp).toBool(); }

void setPlainPathField(QLineEdit* edit, const bool plain) {
  if (!edit) return;
  edit->setProperty(kPlainPathFieldProp, plain ? QVariant(true) : QVariant{});
  edit->setAutoFillBackground(false);
  edit->setFrame(!plain);
  syncPlainPathPalette(edit);
  if (plain && !edit->property(kPathPaletteSyncedProp).toBool()) {
    edit->setProperty(kPathPaletteSyncedProp, true);
    QObject::connect(&DesignSystem::instance(), &DesignSystem::changed, edit, [target = QPointer<QLineEdit>(edit)] { syncPlainPathPalette(target); });
  }
  edit->updateGeometry();
  edit->update();
}

bool isPlainPathField(const QWidget* widget) { return widget && widget->property(kPlainPathFieldProp).toBool(); }

void setThinScrollBar(QScrollBar* bar, const bool thin) {
  if (!bar || isThinScrollBar(bar) == thin) return;
  bar->setProperty(kThinScrollBarProp, thin ? QVariant(true) : QVariant{});
  bar->updateGeometry();
  bar->update();
}

bool isThinScrollBar(const QWidget* widget) { return widget && widget->property(kThinScrollBarProp).toBool(); }

void setFieldExpanded(QWidget* widget, const bool expanded) {
  if (!widget || isFieldExpanded(widget) == expanded) return;
  widget->setProperty(kFieldExpandedProp, expanded);
  widget->update();
}

bool isFieldExpanded(const QWidget* widget) { return widget && widget->property(kFieldExpandedProp).toBool(); }

void setSpinBoxUnit(QWidget* spinBox, const QString& unit, const bool childOwned) {
  if (!spinBox) return;
  spinBox->setProperty(kSpinBoxUnitProp, unit);
  spinBox->setProperty(kSpinBoxUnitChildProp, childOwned ? QVariant(true) : QVariant{});
  spinBox->updateGeometry();
  spinBox->update();
}

QString spinBoxUnit(const QWidget* widget) { return widget ? widget->property(kSpinBoxUnitProp).toString() : QString{}; }

bool isSpinBoxUnitChild(const QWidget* widget) { return widget && widget->property(kSpinBoxUnitChildProp).toBool(); }

void setProgressColor(QWidget* progress, const QColor& color) {
  if (!progress || progressColor(progress) == color) return;
  progress->setProperty(kProgressColorProp, color.isValid() ? QVariant::fromValue(color) : QVariant{});
  progress->update();
}

QColor progressColor(const QWidget* widget) { return widget ? widget->property(kProgressColorProp).value<QColor>() : QColor{}; }

void setFocusRadius(QWidget* widget, const qreal radius) {
  if (!widget) return;
  widget->setProperty(kFocusRadiusProp, radius);
  widget->update();
}

std::optional<qreal> focusRadius(const QWidget* widget) {
  if (!widget) return std::nullopt;
  const auto value = widget->property(kFocusRadiusProp);
  return value.isValid() ? std::optional<qreal>(value.toReal()) : std::nullopt;
}

void setFocusIndicatorEnabled(QWidget* widget, const bool enabled) {
  if (!widget) return;
  widget->setProperty(kFocusIndicatorProp, enabled ? QVariant(true) : QVariant{});
}

bool isFocusIndicatorEnabled(const QWidget* widget) { return widget && widget->property(kFocusIndicatorProp).toBool(); }

void setMenuHeading(QAction* action, const bool heading) {
  if (!action) return;
  action->setProperty(kMenuHeadingProp, heading ? QVariant(true) : QVariant{});
}

bool isMenuHeading(const QAction* action) { return action && action->property(kMenuHeadingProp).toBool(); }

void setTabKind(QTabBar* bar, const TabKind kind) {
  if (!bar) return;
  if (tabKind(bar) == kind && bar->property(kTabKindProp).userType() == qMetaTypeId<TabKind>()) return;
  bar->setProperty(kTabKindProp, QVariant::fromValue(kind));
  refreshTabBar(bar);
}

TabKind tabKind(const QWidget* widget) {
  if (!widget) return TabKind::Pages;
  const auto value = widget->property(kTabKindProp);
  return value.isValid() && value.userType() == qMetaTypeId<TabKind>() ? value.value<TabKind>() : TabKind::Pages;
}

void setTabCompact(QTabBar* bar, const bool compact) {
  if (!bar || isTabCompact(bar) == compact) return;
  bar->setProperty(kTabCompactProp, compact);
  refreshTabBar(bar);
}

bool isTabCompact(const QWidget* widget) { return widget && widget->property(kTabCompactProp).toBool(); }

void setAccentTab(QTabBar* bar, const int index) {
  if (!bar || accentTab(bar) == index) return;
  bar->setProperty(kAccentTabProp, index >= 0 ? QVariant(index) : QVariant{});
  bar->update();
}

int accentTab(const QWidget* widget) {
  if (!widget) return -1;
  const auto value = widget->property(kAccentTabProp);
  return value.isValid() ? value.toInt() : -1;
}

void setTabDecorations(QTabBar* bar, const QList<TabDecoration>& decorations) {
  if (!bar) return;
  const bool any =
      std::any_of(decorations.cbegin(), decorations.cend(), [](const TabDecoration& item) { return item.count >= 0 || !item.indicatorIcon.isEmpty(); });
  const auto existing = bar->property(kTabDecorationsProp);
  if (!any) {
    if (!existing.isValid()) return;
    bar->setProperty(kTabDecorationsProp, QVariant{});
    refreshTabBar(bar);
    return;
  }
  if (existing.isValid() && existing.userType() == qMetaTypeId<QList<TabDecoration>>() && existing.value<QList<TabDecoration>>() == decorations) return;
  bar->setProperty(kTabDecorationsProp, QVariant::fromValue(decorations));
  refreshTabBar(bar);
}

TabDecoration tabDecoration(const QWidget* widget, const int index) {
  if (!widget || index < 0) return {};
  const auto value = widget->property(kTabDecorationsProp);
  if (!value.isValid() || value.userType() != qMetaTypeId<QList<TabDecoration>>()) return {};
  const auto decorations = value.value<QList<TabDecoration>>();
  return index < decorations.size() ? decorations[index] : TabDecoration{};
}

void setWindowDragSurface(QWidget* widget, const bool enabled) {
  if (!widget) return;
  widget->setProperty(kWindowDragSurfaceProp, enabled ? QVariant(true) : QVariant{});
}

bool isWindowDragSurface(const QWidget* widget) { return widget && widget->property(kWindowDragSurfaceProp).toBool(); }

void setNativeCaptionHovered(QWidget* widget, const bool hovered) {
  if (!widget || isNativeCaptionHovered(widget) == hovered) return;
  widget->setProperty(kNativeCaptionHoverProp, hovered);
  widget->update();
}

bool isNativeCaptionHovered(const QWidget* widget) { return widget && widget->property(kNativeCaptionHoverProp).toBool(); }

void setDialogSurface(QWidget* dialog, const bool enabled) {
  if (!dialog) return;
  dialog->setProperty(kDialogSurfaceProp, enabled ? QVariant(true) : QVariant{});
  dialog->setAutoFillBackground(!enabled);
}

bool isDialogSurface(const QWidget* widget) { return widget && widget->property(kDialogSurfaceProp).toBool(); }

void setDialogScrollHost(QWidget* widget, const bool enabled) {
  if (!widget) return;
  widget->setProperty(kDialogScrollHostProp, enabled ? QVariant(true) : QVariant{});
}

bool isDialogScrollHost(const QWidget* widget) { return widget && widget->property(kDialogScrollHostProp).toBool(); }

void setToolTipRequired(QWidget* widget, const bool required) {
  if (!widget) return;
  widget->setProperty(kToolTipRequiredProp, required ? QVariant(true) : QVariant{});
}

bool isToolTipRequired(const QWidget* widget) { return widget && widget->property(kToolTipRequiredProp).toBool(); }

void setPopupSurfaceConfigured(QWidget* popup) {
  if (!popup) return;
  popup->setProperty(kPopupSurfaceProp, true);
}

bool isPopupSurfaceConfigured(const QWidget* popup) { return popup && popup->property(kPopupSurfaceProp).toBool(); }

void setSystemBackdropActive(QWidget* window, const bool active) {
  if (!window || isSystemBackdropActive(window) == active) return;
  window->setProperty(kSystemBackdropActiveProp, active);
}

bool isSystemBackdropActive(const QWidget* window) { return window && window->property(kSystemBackdropActiveProp).toBool(); }

bool isSystemBackdropActiveProperty(const QByteArrayView propertyName) { return propertyName == kSystemBackdropActiveProp; }

void setSystemBackdropRequested(QWidget* window, const bool requested) {
  if (!window || isSystemBackdropRequested(window) == requested) return;
  window->setProperty(kSystemBackdropRequestedProp, requested);
}

bool isSystemBackdropRequested(const QWidget* window) { return window && window->property(kSystemBackdropRequestedProp).toBool(); }

void setSystemBackdropForceSolid(QWidget* window, const bool forceSolid) {
  if (!window || isSystemBackdropForceSolid(window) == forceSolid) return;
  window->setProperty(kSystemBackdropForceSolidProp, forceSolid);
}

bool isSystemBackdropForceSolid(const QWidget* window) { return window && window->property(kSystemBackdropForceSolidProp).toBool(); }

void setSystemBackdropConfiguredType(QWidget* window, const int type) {
  if (!window) return;
  window->setProperty(kSystemBackdropConfiguredTypeProp, type);
}

int systemBackdropConfiguredType(const QWidget* window) { return window ? window->property(kSystemBackdropConfiguredTypeProp).toInt() : 0; }

void setAccessibleLabel(QWidget* widget, const QString& name) {
  if (!widget) return;
#if QT_CONFIG(accessibility)
  if (widget->accessibleName() != name) widget->setAccessibleName(name);
#else
  (void)name;
#endif
}

QString accessibleLabel(const QWidget* widget) {
  if (!widget) return {};
#if QT_CONFIG(accessibility)
  return widget->accessibleName();
#else
  return {};
#endif
}

void setAccessibleDetails(QWidget* widget, const QString& description) {
  if (!widget) return;
#if QT_CONFIG(accessibility)
  if (widget->accessibleDescription() != description) widget->setAccessibleDescription(description);
#else
  (void)description;
#endif
}

}  // namespace uwf::ui
