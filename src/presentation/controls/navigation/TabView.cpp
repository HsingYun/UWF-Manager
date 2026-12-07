// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#include "presentation/controls/navigation/TabView.h"

#include <QAbstractItemView>
#include <QAbstractScrollArea>
#include <QLayout>
#include <QPainter>
#include <QPointer>
#include <QScopedValueRollback>
#include <QScrollBar>
#include <QTabBar>
#include <QWheelEvent>
#include <algorithm>
#include <utility>

#include "presentation/design/theme/DesignProperties.h"
#include "presentation/design/theme/DesignSystem.h"

namespace uwf::ui {
namespace {
constexpr auto kScrollAnchorName = QLatin1StringView("designPageScrollAnchor");

class DesignTabBar final : public QTabBar {
 public:
  explicit DesignTabBar(QWidget* parent) : QTabBar(parent) {
    setExpanding(false);
    setFocusIndicatorEnabled(this, true);
    // Keep hover events available for tab hints as the pointer moves or leaves.
    setAttribute(Qt::WA_Hover);
    connect(this, &QTabBar::tabMoved, this, [this](const int from, const int to) {
      if (from < 0 || from >= m_decorations.size() || to < 0 || to >= m_decorations.size()) return;
      m_decorations.move(from, to);
      setTabDecorations(this, m_decorations);
    });
  }
  void setTabCount(const int index, const int value) {
    if (index < 0 || index >= count()) return;
    ensureDecorations();
    const int normalized = value < 0 ? -1 : value;
    if (m_decorations[index].count == normalized) return;
    m_decorations[index].count = normalized;
    setTabDecorations(this, m_decorations);
  }
  [[nodiscard]] int tabCount(const int index) const { return index >= 0 && index < m_decorations.size() ? m_decorations[index].count : -1; }
  void setTabIndicator(const int index, const QString& iconResource) {
    if (index < 0 || index >= count()) return;
    ensureDecorations();
    if (m_decorations[index].indicatorIcon == iconResource) return;
    m_decorations[index].indicatorIcon = iconResource;
    setTabDecorations(this, m_decorations);
  }
  [[nodiscard]] QString tabIndicator(const int index) const {
    return index >= 0 && index < m_decorations.size() ? m_decorations[index].indicatorIcon : QString{};
  }

 protected:
  void wheelEvent(QWheelEvent* event) override {
    if (!hasFocus()) {
      event->ignore();
      return;
    }
    QTabBar::wheelEvent(event);
  }
  void tabInserted(const int index) override {
    QTabBar::tabInserted(index);
    if (index >= 0 && index <= m_decorations.size())
      m_decorations.insert(index, TabDecoration{});
    else
      ensureDecorations();
    setTabDecorations(this, m_decorations);
  }
  void tabRemoved(const int index) override {
    QTabBar::tabRemoved(index);
    if (index >= 0 && index < m_decorations.size()) {
      m_decorations.removeAt(index);
      setTabDecorations(this, m_decorations);
    }
  }

 private:
  void ensureDecorations() {
    if (m_decorations.size() < count()) m_decorations.resize(count());
  }
  QList<TabDecoration> m_decorations;
};

class PageScrollAnchor final : public QObject {
  Q_OBJECT
 public:
  PageScrollAnchor(QScrollBar* bar, TabView* tabs) : QObject(bar), m_bar(bar), m_tabs(tabs), m_value(bar->value()) {
    setObjectName(QString::fromLatin1(kScrollAnchorName));
    // A temporary larger viewport clamps QScrollBar::value. Keep the logical
    // position until the final range is known; explicit navigation replaces it.
    connect(bar, &QScrollBar::rangeChanged, this, [this](const int minimum, const int maximum) {
      if (!m_bar) return;
      if (!m_tabs || m_tabs->pageHeightMode() != TabView::PageHeightMode::CurrentPage) {
        m_value = m_bar->value();
        return;
      }
      const QScopedValueRollback adjusting(m_adjusting, true);
      m_bar->setValue(std::clamp(m_value, minimum, maximum));
    });
    connect(bar, &QScrollBar::valueChanged, this, [this](const int value) {
      if (!m_adjusting) m_value = value;
    });
    connect(bar, &QScrollBar::actionTriggered, this, [this](int) {
      if (m_bar) m_value = m_bar->sliderPosition();
    });
  }
  void syncFromBar(TabView* tabs) {
    m_tabs = tabs;
    if (m_bar) m_value = m_bar->value();
  }

