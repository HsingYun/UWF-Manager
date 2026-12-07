// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#include "presentation/controls/inputs/SelectBox.h"

#if QT_CONFIG(accessibility)
#include <QAccessible>
#include <QAccessibleWidget>
#endif
#include <QApplication>
#include <QCursor>
#include <QHideEvent>
#include <QItemSelectionModel>
#include <QKeyEvent>
#include <QListView>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QPersistentModelIndex>
#include <QScreen>
#include <QScrollBar>
#include <QSignalBlocker>
#include <QStyleOptionComboBox>
#include <QStylePainter>
#include <QStyledItemDelegate>
#include <QVBoxLayout>
#include <QWheelEvent>
#include <algorithm>
#include <cstdint>
#include <utility>

#include "presentation/design/controls/ControlShape.h"
#include "presentation/design/controls/FocusIndicator.h"
#include "presentation/design/painting/IconPainting.h"
#include "presentation/design/painting/ItemHighlight.h"
#include "presentation/design/painting/TextPainting.h"
#include "presentation/design/surfaces/PopupAppearance.h"
#include "presentation/design/surfaces/PopupPlacement.h"
#include "presentation/design/theme/DesignProperties.h"
#include "presentation/design/theme/DesignSystem.h"

namespace uwf::ui {
namespace {
void installSelectBoxAccessibility() {
#if QT_CONFIG(accessibility)
  static bool installed = false;
  if (installed) return;
  installed = true;
  QAccessible::installFactory([](const QString& classname, QObject* object) -> QAccessibleInterface* {
    if (classname != QLatin1String("uwf::ui::SelectBox")) return nullptr;
    auto* select = qobject_cast<SelectBox*>(object);
    if (!select) return nullptr;
    class SelectBoxAccessible final : public QAccessibleWidget {
     public:
      explicit SelectBoxAccessible(SelectBox* combo) : QAccessibleWidget(combo, QAccessible::ComboBox) {}
      int childCount() const override {
        const auto* combo = static_cast<const SelectBox*>(widget());
        return combo && combo->isPopupVisible() && combo->optionsView() ? 1 : 0;
      }
      QAccessibleInterface* child(const int index) const override {
        const auto* combo = static_cast<const SelectBox*>(widget());
        if (index == 0 && combo && combo->isPopupVisible() && combo->optionsView()) return QAccessible::queryAccessibleInterface(combo->optionsView());
        return nullptr;
      }
      int indexOfChild(const QAccessibleInterface* iface) const override {
        const auto* combo = static_cast<const SelectBox*>(widget());
        if (iface && combo && combo->isPopupVisible() && combo->optionsView() && iface->object() == combo->optionsView()) return 0;
        return -1;
      }
      QString text(const QAccessible::Text type) const override {
        const auto* combo = static_cast<const SelectBox*>(widget());
        if (!combo) return {};
        if (type == QAccessible::Value) return combo->currentText();
        return QAccessibleWidget::text(type);
      }
      QAccessible::State state() const override {
        const auto* combo = static_cast<const SelectBox*>(widget());
        if (!combo) return {};
        auto st = QAccessibleWidget::state();
        const bool open = combo->isPopupVisible();
        st.expandable = true;
        st.expanded = open;
        st.collapsed = !open;
        st.hasPopup = true;
        return st;
      }
      QStringList actionNames() const override {
        const auto* combo = static_cast<const SelectBox*>(widget());
        if (!combo) return {};
        QStringList names;
        if (combo->isEnabled()) names << showMenuAction() << pressAction();
        const QStringList baseActions = QAccessibleWidget::actionNames();
        for (const auto& name : baseActions)
          if (!names.contains(name)) names << name;
        return names;
      }
      void doAction(const QString& actionName) override {
        auto* combo = static_cast<SelectBox*>(widget());
        if (!combo || !combo->isEnabled()) return;
        if (actionName == showMenuAction() || actionName == pressAction()) {
          if (combo->isPopupVisible())
            combo->hidePopup();
          else
            combo->showPopup();
        } else {
          QAccessibleWidget::doAction(actionName);
        }
      }
    };
    return new SelectBoxAccessible(select);
  });
#endif
}

class OptionDelegate final : public QStyledItemDelegate {
 public:
  explicit OptionDelegate(SelectBox* owner) : QStyledItemDelegate(owner), m_owner(owner) {}
  QSize sizeHint(const QStyleOptionViewItem& option, const QModelIndex& index) const override {
    QFont font = option.font;
    font.setPixelSize(13);
    return {QFontMetrics(font).horizontalAdvance(index.data().toString()) + 70, design::menuRowHeight};
  }
  void paint(QPainter* painter, const QStyleOptionViewItem& option, const QModelIndex& index) const override {
    using design::Color;
    auto& system = DesignSystem::instance();
    painter->save();
    const bool enabled = index.flags().testFlag(Qt::ItemIsEnabled);
    if (!enabled) painter->setOpacity(.4);
    const bool active =
        enabled && (option.state.testFlag(QStyle::State_MouseOver) || (FocusIndicator::keyboardNavigation() && option.state.testFlag(QStyle::State_Selected)));
    const qreal highlight = ItemHighlight::opacity(option.widget, static_cast<std::uint64_t>(index.row()), active);
    paintControlShape(*painter, option.rect, 4, DesignSystem::mix(Qt::transparent, system.color(Color::Hover), highlight));
    QFont font = option.font;
    font.setPixelSize(13);
    painter->setFont(font);
    painter->setPen(system.color(Color::Text));
    const bool rtl = option.direction == Qt::RightToLeft;
    const QRect label = option.rect.adjusted(rtl ? 35 : 10, 0, rtl ? -10 : -35, 0);
    const auto textInk = paintTextLine(*painter, label, QFontMetrics(font).elidedText(index.data().toString(), Qt::ElideRight, label.width()), font);
    if (index.row() == m_owner->currentIndex()) {
      const qreal left = rtl ? option.rect.left() + 10 : option.rect.right() - 24;
      const qreal top = (textInk.isEmpty() ? QRectF(option.rect).center().y() : textInk.center().y()) - 7.5;
      QPainterPath check;
      check.moveTo(left + 3.125, top + 7.5);
      check.lineTo(left + 5.625, top + 10);
      check.lineTo(left + 11.875, top + 3.75);
      paintIconPath(*painter, check, QRectF(left, top, 15, 15), system.color(Color::Muted), 1.1);
    }
    painter->restore();
  }

