// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#include "presentation/controls/navigation/CommandMenu.h"

#include <QAbstractButton>
#include <QAbstractListModel>
#include <QAction>
#include <QHideEvent>
#include <QKeyEvent>
#include <QListView>
#include <QPainter>
#include <QScreen>
#include <QScrollBar>
#include <QStyle>
#include <QStyleOptionMenuItem>
#include <QStyledItemDelegate>
#include <QTimer>
#include <QWidgetAction>
#include <algorithm>
#include <cstdint>
#include <utility>

#include "presentation/design/controls/FocusIndicator.h"
#include "presentation/design/painting/MenuPainting.h"
#include "presentation/design/painting/TextPainting.h"
#include "presentation/design/surfaces/PopupAppearance.h"
#include "presentation/design/surfaces/PopupPlacement.h"
#include "presentation/design/theme/DesignProperties.h"
#include "presentation/design/theme/DesignSystem.h"

namespace uwf::ui {
namespace {
class ActionListModel final : public QAbstractListModel {
 public:
  ActionListModel(const QList<QAction*>& actions, QObject* parent) : QAbstractListModel(parent) {
    for (auto* action : actions) {
      if (!action->isVisible()) continue;
      const int row = static_cast<int>(m_actions.size());
      m_actions.append(action);
      connect(action, &QAction::changed, this, [this, row] { emit dataChanged(index(row), index(row)); });
    }
  }
  int rowCount(const QModelIndex& parent = {}) const override { return parent.isValid() ? 0 : static_cast<int>(m_actions.size()); }
  QAction* action(const QModelIndex& index) const { return index.isValid() && index.row() < m_actions.size() ? m_actions[index.row()].data() : nullptr; }
  QVariant data(const QModelIndex& index, int role) const override {
    const auto* item = action(index);
    if (!item) return {};
    if (role == Qt::DisplayRole) return item->text();
    if (role == Qt::DecorationRole) return item->icon();
    if (role == Qt::CheckStateRole && item->isCheckable()) return item->isChecked() ? Qt::Checked : Qt::Unchecked;
    return {};
  }
  Qt::ItemFlags flags(const QModelIndex& index) const override {
    const auto* item = action(index);
    return item && item->isEnabled() && !item->isSeparator() && !isMenuHeading(item) ? Qt::ItemIsEnabled | Qt::ItemIsSelectable : Qt::NoItemFlags;
  }

 private:
  QList<QPointer<QAction>> m_actions;
};
QString formatMenuActionText(const QAction* action) {
  if (!action) return {};
  QString text = action->text();
  if (!text.contains(QLatin1Char('\t'))) {
    if (const auto shortcut = action->shortcut(); !shortcut.isEmpty()) text += QLatin1Char('\t') + shortcut.toString(QKeySequence::NativeText);
  }
  return text;
}
int scrollableItemWidth(const QAction* action, QFont font) {
  if (!action || !action->isVisible() || action->isSeparator()) return 0;
  const bool heading = isMenuHeading(action);
  font.setPixelSize(heading ? 11 : 12);
  if (heading) font.setWeight(QFont::DemiBold);
  return menuItemPreferredWidth(formatMenuActionText(action), action->icon(), action->isCheckable(), false, font, heading);
}
class ActionDelegate final : public QStyledItemDelegate {
 public:
  explicit ActionDelegate(QObject* parent) : QStyledItemDelegate(parent) {}
  QSize sizeHint(const QStyleOptionViewItem& option, const QModelIndex& index) const override {
    const auto* actions = index.isValid() ? static_cast<const ActionListModel*>(index.model()) : nullptr;
    const auto* action = actions ? actions->action(index) : nullptr;
    if (action && action->isSeparator()) return {0, 9};
    return {scrollableItemWidth(action, option.font), design::menuRowHeight};
  }
  void paint(QPainter* painter, const QStyleOptionViewItem& option, const QModelIndex& index) const override {
    const auto* actions = index.isValid() ? static_cast<const ActionListModel*>(index.model()) : nullptr;
    const auto* action = actions ? actions->action(index) : nullptr;
    if (!action) return;
    const bool heading = isMenuHeading(action);
    auto font = option.font;
    font.setPixelSize(heading ? 11 : 12);
    if (heading) {
      font.setWeight(QFont::DemiBold);
      painter->save();
      painter->setPen(DesignSystem::instance().color(design::Color::Muted));
      paintTextLine(*painter, option.rect.adjusted(10, 0, -10, 0), action->text(), font);
      painter->restore();
      return;
    }
    MenuItemPaintSpec spec;
    spec.rect = option.rect;
    spec.direction = option.direction;
    spec.font = font;
    spec.text = formatMenuActionText(action);
    spec.icon = action->icon();
    spec.itemType = action->isSeparator() ? QStyleOptionMenuItem::Separator : QStyleOptionMenuItem::Normal;
    spec.checkType = action->isCheckable() ? QStyleOptionMenuItem::NonExclusive : QStyleOptionMenuItem::NotCheckable;
    spec.enabled = action->isEnabled();
    spec.selected = option.state.testFlag(QStyle::State_MouseOver) || (FocusIndicator::keyboardNavigation() && option.state.testFlag(QStyle::State_Selected));
    spec.checked = action->isChecked();
    spec.destructive = actionRole(action) == ButtonRole::Destructive;
    spec.highlightKey = static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(action));
    paintMenuItem(*painter, option.widget, spec);
  }
};
class ActionListView final : public QListView {
 public:
  explicit ActionListView(CommandMenu* menu) : QListView(menu), m_menu(menu) {
    setLayoutMode(QListView::Batched);
    setBatchSize(64);
  }

