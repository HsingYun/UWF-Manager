// SPDX-License-Identifier: GPL-3.0-or-later
#include "presentation/controls/navigation/ContextMenus.h"

#include <QAbstractItemView>
#include <QAction>
#include <QApplication>
#include <QContextMenuEvent>
#include <QCoreApplication>
#include <QHeaderView>
#include <QItemSelectionModel>
#include <QLabel>
#include <QLineEdit>
#include <QPlainTextEdit>
#include <QPointer>
#include <QTextDocument>
#include <QTextDocumentFragment>
#include <QTextEdit>
#include <algorithm>
#include <cstddef>
#include <memory>
#include <stdexcept>
#include <utility>
#include <vector>

#include "presentation/controls/navigation/CommandMenu.h"
#include "presentation/controls/text/SummaryLabel.h"
#include "presentation/design/theme/DesignProperties.h"

namespace uwf::ui {
namespace {

struct ContextTarget {
  QWidget* owner = nullptr;
  QLineEdit* lineEditor = nullptr;
  QTextEdit* richEditor = nullptr;
  QPlainTextEdit* plainEditor = nullptr;
  QHeaderView* header = nullptr;
  QAbstractItemView* view = nullptr;
};

ContextTarget resolveContextTarget(QWidget& target, const QContextMenuEvent::Reason reason) {
  ContextTarget resolved{&target};
  if (auto* lineEditor = qobject_cast<QLineEdit*>(&target)) {
    resolved.lineEditor = lineEditor;
    return resolved;
  }
  if (auto* richEditor = qobject_cast<QTextEdit*>(&target); richEditor && reason == QContextMenuEvent::Keyboard) {
    resolved.owner = resolved.richEditor = richEditor;
    return resolved;
  }
  if (auto* richEditor = qobject_cast<QTextEdit*>(target.parentWidget()); richEditor && richEditor->viewport() == &target) {
    resolved.owner = resolved.richEditor = richEditor;
    return resolved;
  }
  if (auto* plainEditor = qobject_cast<QPlainTextEdit*>(&target); plainEditor && reason == QContextMenuEvent::Keyboard) {
    resolved.owner = resolved.plainEditor = plainEditor;
    return resolved;
  }
  if (auto* plainEditor = qobject_cast<QPlainTextEdit*>(target.parentWidget()); plainEditor && plainEditor->viewport() == &target) {
    resolved.owner = resolved.plainEditor = plainEditor;
    return resolved;
  }
  if (auto* header = qobject_cast<QHeaderView*>(&target); header && reason == QContextMenuEvent::Keyboard) {
    resolved.owner = resolved.header = header;
    return resolved;
  }
  if (auto* header = qobject_cast<QHeaderView*>(target.parentWidget()); header && header->viewport() == &target) {
    resolved.owner = resolved.header = header;
    return resolved;
  }
  if (auto* view = qobject_cast<QAbstractItemView*>(&target); view && !qobject_cast<QHeaderView*>(view) && reason == QContextMenuEvent::Keyboard) {
    resolved.owner = resolved.view = view;
    return resolved;
  }
  if (auto* view = qobject_cast<QAbstractItemView*>(target.parentWidget()); view && !qobject_cast<QHeaderView*>(view) && view->viewport() == &target) {
    resolved.owner = resolved.view = view;
    return resolved;
  }
  return resolved;
}

bool indexBefore(const QModelIndex& left, const QModelIndex& right) {
  if (left.parent() == right.parent()) return left.row() != right.row() ? left.row() < right.row() : left.column() < right.column();
  std::vector<int> leftPath;
  for (QModelIndex cursor = left; cursor.isValid(); cursor = cursor.parent()) leftPath.push_back(cursor.row());
  std::vector<int> rightPath;
  for (QModelIndex cursor = right; cursor.isValid(); cursor = cursor.parent()) rightPath.push_back(cursor.row());
  std::reverse(leftPath.begin(), leftPath.end());
  std::reverse(rightPath.begin(), rightPath.end());
  const std::size_t shared = std::min(leftPath.size(), rightPath.size());
  for (std::size_t depth = 0; depth < shared; ++depth)
    if (leftPath[depth] != rightPath[depth]) return leftPath[depth] < rightPath[depth];
  if (leftPath.size() != rightPath.size()) return leftPath.size() < rightPath.size();
  return left.column() < right.column();
}

std::unique_ptr<CommandMenu> buildContextMenu(QWidget& target, const QContextMenuEvent& event, const ContextTarget& resolved, ClipboardTextWriter writer) {
  if (!writer) throw std::invalid_argument("Context menus require a clipboard text writer");
  for (auto* parent = &target; parent; parent = parent->parentWidget())
    if (isWindowDragSurface(parent)) return {};
  QWidget* owner = resolved.owner;
  if (!owner || owner->contextMenuPolicy() != Qt::DefaultContextMenu) return {};
  std::unique_ptr<QMenu> standard;
  if (resolved.lineEditor)
    standard.reset(resolved.lineEditor->createStandardContextMenu());
  else if (resolved.richEditor)
    standard.reset(&target == resolved.richEditor ? resolved.richEditor->createStandardContextMenu()
                                                  : resolved.richEditor->createStandardContextMenu(event.pos()));
  else if (resolved.plainEditor)
    standard.reset(&target == resolved.plainEditor ? resolved.plainEditor->createStandardContextMenu()
                                                   : resolved.plainEditor->createStandardContextMenu(event.pos()));
  // C++ is the sole menu owner. A context target may retire during exec's
  // nested event loop; that closes the popup without deleting this handle.
  auto menu = std::make_unique<CommandMenu>();
  QObject::connect(owner, &QObject::destroyed, menu.get(), &QWidget::close);
  if (standard) {
    for (auto actions = standard->actions(); auto* action : std::as_const(actions)) {
      standard->removeAction(action);
      if (action->parent() == standard.get()) action->setParent(menu.get());
      if (auto* sub = action->menu(); sub && sub->parent() == standard.get()) sub->setParent(menu.get(), sub->windowFlags());
      action->setIcon(QIcon());
      menu->addAction(action);
    }
  } else if (auto* summary = qobject_cast<SummaryLabel*>(&target); summary && !summary->fullText().isEmpty()) {
    const QString text = summary->fullText();
    menu->addAction(QIcon(QStringLiteral(":/icons/copy.svg")), QCoreApplication::translate("uwf", "Copy"), menu.get(),
                    [summary = QPointer(summary), text, writer = std::move(writer)] {
                      if (summary) static_cast<void>(writer(text));
                    });
  } else if (auto* label = qobject_cast<QLabel*>(&target); label && !label->text().isEmpty()) {
    QString text = label->hasSelectedText() ? label->selectedText() : label->text();
    if (!label->hasSelectedText() && (label->textFormat() == Qt::RichText || (label->textFormat() == Qt::AutoText && Qt::mightBeRichText(text))))
      text = QTextDocumentFragment::fromHtml(text).toPlainText();
    menu->addAction(QIcon(QStringLiteral(":/icons/copy.svg")), QCoreApplication::translate("uwf", "Copy"), menu.get(),
                    [label = QPointer(label), text, writer = std::move(writer)] {
                      if (label) static_cast<void>(writer(text));
                    });
  } else if (resolved.header) {
    menu->addAction(QIcon(QStringLiteral(":/icons/columns.svg")), QCoreApplication::translate("uwf", "Fit columns to contents"), menu.get(),
                    [header = QPointer(resolved.header)] {
                      if (header) header->resizeSections(QHeaderView::ResizeToContents);
                    });
  } else if (resolved.view) {
    auto* view = resolved.view;
    const QPointer guardedTarget(&target);
    const QPointer guardedView(view);
    if (event.reason() != QContextMenuEvent::Keyboard && view->viewport() == &target) {
      const auto index = view->indexAt(event.pos());
      if (auto* selection = view->selectionModel(); index.isValid() && selection && !selection->isSelected(index)) view->setCurrentIndex(index);
      if (!guardedView || !guardedTarget) return {};
    }
    auto* copy = menu->addAction(QIcon(QStringLiteral(":/icons/copy.svg")), QCoreApplication::translate("uwf", "Copy"), menu.get(),
                                 [view = guardedView, writer = std::move(writer)] {
                                   if (!view || !view->selectionModel()) return;
                                   QStringList records;
                                   auto indexes = view->selectionModel()->selectedIndexes();
                                   std::sort(indexes.begin(), indexes.end(), indexBefore);
                                   QStringList cells;
                                   QModelIndex rowParent;
                                   int row = -1;
                                   bool hasRow = false;
                                   for (const auto& item : std::as_const(indexes)) {
                                     if (hasRow && (row != item.row() || rowParent != item.parent()) && !cells.isEmpty()) {
                                       records.append(cells.join(u'\t'));
                                       cells.clear();
                                     }
                                     row = item.row();
                                     rowParent = item.parent();
                                     hasRow = true;
                                     cells.append(item.data().toString());
                                   }
                                   if (!cells.isEmpty()) records.append(cells.join(u'\t'));
                                   static_cast<void>(writer(records.join(u'\n')));
                                 });
    auto* selection = view->selectionModel();
    copy->setEnabled(selection && selection->hasSelection());
    auto* selectAll =
        menu->addAction(QIcon(QStringLiteral(":/icons/check.svg")), QCoreApplication::translate("uwf", "Select All"), view, &QAbstractItemView::selectAll);
    const auto mode = view->selectionMode();
    selectAll->setEnabled(view->model() && selection && mode != QAbstractItemView::NoSelection && mode != QAbstractItemView::SingleSelection);
  } else {
    return {};
  }
  return menu;
}

class ContextMenus final : public QObject {
 public:
  using QObject::QObject;

