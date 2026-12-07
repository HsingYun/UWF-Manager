// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#pragma once

#include <QApplication>
#include <QPointer>
#include <QWidget>
#include <utility>

namespace uwf::ui {

[[nodiscard]] inline QWidget* resolveModalParent(QWidget* owner) {
  if (!owner) return nullptr;
  const QWidget* ownerWindow = owner->window();
  auto* active = QApplication::activeModalWidget();
  for (auto* ancestor = active; ancestor; ancestor = ancestor->parentWidget())
    if (ancestor == owner || ancestor == ownerWindow) return active;
  return owner;
}

// Heap-owns a parented modal widget (QDialog / QMenu) across nested exec() loops.
// If the parent widget is destroyed while exec() is running, Qt destroys the child
// safely on the heap and nulls the QPointer instead of deleting a stack address;
// otherwise the destructor deletes the widget deterministically on scope exit.
template <typename Widget>
class OwnedModal final {
 public:
  template <typename... Args>
  explicit OwnedModal(Args&&... args) : m_widget(new Widget(std::forward<Args>(args)...)) {}

  ~OwnedModal() { delete m_widget.data(); }

  OwnedModal(const OwnedModal&) = delete;
  OwnedModal& operator=(const OwnedModal&) = delete;
  OwnedModal(OwnedModal&&) = delete;
  OwnedModal& operator=(OwnedModal&&) = delete;

  [[nodiscard]] explicit operator bool() const noexcept { return !m_widget.isNull(); }
  [[nodiscard]] Widget* get() const noexcept { return m_widget.data(); }
  [[nodiscard]] Widget* operator->() const noexcept { return m_widget.data(); }
  [[nodiscard]] Widget& operator*() const noexcept { return *m_widget; }

 private:
  QPointer<Widget> m_widget;
};

}  // namespace uwf::ui