 private:
  QPointer<QScrollBar> m_bar;
  QPointer<TabView> m_tabs;
  int m_value = 0;
  bool m_adjusting = false;
};
}  // namespace

TabView::TabView(QWidget* parent) : QTabWidget(parent) {
  setTabBar(new DesignTabBar(this));
  setDocumentMode(true);
  setElideMode(Qt::ElideNone);
  setUsesScrollButtons(true);
  setKind(Kind::Pages);
  connect(tabBar(), &QTabBar::currentChanged, this, [this] {
    if (m_pageHeightMode != PageHeightMode::CurrentPage) return;
    preservePageScroll(currentWidget(), false);
    updateGeometry();
  });
}
void TabView::preservePageScroll(QWidget* page, const bool syncExisting) {
  if (!page) return;
  auto attachArea = [this, syncExisting](QAbstractScrollArea* area) {
    if (!area || qobject_cast<QAbstractItemView*>(area)) return;
    auto* bar = area->verticalScrollBar();
    if (!bar) return;
    if (auto* existing = bar->findChild<PageScrollAnchor*>(QString::fromLatin1(kScrollAnchorName), Qt::FindDirectChildrenOnly)) {
      if (syncExisting) existing->syncFromBar(this);
      return;
    }
    new PageScrollAnchor(bar, this);
  };
  attachArea(qobject_cast<QAbstractScrollArea*>(page));
  for (auto areas = page->findChildren<QAbstractScrollArea*>(); auto* area : std::as_const(areas)) attachArea(area);
}
int TabView::tabStripHeight() const { return tabBar()->isHidden() ? 0 : tabBar()->sizeHint().height(); }
void TabView::tabInserted(const int index) {
  QTabWidget::tabInserted(index);
  if (m_pageHeightMode == PageHeightMode::CurrentPage) preservePageScroll(widget(index), true);
}
void TabView::setPageHeightMode(const PageHeightMode mode) {
  if (m_pageHeightMode == mode) return;
  m_pageHeightMode = mode;
  if (mode == PageHeightMode::CurrentPage)
    for (int index = 0; index < count(); ++index) preservePageScroll(widget(index), true);
  updateGeometry();
}
QSize TabView::sizeHint() const {
  if (m_pageHeightMode == PageHeightMode::Default || tabPosition() != North) return QTabWidget::sizeHint();
  const int stripWidth = tabBar()->isHidden() ? 0 : tabBar()->sizeHint().width();
  const int stripHeight = tabStripHeight();
  if (m_pageHeightMode == PageHeightMode::CurrentPage) {
    const auto* page = currentWidget();
    if (!page) return QTabWidget::sizeHint();
    const auto preferred = page->sizeHint().expandedTo(page->minimumSizeHint()).expandedTo(page->minimumSize());
    return {std::max(preferred.width(), stripWidth), preferred.height() + stripHeight};
  }
  if (count() == 0) return QTabWidget::sizeHint();
  int width = stripWidth;
  int height = 0;
  for (int index = 0; index < count(); ++index) {
    const auto* page = widget(index);
    if (!page) continue;
    const auto preferred = page->sizeHint().expandedTo(page->minimumSizeHint()).expandedTo(page->minimumSize());
    width = std::max(width, preferred.width());
    height = std::max(height, preferred.height());
  }
  return {width, height + stripHeight};
}
QSize TabView::minimumSizeHint() const {
  if (m_pageHeightMode == PageHeightMode::Default || tabPosition() != North) return QTabWidget::minimumSizeHint();
  const int stripWidth = tabBar()->isHidden() ? 0 : tabBar()->minimumSizeHint().width();
  const int stripHeight = tabStripHeight();
  if (m_pageHeightMode == PageHeightMode::CurrentPage) {
    const auto* page = currentWidget();
    if (!page) return QTabWidget::minimumSizeHint();
    const auto minimum = page->minimumSizeHint().expandedTo(page->minimumSize());
    return {std::max(minimum.width(), stripWidth), minimum.height() + stripHeight};
  }
  if (count() == 0) return QTabWidget::minimumSizeHint();
  int width = stripWidth;
  int height = 0;
  for (int index = 0; index < count(); ++index) {
    const auto* page = widget(index);
    if (!page) continue;
    const auto minimum = page->minimumSizeHint().expandedTo(page->minimumSize());
    width = std::max(width, minimum.width());
    height = std::max(height, minimum.height());
  }
  return {width, height + stripHeight};
}
bool TabView::hasHeightForWidth() const {
  const bool active = tabPosition() == North && ((m_pageHeightMode == PageHeightMode::CurrentPage && currentWidget()) ||
                                                 (m_pageHeightMode == PageHeightMode::TallestPage && count() > 0));
  return active || QTabWidget::hasHeightForWidth();
}
int TabView::heightForWidth(const int width) const {
  if (m_pageHeightMode == PageHeightMode::Default || tabPosition() != North) return QTabWidget::heightForWidth(width);
  const int stripHeight = tabStripHeight();
  const auto measurePage = [width](const QWidget* page) {
    const auto* layout = page->layout();
    const int height = layout && layout->hasHeightForWidth() ? layout->totalMinimumHeightForWidth(width) : page->minimumSizeHint().height();
    return std::max(height, page->minimumHeight());
  };
  if (m_pageHeightMode == PageHeightMode::CurrentPage) {
    const auto* page = currentWidget();
    if (!page) return QTabWidget::heightForWidth(width);
    return measurePage(page) + stripHeight;
  }
  if (count() == 0) return QTabWidget::heightForWidth(width);
  int height = 0;
  for (int index = 0; index < count(); ++index) {
    if (const auto* page = widget(index)) height = std::max(height, measurePage(page));
  }
  return height + stripHeight;
}
void TabView::setKind(const Kind kind) {
  const auto mapped = kind == Kind::Volumes ? TabKind::Volumes : kind == Kind::Entries ? TabKind::Entries : TabKind::Pages;
  setTabKind(tabBar(), mapped);
}
void TabView::setTabCount(const int index, const int count) { static_cast<DesignTabBar*>(tabBar())->setTabCount(index, count); }
int TabView::tabCount(const int index) const { return static_cast<const DesignTabBar*>(tabBar())->tabCount(index); }
void TabView::setCompact(const bool compact) {
  if (isTabCompact(tabBar()) == compact) return;
  auto type = tabBar()->font();
  type.setPixelSize(compact ? 12 : 13);
  tabBar()->setFont(type);
  setTabCompact(tabBar(), compact);
}
void TabView::setTabIndicator(const int index, const QString& iconResource, const QString& hint) {
  setTabToolTip(index, hint);
  static_cast<DesignTabBar*>(tabBar())->setTabIndicator(index, iconResource);
}
QString TabView::tabIndicator(const int index) const { return static_cast<const DesignTabBar*>(tabBar())->tabIndicator(index); }
void TabView::paintEvent(QPaintEvent* event) {
  QTabWidget::paintEvent(event);
  if (tabBar()->isHidden()) return;
  QPainter painter(this);
  painter.setPen(DesignSystem::instance().color(design::Color::Line));
  const int bottom = tabBar()->geometry().bottom();
  painter.drawLine(0, bottom, width() - 1, bottom);
}
}  // namespace uwf::ui

#include "TabView.moc"
#include "moc_TabView.cpp"