 private:
  SelectBox* m_owner;
};
}  // namespace
class SelectPopup final : public QWidget {
 public:
  explicit SelectPopup(SelectBox* owner) : QWidget(owner, Qt::Popup | Qt::FramelessWindowHint | Qt::NoDropShadowWindowHint), m_owner(owner) {
    configurePopupAppearance(this);
    bindPopupToAnchor(this, owner);
    setObjectName(QStringLiteral("designSelectPopup"));
  }
  void detachOwner() { m_owner.clear(); }

 protected:
  void mousePressEvent(QMouseEvent* event) override {
    if (m_owner && !rect().contains(event->position().toPoint())) {
      const QPoint ownerPos = m_owner->mapFromGlobal(event->globalPosition().toPoint());
      if (m_owner->rect().contains(ownerPos)) setAttribute(Qt::WA_NoMouseReplay);
    }
    hide();
    event->accept();
  }
  void paintEvent(QPaintEvent*) override {
    QPainter painter(this);
    paintPopupSurface(painter, rect());
  }
  void hideEvent(QHideEvent* event) override {
    QWidget::hideEvent(event);
    if (m_owner) m_owner->hidePopup();
  }

 private:
  QPointer<SelectBox> m_owner;
};
class SelectOptionsView final : public QListView {
 public:
  SelectOptionsView(SelectBox* owner, QWidget* parent) : QListView(parent), m_owner(owner) {}