 protected:
  void keyPressEvent(QKeyEvent* event) override {
    if (event->key() == Qt::Key_Escape) {
      m_menu->close();
      return;
    }
    if (event->key() == Qt::Key_Return || event->key() == Qt::Key_Enter || event->key() == Qt::Key_Space) {
      if (currentIndex().flags().testFlag(Qt::ItemIsEnabled)) emit activated(currentIndex());
      return;
    }
    QListView::keyPressEvent(event);
  }

 private:
  CommandMenu* m_menu;
};
}  // namespace
CommandMenu::CommandMenu(QWidget* parent) : CommandMenu(QString{}, parent) {}
CommandMenu::CommandMenu(const QString& title, QWidget* parent) : QMenu(title, parent), m_anchor(qobject_cast<QAbstractButton*>(parent)) {
  configurePopupAppearance(this);
  bindPopupToAnchor(this, m_anchor);
}
void CommandMenu::setAnchor(QWidget* anchor) {
  m_anchor = anchor;
  bindPopupToAnchor(this, anchor);
}
void CommandMenu::setMaximumVisibleHeight(const int height) { m_visibleHeight = height; }
QAction* CommandMenu::exec() { return exec(pos()); }
QAction* CommandMenu::exec(const QPoint& globalPos, QAction* action) {
  const QPointer<CommandMenu> self(this);
  m_triggeredAction.clear();
  QAction* result = QMenu::exec(globalPos, action);
  if (result) return result;
  return self ? m_triggeredAction.data() : nullptr;
}
void CommandMenu::showEvent(QShowEvent* event) {
  const auto* display = screen();
  const int maximum = display ? std::min(m_visibleHeight, display->availableGeometry().height() - 40) : m_visibleHeight;
  bool convertedToScrollable = false;
  if (maximum > 12 && sizeHint().height() > maximum && m_scrollActions.isEmpty()) {
    const auto commands = actions();
    // QWidgetAction menus already manage their own body (for example tray usage).
    const bool flat = std::none_of(commands.begin(), commands.end(), [](QAction* action) { return action->menu() || qobject_cast<QWidgetAction*>(action); });
    if (flat) {
      const int baseWidth = sizeHint().width();
      auto* view = new ActionListView(this);
      view->setObjectName(QStringLiteral("scrollableMenuItems"));
      view->setContextMenuPolicy(Qt::NoContextMenu);
      view->setFrameShape(QFrame::NoFrame);
      view->setEditTriggers(QAbstractItemView::NoEditTriggers);
      view->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
      view->setMouseTracking(true);
      auto* model = new ActionListModel(commands, view);
      view->setModel(model);
      view->setItemDelegate(new ActionDelegate(view));
      const int scrollbarWidth = view->verticalScrollBar()->sizeHint().width();
      int contentWidth = 0;
      for (const auto* action : commands) contentWidth = std::max(contentWidth, scrollableItemWidth(action, view->font()));
      const int requiredWidth = std::max(baseWidth, contentWidth + scrollbarWidth + 12);
      const int maxScreenWidth = display ? display->availableGeometry().width() : requiredWidth;
      const int menuWidth = std::min(requiredWidth, maxScreenWidth);
      view->setFixedSize(std::max(1, menuWidth - 12), maximum - 12);
      QModelIndex checked;
      QModelIndex firstEnabled;
      for (int row = 0; row < model->rowCount(); ++row) {
        const QModelIndex candidate = model->index(row);
        if (!candidate.flags().testFlag(Qt::ItemIsEnabled)) continue;
        if (!firstEnabled.isValid()) firstEnabled = candidate;
        if (const auto* action = model->action(candidate); action && action->isChecked()) {
          checked = candidate;
          break;
        }
      }
      for (auto* action : commands) {
        m_scrollActions.append(action);
        removeAction(action);
      }
      auto* body = new QWidgetAction(this);
      body->setDefaultWidget(view);
      m_scrollAction = body;
      addAction(body);
      const auto select = [this, model, body = QPointer<QAction>(body)](const QModelIndex& index) {
        if (!index.flags().testFlag(Qt::ItemIsEnabled)) return;
        const QPointer<QAction> action = model->action(index);
        if (!action || !action->isEnabled() || action->isSeparator() || isMenuHeading(action)) return;
        // Finish the view's input event before either teardown or application
        // code can enter a nested event loop and destroy that view. Keep close
        // and trigger together so exec() cannot return before the command runs.
        QTimer::singleShot(0, this, [this, body, action] {
          if (!body || m_scrollAction != body || !isVisible() || !action || !action->isEnabled() || action->isSeparator() || isMenuHeading(action)) return;
          const QPointer<CommandMenu> guard(this);
          m_triggeredAction = action;
          close();
          if (guard && action && action->isEnabled() && !action->isSeparator() && !isMenuHeading(action)) action->trigger();
        });
      };
      connect(view, &QListView::clicked, this, select);
      connect(view, &QListView::activated, this, select);
      connect(view, &QListView::entered, view, [view](const QModelIndex& index) {
        if (index.isValid() && index.flags().testFlag(Qt::ItemIsEnabled)) view->setCurrentIndex(index);
      });
      if (const QModelIndex initial = checked.isValid() ? checked : firstEnabled; initial.isValid()) view->setCurrentIndex(initial);
      resize(menuWidth, maximum);
      convertedToScrollable = true;
      QTimer::singleShot(0, view, [view] {
        if (!view->isVisible()) return;
        view->setFocus(Qt::PopupFocusReason);
        view->scrollTo(view->currentIndex());
      });
    }
  }
  if (m_anchor && m_anchor->isVisible() && m_anchor->screen()) {
    setGeometry(anchoredPopupGeometry(QRect(m_anchor->mapToGlobal(QPoint()), m_anchor->size()), size(), m_anchor->screen()->availableGeometry(),
                                      m_anchor->layoutDirection()));
  } else if (convertedToScrollable && display) {
    const QRect area = display->availableGeometry();
    const int x = qBound(area.left(), pos().x(), std::max(area.left(), area.right() - width() + 1));
    const int y = qBound(area.top(), pos().y(), std::max(area.top(), area.bottom() - height() + 1));
    move(x, y);
  }
  QMenu::showEvent(event);
}
void CommandMenu::hideEvent(QHideEvent* event) {
  QMenu::hideEvent(event);
  if (!m_scrollAction) return;
  removeAction(m_scrollAction);
  m_scrollAction->deleteLater();
  m_scrollAction.clear();
  for (const auto& action : std::as_const(m_scrollActions))
    if (action) addAction(action);
  m_scrollActions.clear();
}
}  // namespace uwf::ui
#include "moc_CommandMenu.cpp"
