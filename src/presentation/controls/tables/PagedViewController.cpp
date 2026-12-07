// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#include "presentation/controls/tables/PagedViewController.h"

#include <QAbstractItemView>
#include <QEnterEvent>
#include <QEvent>
#include <QKeyEvent>
#include <QMouseEvent>
#include <QResizeEvent>
#include <QScopedValueRollback>
#include <QScrollBar>
#include <QSignalBlocker>
#include <QStyle>
#include <QStyleOptionSlider>
#include <algorithm>
#include <utility>

#include "design/DesignTokens.h"
#include "presentation/controls/layout/RoundedCornerOverlay.h"
#include "presentation/controls/pagination/PagedWindowLayout.h"
#include "presentation/design/controls/ItemViewGeometry.h"
#include "presentation/design/theme/DesignProperties.h"
#include "presentation/models/PageProxyModel.h"

namespace uwf::ui {
namespace {
class OverlayScrollBar final : public QScrollBar {
 public:
  explicit OverlayScrollBar(QWidget* parent) : QScrollBar(Qt::Vertical, parent) {}
  bool overThumb(const QPoint& position) const {
    QStyleOptionSlider option;
    initStyleOption(&option);
    return style()->subControlRect(QStyle::CC_ScrollBar, &option, QStyle::SC_ScrollBarSlider, this).contains(position);
  }
};
}  // namespace
PagedViewController::PagedViewController(QAbstractItemView* view, presentation::PageProxyModel& pages, const int rowHeight)
    : QObject(view),
      m_view(view),
      m_viewport(view->viewport()),
      m_horizontalBar(view->horizontalScrollBar()),
      m_pages(&pages),
      m_overlay(new OverlayScrollBar(view)),
      m_idle(this),
      m_rowHeight(std::max(1, rowHeight)) {
  Q_ASSERT(rowHeight > 0);
  pages.setContinuous(true);
  view->setVerticalScrollMode(QAbstractItemView::ScrollPerItem);
  view->setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
  m_overlay->setObjectName(QStringLiteral("entryScrollOverlay"));
  setThinScrollBar(m_overlay, true);
  m_overlay->hide();
  m_idle.setSingleShot(true);
  m_idle.setInterval(design::scrollbarHideDelayMs);
  connect(&m_idle, &QTimer::timeout, this, [this] {
    if (m_overlay && !m_overlay->isSliderDown() && !m_edgeHovered && !m_overlayHovered) m_overlay->hide();
  });
  auto* bar = view->verticalScrollBar();
  connect(bar, &QScrollBar::rangeChanged, this, [this] {
    syncOverlay();
    syncPage();
  });
  connect(bar, &QScrollBar::valueChanged, this, [this] {
    syncOverlay();
    syncPage();
  });
  m_overlayValueConnection = connect(m_overlay, &QScrollBar::valueChanged, bar, &QScrollBar::setValue);
  connect(m_overlay, &QScrollBar::sliderPressed, this, &PagedViewController::beginDrag);
  connect(m_overlay, &QScrollBar::sliderReleased, &m_idle, qOverload<>(&QTimer::start));
  connect(&pages, &presentation::PageProxyModel::pageNavigationRequested, this, [this](int firstRow) {
    if (!m_pages) return;
    useItemScrolling();
    m_view->scrollTo(m_pages->index(firstRow, 0), QAbstractItemView::PositionAtTop);
    syncPage();
  });
  view->installEventFilter(this);
  view->viewport()->installEventFilter(this);
  view->horizontalScrollBar()->installEventFilter(this);
  view->viewport()->setMouseTracking(true);
  m_overlay->setMouseTracking(true);
  m_overlay->installEventFilter(this);
}
PagedViewController::~PagedViewController() {
  m_idle.stop();
  if (m_windowLayout) m_windowLayout->setPageVisible(*this, false);
  disconnect(m_overlayValueConnection);
  if (m_view) m_view->removeEventFilter(this);
  if (m_viewport) m_viewport->removeEventFilter(this);
  if (m_horizontalBar) m_horizontalBar->removeEventFilter(this);
  if (m_overlay) {
    m_overlay->removeEventFilter(this);
    m_overlay->hide();
    delete m_overlay.data();
  }
}
void PagedViewController::syncPage() {
  if (!m_pages || m_changingMode) return;
  const auto* bar = m_view->verticalScrollBar();
  const int firstRow = m_view->verticalScrollMode() == QAbstractItemView::ScrollPerPixel ? bar->value() / m_rowHeight : bar->value();
  m_pages->syncScrollPosition(firstRow, bar->maximum() > 0 && bar->value() == bar->maximum());
}
void PagedViewController::syncOverlay() {
  if (!m_overlay || m_changingMode) return;
  const QSignalBlocker blocker(m_overlay);
  const auto* bar = m_view->verticalScrollBar();
  m_overlay->setRange(bar->minimum(), bar->maximum());
  m_overlay->setPageStep(bar->pageStep());
  m_overlay->setSingleStep(bar->singleStep());
  m_overlay->setValue(bar->value());
  if (bar->maximum() == bar->minimum()) m_overlay->hide();
}
void PagedViewController::raiseOverlay() {
  if (!m_overlay || !m_view) return;
  m_overlay->raise();
  // Keep RoundedCornerOverlay (WA_TransparentForMouseEvents) deterministically
  // top-most so antialiased outer frame borders always paint over scroll thumbs.
  for (auto overlays = m_view->findChildren<RoundedCornerOverlay*>(QString{}, Qt::FindDirectChildrenOnly); auto* corner : std::as_const(overlays))
    m_overlay->stackUnder(corner);
}
void PagedViewController::showOverlay() {
  if (!m_overlay || m_view->verticalScrollBar()->maximum() <= 0) return;
  m_overlay->show();
  raiseOverlay();
  m_idle.stop();
}
void PagedViewController::useItemScrolling() {
  if (m_view->verticalScrollMode() == QAbstractItemView::ScrollPerItem) return;
  const int firstRow = m_view->verticalScrollBar()->value() / m_rowHeight;
  {
    const QScopedValueRollback<bool> changing(m_changingMode, true);
    m_view->setVerticalScrollMode(QAbstractItemView::ScrollPerItem);
    m_view->verticalScrollBar()->setValue(firstRow);
  }
  syncOverlay();
}
void PagedViewController::beginDrag() {
  m_idle.stop();
  if (m_view->verticalScrollMode() == QAbstractItemView::ScrollPerPixel) return;
  const int firstRow = m_view->verticalScrollBar()->value();
  {
    const QScopedValueRollback<bool> changing(m_changingMode, true);
    m_view->setVerticalScrollMode(QAbstractItemView::ScrollPerPixel);
    m_view->verticalScrollBar()->setValue(firstRow * m_rowHeight);
  }
  syncOverlay();
}
int PagedViewController::availableViewportHeight() const { return availableItemViewportHeight(*m_view); }
QRect PagedViewController::overlayGeometry() const {
  const auto area = m_view->viewport()->geometry();
  return QRect(m_view->layoutDirection() == Qt::RightToLeft ? area.left() + 1 : area.right() - design::scrollBarWidth, area.top() + 2, design::scrollBarWidth,
               std::max(0, area.height() - 4));
}
void PagedViewController::updateGeometry() {
  if (!m_pages || !m_overlay || m_changingMode || m_updatingGeometry) return;
  const QScopedValueRollback<bool> updating(m_updatingGeometry, true);
  auto* viewport = m_view->viewport();
  const int available = availableViewportHeight();
  const int aligned = available / m_rowHeight * m_rowHeight;
  const int targetWidth = std::max(0, m_view->maximumViewportSize().width());
  // Constrain the real viewport, so Qt computes its final scroll offset from
  // whole rows too. A paint mask leaves the final row scrolled behind it.
  // Derive this from the view's capacity, not its previously constrained size,
  // so an interior reflow can grow the viewport again without resizing a window.
  if (viewport->maximumHeight() != aligned) viewport->setMaximumHeight(aligned);
  if (viewport->width() != targetWidth || viewport->height() != aligned) viewport->resize(targetWidth, aligned);
  m_pages->setPageSize(std::max(1, aligned / m_rowHeight));
  syncOverlay();
  const QRect overlayRect = overlayGeometry();
  if (m_overlay->geometry() != overlayRect) m_overlay->setGeometry(overlayRect);
  raiseOverlay();
  syncPage();
}
bool PagedViewController::eventFilter(QObject* object, QEvent* event) {
  if (object == m_view->horizontalScrollBar()) {
    const bool heightChanged =
        event->type() == QEvent::Resize && static_cast<QResizeEvent*>(event)->size().height() != static_cast<QResizeEvent*>(event)->oldSize().height();
    if (event->type() == QEvent::Show || event->type() == QEvent::Hide || heightChanged) {
      m_view->updateGeometry();
      updateGeometry();
    }
  } else if (object == m_view && (event->type() == QEvent::Resize || event->type() == QEvent::Show || event->type() == QEvent::LayoutDirectionChange)) {
    updateGeometry();
    if (event->type() == QEvent::Show) {
      // Publish the constraint to the owning window, including plain QWidget
      // hosts. Only the window coordinator decides whether to resize.
      auto* layout = &PagedWindowLayout::forWindow(m_view->window());
      if (m_windowLayout && m_windowLayout != layout) m_windowLayout->setPageVisible(*this, false);
      m_windowLayout = layout;
      layout->setPageVisible(*this, true);
      QTimer::singleShot(0, this, [this] { updateGeometry(); });
    }
  } else if (object == m_view->viewport() && event->type() == QEvent::Resize && m_overlay) {
    const int aligned = availableViewportHeight() / m_rowHeight * m_rowHeight;
    if (m_view->viewport()->height() != aligned || m_overlay->geometry() != overlayGeometry()) updateGeometry();
  }
  if ((object == m_view->viewport() || object == m_overlay) && event->type() == QEvent::Wheel) {
    useItemScrolling();
    syncPage();
    showOverlay();
    m_idle.start();
  }
  if (object == m_view->viewport()) {
    if (event->type() == QEvent::MouseMove || event->type() == QEvent::Enter) {
      const auto position = event->type() == QEvent::MouseMove ? static_cast<QMouseEvent*>(event)->position() : static_cast<QEnterEvent*>(event)->position();
      m_edgeHovered = m_view->layoutDirection() == Qt::RightToLeft ? position.x() < 2 * design::scrollBarWidth
                                                                   : position.x() >= m_view->viewport()->width() - 2 * design::scrollBarWidth;
      if (m_edgeHovered)
        showOverlay();
      else
        m_idle.start();
    } else if (event->type() == QEvent::Leave) {
      m_edgeHovered = false;
      m_idle.start();
    }
  }
  if (m_overlay && object == m_overlay) {
    if (event->type() == QEvent::Enter) {
      m_overlayHovered = true;
      showOverlay();
    }
    if (event->type() == QEvent::Leave) {
      m_overlayHovered = false;
      m_idle.start();
    }
    if (event->type() == QEvent::MouseMove && m_overlay->isSliderDown()) beginDrag();
    if (event->type() == QEvent::MouseButtonPress) {
      const auto* mouse = static_cast<QMouseEvent*>(event);
      const bool overThumb = static_cast<OverlayScrollBar*>(m_overlay.data())->overThumb(mouse->position().toPoint());
      if (mouse->button() == Qt::LeftButton && overThumb) {
        // Switch before QScrollBar::mousePressEvent records clickOffset and snapBackPosition.
        beginDrag();
      } else if (!overThumb) {
        useItemScrolling();
        syncPage();
      }
    }
  }
  if ((object == m_view || object == m_overlay) && event->type() == QEvent::KeyPress) {
    const auto key = static_cast<QKeyEvent*>(event)->key();
    if (key == Qt::Key_Up || key == Qt::Key_Down || key == Qt::Key_PageUp || key == Qt::Key_PageDown || key == Qt::Key_Home || key == Qt::Key_End) {
      useItemScrolling();
      syncPage();
    }
  }
  if (object == m_view && event->type() == QEvent::Hide) {
    if (m_windowLayout) m_windowLayout->setPageVisible(*this, false);
    m_edgeHovered = m_overlayHovered = false;
    m_idle.stop();
    if (m_overlay) m_overlay->hide();
  }
  return QObject::eventFilter(object, event);
}
}  // namespace uwf::ui
#include "moc_PagedViewController.cpp"