 protected:
  void mousePressEvent(QMouseEvent* event) override {
    m_pressedIndex = event->button() == Qt::LeftButton ? indexAt(event->position().toPoint()) : QModelIndex{};
    QListView::mousePressEvent(event);
  }
  void mouseReleaseEvent(QMouseEvent* event) override {
    const QPoint pos = event->position().toPoint();
    const QPersistentModelIndex pressed = std::exchange(m_pressedIndex, {});
    const QPersistentModelIndex released =
        event->button() == Qt::LeftButton && viewport()->rect().contains(pos) ? QPersistentModelIndex(indexAt(pos)) : QPersistentModelIndex{};
    const QPointer<SelectBox> owner = m_owner;
    QListView::mouseReleaseEvent(event);
    if (owner && released.isValid() && released == pressed && released.flags().testFlag(Qt::ItemIsEnabled) && released.flags().testFlag(Qt::ItemIsSelectable)) {
      owner->acceptIndex(released);
    }
  }
  void hideEvent(QHideEvent* event) override {
    m_pressedIndex = QPersistentModelIndex{};
    QListView::hideEvent(event);
  }

 private:
  QPointer<SelectBox> m_owner;
  QPersistentModelIndex m_pressedIndex;
};
SelectBox::SelectBox(QWidget* parent) : QComboBox(parent) {
  installSelectBoxAccessibility();
  setFocusPolicy(Qt::StrongFocus);
  setCursor(Qt::PointingHandCursor);
  setSizeAdjustPolicy(QComboBox::AdjustToContents);
}
SelectBox::~SelectBox() {
  if (m_popup) {
    m_popup->detachOwner();
    m_popup->hide();
  }
}
bool SelectBox::isPopupVisible() const { return m_popup && m_popup->isVisible(); }
void SelectBox::syncPopupAttributes() {
  if (!m_popup || !m_options) return;
  m_popup->setLayoutDirection(layoutDirection());
  m_options->setLayoutDirection(layoutDirection());
  m_options->setFont(font());
}
void SelectBox::showPopup() {
  if (!isEnabled() || count() == 0) return;
  if (!m_popup) {
    m_popup = new SelectPopup(this);
    auto* layout = new QVBoxLayout(m_popup);
    layout->setContentsMargins(6, 6, 6, 6);
    layout->setSpacing(0);
    m_options = new SelectOptionsView(this, m_popup);
    m_options->setObjectName(QStringLiteral("selectOptions"));
    m_options->setContextMenuPolicy(Qt::NoContextMenu);
    m_options->setFrameShape(QFrame::NoFrame);
    // The popup sizes its viewport from the visible option count. A list's
    // default minimum height would add an unselectable area below a single row.
    m_options->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Ignored);
    m_options->setAutoScroll(false);
    m_options->setEditTriggers(QAbstractItemView::NoEditTriggers);
    m_options->setSelectionMode(QAbstractItemView::SingleSelection);
    m_options->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    m_options->setMouseTracking(true);
    m_options->setUniformItemSizes(false);
    m_options->setItemDelegate(new OptionDelegate(this));
    m_popup->installEventFilter(this);
    m_options->installEventFilter(this);
    m_options->viewport()->installEventFilter(this);
    layout->addWidget(m_options);
    connect(m_options, &QListView::entered, this, [this](const QModelIndex& index) {
      if (index.isValid() && index.flags().testFlag(Qt::ItemIsEnabled)) m_options->setCurrentIndex(index);
    });
  }
  syncPopupAttributes();
  if (m_options->model() != model()) {
    m_options->setModel(model());
    connect(m_options->selectionModel(), &QItemSelectionModel::currentChanged, this, [this](const QModelIndex& index) {
      if (!index.isValid()) return;
      const int row = index.row();
      const QString text = index.data().toString();
      const QPointer<SelectBox> self(this);
      emit highlighted(row);
      if (self) emit textHighlighted(text);
    });
  }
  m_options->setRootIndex(rootModelIndex());
  m_options->setModelColumn(modelColumn());
  {
    const QSignalBlocker blocker(m_options->selectionModel());
    m_options->setCurrentIndex(model()->index(currentIndex(), modelColumn(), rootModelIndex()));
  }
  const auto* display = screen();
  if (!display) return;
  const auto available = display->availableGeometry();
  const int rows = std::min(count(), maxVisibleItems());
  const int popupHeight = std::min(rows * design::menuRowHeight + 12, available.height());
  const int scrollbarWidth = count() > (popupHeight - 12) / design::menuRowHeight ? m_options->verticalScrollBar()->sizeHint().width() : 0;
  int popupWidth = std::max(120, width());
  for (int row = 0; row < count(); ++row)
    popupWidth = std::max(popupWidth, m_options->sizeHintForIndex(model()->index(row, modelColumn(), rootModelIndex())).width() + 12 + scrollbarWidth);
  popupWidth = std::min(popupWidth, available.width());
  m_popup->setGeometry(anchoredPopupGeometry(QRect(mapToGlobal(QPoint()), size()), QSize(popupWidth, popupHeight), available, layoutDirection()));
#if QT_CONFIG(accessibility)
  const bool wasOpen = isPopupVisible() || isFieldExpanded(this);
#endif
  setFieldExpanded(this, true);
  m_popup->show();
  m_options->setFocus(Qt::PopupFocusReason);
  m_options->scrollTo(m_options->currentIndex());
  update();
#if QT_CONFIG(accessibility)
  if (!wasOpen && QAccessible::isActive()) {
    QAccessible::State changed;
    changed.expanded = true;
    changed.collapsed = true;
    QAccessibleStateChangeEvent ev(this, changed);
    QAccessible::updateAccessibility(&ev);
  }
#endif
}
void SelectBox::hidePopup() {
#if QT_CONFIG(accessibility)
  const bool wasOpen = isPopupVisible() || isFieldExpanded(this);
#endif
  setFieldExpanded(this, false);
  if (isPopupVisible()) m_popup->hide();
  QComboBox::hidePopup();
  m_pointerDown = false;
  m_hovered = rect().contains(mapFromGlobal(QCursor::pos()));
  update();
#if QT_CONFIG(accessibility)
  if (wasOpen && QAccessible::isActive()) {
    QAccessible::State changed;
    changed.expanded = true;
    changed.collapsed = true;
    QAccessibleStateChangeEvent ev(this, changed);
    QAccessible::updateAccessibility(&ev);
  }
#endif
}
void SelectBox::acceptIndex(const QModelIndex& index) {
  if (!isEnabled()) {
    hidePopup();
    return;
  }
  if (!index.isValid() || !index.flags().testFlag(Qt::ItemIsEnabled) || !index.flags().testFlag(Qt::ItemIsSelectable)) return;
  const int row = index.row();
  const QString text = index.data().toString();
  const QPointer<SelectBox> self(this);
  hidePopup();
  if (!self) return;
  setCurrentIndex(row);
  if (!self) return;
  emit activated(row);
  if (self) emit textActivated(text);
}
void SelectBox::paintEvent(QPaintEvent*) {
  QStylePainter painter(this);
  QStyleOptionComboBox option;
  initStyleOption(&option);
  option.state.setFlag(QStyle::State_Sunken, m_pointerDown);
  option.state.setFlag(QStyle::State_MouseOver, m_hovered);
  painter.drawComplexControl(QStyle::CC_ComboBox, option);
  painter.drawControl(QStyle::CE_ComboBoxLabel, option);
}
void SelectBox::keyPressEvent(QKeyEvent* event) {
  if ((event->key() == Qt::Key_Up || event->key() == Qt::Key_Down) && event->modifiers() == Qt::AltModifier) {
    showPopup();
    event->accept();
    return;
  }
  QComboBox::keyPressEvent(event);
}
void SelectBox::wheelEvent(QWheelEvent* event) {
  if (!hasFocus() || isPopupVisible()) {
    event->ignore();
    return;
  }
  QComboBox::wheelEvent(event);
}
void SelectBox::mousePressEvent(QMouseEvent* event) {
  if (isEditable() || event->button() != Qt::LeftButton) {
    QComboBox::mousePressEvent(event);
    return;
  }
  m_pointerDown = true;
  m_hovered = true;
  showPopup();
  event->accept();
  update();
}
void SelectBox::mouseReleaseEvent(QMouseEvent* event) {
  m_pointerDown = false;
  if (isEditable())
    QComboBox::mouseReleaseEvent(event);
  else
    event->accept();
  update();
}
void SelectBox::enterEvent(QEnterEvent* event) {
  m_hovered = true;
  QComboBox::enterEvent(event);
  update();
}
void SelectBox::leaveEvent(QEvent* event) {
  m_hovered = false;
  QComboBox::leaveEvent(event);
  update();
}
void SelectBox::changeEvent(QEvent* event) {
  QComboBox::changeEvent(event);
  if (event->type() == QEvent::EnabledChange) {
    if (!isEnabled()) hidePopup();
    m_hovered = isEnabled() && rect().contains(mapFromGlobal(QCursor::pos()));
    update();
  } else if (event->type() == QEvent::LayoutDirectionChange || event->type() == QEvent::FontChange) {
    syncPopupAttributes();
  }
}
bool SelectBox::event(QEvent* event) {
  if (event->type() == QEvent::ShortcutOverride) {
    auto* key = static_cast<QKeyEvent*>(event);
    if ((key->key() == Qt::Key_F4 && key->modifiers() == Qt::NoModifier) ||
        ((key->key() == Qt::Key_Down || key->key() == Qt::Key_Up) && key->modifiers().testFlag(Qt::AltModifier))) {
      key->accept();
      return true;
    }
  }
  return QComboBox::event(event);
}
bool SelectBox::eventFilter(QObject* object, QEvent* event) {
  if (event->type() == QEvent::MouseButtonRelease || event->type() == QEvent::MouseMove) {
    const auto* mouse = static_cast<QMouseEvent*>(event);
    const bool wasDown = m_pointerDown;
    const bool wasHovered = m_hovered;
    if (event->type() == QEvent::MouseButtonRelease) m_pointerDown = false;
    m_hovered = rect().contains(mapFromGlobal(mouse->globalPosition().toPoint()));
    if (m_pointerDown != wasDown || m_hovered != wasHovered) update();
  }
  if (object == m_options && event->type() == QEvent::ShortcutOverride) {
    auto* key = static_cast<QKeyEvent*>(event);
    const int k = key->key();
    if (k == Qt::Key_Escape || k == Qt::Key_Return || k == Qt::Key_Enter || k == Qt::Key_Space || k == Qt::Key_Tab || k == Qt::Key_Backtab ||
        (k == Qt::Key_F4 && key->modifiers() == Qt::NoModifier) || ((k == Qt::Key_Up || k == Qt::Key_Down) && key->modifiers().testFlag(Qt::AltModifier))) {
      key->accept();
      return true;
    }
  }
  if (object == m_options && event->type() == QEvent::KeyPress) {
    auto* key = static_cast<QKeyEvent*>(event);
    if (key->key() == Qt::Key_Escape || (key->key() == Qt::Key_F4 && key->modifiers() == Qt::NoModifier) ||
        ((key->key() == Qt::Key_Up || key->key() == Qt::Key_Down) && key->modifiers().testFlag(Qt::AltModifier))) {
      hidePopup();
      return true;
    }
    if (key->key() == Qt::Key_Return || key->key() == Qt::Key_Enter || key->key() == Qt::Key_Space) {
      acceptIndex(m_options->currentIndex());
      return true;
    }
    if (key->key() == Qt::Key_Tab || key->key() == Qt::Key_Backtab) {
      hidePopup();
      focusNextPrevChild(key->key() != Qt::Key_Backtab && !key->modifiers().testFlag(Qt::ShiftModifier));
      return true;
    }
  }
  return QComboBox::eventFilter(object, event);
}
}  // namespace uwf::ui
#include "moc_SelectBox.cpp"
