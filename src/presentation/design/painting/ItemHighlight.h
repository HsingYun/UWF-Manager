// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#pragma once

#include <QHash>
#include <QObject>
#include <cstdint>

class QVariantAnimation;
class QWidget;

namespace uwf::ui {

class ItemHighlight final : public QObject {
  Q_OBJECT
 public:
  // itemKey must be a stable item identity (such as row index or action pointer),
  // never a viewport-relative coordinate that shifts during scrolling.
  [[nodiscard]] static qreal opacity(const QWidget* viewport, std::uint64_t itemKey, bool active);

 protected:
  bool eventFilter(QObject* object, QEvent* event) override;

 private:
  explicit ItemHighlight(QWidget* viewport);
  void stopAll(bool repaintViewport);
  struct Transition {
    QVariantAnimation* animation = nullptr;
    bool active = false;
  };
  QWidget* m_viewport;
  QHash<std::uint64_t, Transition> m_items;
  bool m_suppressUpdate = false;
};

}  // namespace uwf::ui
