// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#include "presentation/controls/inputs/NumberBox.h"

#include <QEvent>
#include <QLineEdit>
#include <QResizeEvent>
#include <QScopedValueRollback>
#include <QWheelEvent>
#include <algorithm>

#include "design/DesignTokens.h"
#include "presentation/controls/text/TextLabel.h"
#include "presentation/design/theme/DesignProperties.h"

namespace uwf::ui {
namespace {
constexpr int kRightPadding = 8;
constexpr int kSpinButtonsReserve = 22;
}  // namespace

NumberBox::NumberBox(QWidget* parent) : QDoubleSpinBox(parent) {
  // Every uint32 value is exactly representable as a double. Keep integer
  // editing while avoiding QSpinBox's signed-int range restriction.
  setFocusPolicy(Qt::StrongFocus);
  setDecimals(0);
  setSingleStep(1);
  setButtonSymbols(QAbstractSpinBox::NoButtons);
  // Numeric values and Latin units form one LTR field even in an RTL form.
  setLayoutDirection(Qt::LeftToRight);
  setAlignment(Qt::AlignLeft | Qt::AlignVCenter);
  setSpinBoxUnit(this, {}, true);
  m_unit = new TextLabel({}, TextStyle::Eyebrow, this);
  m_unit->setObjectName(QStringLiteral("numberUnit"));
  m_unit->setColorRole(design::Color::Muted);
  m_unit->setLayoutDirection(Qt::LeftToRight);
  m_unit->setAlignment(Qt::AlignRight | Qt::AlignAbsolute | Qt::AlignVCenter);
  m_unit->setVerticalReference(TextVerticalReference::FontMetrics);
  m_unit->setAttribute(Qt::WA_TransparentForMouseEvents);
  placeFields();
}
void NumberBox::setUnit(const QString& text) {
  setSuffix({});
  m_unit->setText(text);
  m_unit->setVisible(!text.isEmpty());
  setSpinBoxUnit(this, text, true);
  placeFields();
}
void NumberBox::resizeEvent(QResizeEvent* event) {
  QDoubleSpinBox::resizeEvent(event);
  placeFields();
}
void NumberBox::changeEvent(QEvent* event) {
  QDoubleSpinBox::changeEvent(event);
  if (event->type() == QEvent::LayoutDirectionChange || event->type() == QEvent::LocaleChange || event->type() == QEvent::StyleChange ||
      event->type() == QEvent::FontChange)
    placeFields();
}
void NumberBox::wheelEvent(QWheelEvent* event) {
  if (isReadOnly() || (!hasFocus() && !(lineEdit() && lineEdit()->hasFocus()))) {
    event->ignore();
    return;
  }
  QDoubleSpinBox::wheelEvent(event);
}
void NumberBox::placeFields() {
  if (!m_unit || m_placingFields) return;
  const QScopedValueRollback placing(m_placingFields, true);
  if (layoutDirection() != Qt::LeftToRight) setLayoutDirection(Qt::LeftToRight);
  const int rightReserve = buttonSymbols() == NoButtons ? kRightPadding : kSpinButtonsReserve;
  const int unitWidth = m_unit->text().isEmpty() ? 0 : m_unit->sizeHint().width();
  const int unitX = std::max(0, width() - rightReserve - unitWidth);
  m_unit->setGeometry(unitX, 1, unitWidth, std::max(0, height() - 2));
  auto* edit = lineEdit();
  edit->setLayoutDirection(Qt::LeftToRight);
  edit->setAlignment(Qt::AlignLeft | Qt::AlignAbsolute | Qt::AlignVCenter);
  const int editRight = m_unit->text().isEmpty() ? width() - rightReserve : unitX - 8;
  edit->setGeometry(10, 1, std::max(0, editRight - 10), std::max(0, height() - 2));
  m_unit->raise();
}
QSize NumberBox::sizeHint() const {
  const int valueWidth = std::max(fontMetrics().horizontalAdvance(prefix() + textFromValue(minimum()) + suffix()),
                                  fontMetrics().horizontalAdvance(prefix() + textFromValue(maximum()) + suffix()));
  const auto unit = spinBoxUnit(this);
  auto unitFont = font();
  unitFont.setPixelSize(11);
  const int extra = unit.isEmpty() ? 0 : (m_unit ? m_unit->sizeHint().width() : QFontMetrics(unitFont).horizontalAdvance(unit)) + 10;
  return {valueWidth + design::fieldPaddingX * 2 + extra + (buttonSymbols() == NoButtons ? 0 : kSpinButtonsReserve),
          std::max(design::fieldHeight, fontMetrics().height() + 12)};
}
QSize NumberBox::minimumSizeHint() const {
  auto result = sizeHint();
  const auto metrics = fontMetrics();
  const int rangeWidth = std::max(metrics.horizontalAdvance(textFromValue(minimum())), metrics.horizontalAdvance(textFromValue(maximum())));
  const int floorWidth = metrics.horizontalAdvance(QStringLiteral("0000"));
  result.setWidth(result.width() - std::max(0, rangeWidth - floorWidth));
  result.setHeight(metrics.height() + 2);
  return result;
}
}  // namespace uwf::ui
#include "moc_NumberBox.cpp"
