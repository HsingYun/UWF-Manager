// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#pragma once

// Read-only text sized to its full document; its host owns scrolling.

#include <QFont>
#include <QTextBrowser>
#include <cstdint>
#include <optional>

#include "design/DesignTokens.h"

namespace uwf::ui {

class ContentHintBox final : public QTextBrowser {
  Q_OBJECT
 public:
  explicit ContentHintBox(QWidget* parent = nullptr);
  [[nodiscard]] QSize sizeHint() const override;
  [[nodiscard]] QSize minimumSizeHint() const override;
  [[nodiscard]] int heightForWidth(int width) const override;
  void setLineHeight(qreal pixels);
  void setColorRole(design::Color role);

 protected:
  void changeEvent(QEvent* event) override;
  void mouseMoveEvent(QMouseEvent* event) override;
  void leaveEvent(QEvent* event) override;
  void wheelEvent(QWheelEvent* event) override;

 private:
  void scheduleGeometryUpdate();
  void formatDocument();
  void syncPalette();
  void invalidateHeightCache();
  bool m_geometryUpdateQueued = false;
  bool m_formatting = false;
  bool m_syncingPalette = false;
  qreal m_lineHeight = 0;
  std::optional<design::Color> m_colorRole;
  std::uint64_t m_documentRevision = 1;
  mutable std::uint64_t m_cachedRevision = 0;
  mutable int m_cachedWidth = -1;
  mutable int m_cachedHeight = 0;
  mutable QTextOption::WrapMode m_cachedWrapMode = QTextOption::WrapAtWordBoundaryOrAnywhere;
  mutable QFont m_cachedFont;
};

}  // namespace uwf::ui