 protected:
  bool eventFilter(QObject* object, QEvent* event) override {
    if (event->type() != QEvent::ContextMenu) return false;
    auto* target = qobject_cast<QWidget*>(object);
    if (!target) return false;
    const QPointer lifetime(target);
    auto* context = static_cast<QContextMenuEvent*>(event);
    const auto resolved = resolveContextTarget(*target, context->reason());
    const QPointer<QWidget> owner(resolved.owner);
    auto menu = buildContextMenu(*target, *context, resolved, writeClipboardText);
    if (!lifetime) {
      context->accept();
      return true;
    }
    if (!menu) return false;
    const QWidget* anchor = owner ? owner.data() : target;
    const QPoint position = context->reason() == QContextMenuEvent::Keyboard ? anchor->mapToGlobal(anchor->rect().center()) : context->globalPos();
    menu->exec(position);
    context->accept();
    return true;
  }
};

}  // namespace

std::unique_ptr<CommandMenu> createContextMenu(QWidget& target, const QContextMenuEvent& event, ClipboardTextWriter writer) {
  return buildContextMenu(target, event, resolveContextTarget(target, event.reason()), std::move(writer));
}

void installContextMenuPresentation() {
  static QPointer<ContextMenus> controller;
  if (!controller) {
    controller = new ContextMenus(qApp);
    qApp->installEventFilter(controller);
  }
}

}  // namespace uwf::ui
