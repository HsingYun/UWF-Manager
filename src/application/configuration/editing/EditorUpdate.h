// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#pragma once

#include <QPointer>
#include <QSignalBlocker>
#include <algorithm>
#include <array>
#include <functional>
#include <initializer_list>
#include <optional>
#include <span>
#include <utility>
#include <vector>

namespace uwf::app {
// Signal suppression and guarded publication are one protocol. Editors choose
// their business notifications; the session resumes every participant first.
template <class Editor>
class EditorSignalScope {
 public:
  explicit EditorSignalScope(Editor& editor, std::initializer_list<QObject*> children = {}) : m_editor(&editor), m_blocker(std::in_place, editor) {
    m_blocks.reserve(children.size());
    for (auto* child : children)
      if (child) m_blocks.emplace_back(*child);
  }
  EditorSignalScope(EditorSignalScope&& other) noexcept
      : m_editor(std::exchange(other.m_editor, {})), m_blocker(std::move(other.m_blocker)), m_blocks(std::move(other.m_blocks)) {}
  EditorSignalScope(const EditorSignalScope&) = delete;
  EditorSignalScope& operator=(const EditorSignalScope&) = delete;
  ~EditorSignalScope() { resume(); }
  void resume() {
    if (!m_editor && m_blocker) m_blocker->dismiss();
    m_blocker.reset();
    for (auto& block : m_blocks) {
      if (!block.object && block.blocker) block.blocker->dismiss();
      block.blocker.reset();
    }
    m_blocks.clear();
  }

 protected:
  using Continue = std::function<bool()>;
  [[nodiscard]] bool current(const Continue& guard) const { return m_editor && (!guard || guard()) && m_editor; }
  template <class Sender, class... Signals>
  [[nodiscard]] bool publish(const Continue& guard, Sender* sender, Signals... notifications) const {
    if (!current(guard)) return false;
    for (auto signal : std::array{notifications...}) {
      (sender->*signal)();
      if (!current(guard)) return false;
    }
    return true;
  }
  QPointer<Editor> m_editor;

 private:
  struct Block {
    explicit Block(QObject& owner) : object(&owner), blocker(std::in_place, owner) {}
    QPointer<QObject> object;
    std::optional<QSignalBlocker> blocker;
  };
  std::optional<QSignalBlocker> m_blocker;
  std::vector<Block> m_blocks;
};

// The exposed properties determine whether an availability notification is due.
// Read them again at publication: an earlier synchronous observer may have edited them.
template <class Editor, auto... Properties>
class EditorAvailability {
 public:
  explicit EditorAvailability(const Editor& editor) : m_before(read(editor)) {}
  [[nodiscard]] bool changed(const Editor& editor) const { return m_before != read(editor); }

 private:
  static std::array<bool, sizeof...(Properties)> read(const Editor& editor) { return {(editor.*Properties)()...}; }
  std::array<bool, sizeof...(Properties)> m_before;
};

template <class Editor, auto... Properties>
class EditorUpdate final : public EditorSignalScope<Editor> {
 public:
  using Signal = void (Editor::*)();
  using Availability = EditorAvailability<Editor, Properties...>;
  using Continue = typename EditorSignalScope<Editor>::Continue;
  template <auto& Snapshot, Signal AvailabilityChanged = nullptr>
  static EditorUpdate begin(Editor& editor) {
    // A full snapshot may already publish availability unconditionally.
    constexpr bool appendAvailability = AvailabilityChanged != nullptr && std::ranges::find(Snapshot, AvailabilityChanged) == std::ranges::end(Snapshot);
    return {editor, Snapshot, AvailabilityChanged, appendAvailability};
  }
  [[nodiscard]] bool publishAvailability(const Continue& guard = {}) const {
    if (!this->current(guard)) return false;
    return !m_availability || !m_initial.changed(*this->m_editor) || this->publish(guard, this->m_editor.data(), m_availability);
  }
  [[nodiscard]] bool publishSnapshot(const Continue& guard = {}) const {
    for (auto signal : m_snapshot)
      if (!this->publish(guard, this->m_editor.data(), signal)) return false;
    return !m_appendAvailability || publishAvailability(guard);
  }

 private:
  EditorUpdate(Editor& editor, std::span<const Signal> snapshot, Signal availability, bool appendAvailability)
      : EditorSignalScope<Editor>(editor), m_snapshot(snapshot), m_availability(availability), m_appendAvailability(appendAvailability), m_initial(editor) {}
  std::span<const Signal> m_snapshot;
  Signal m_availability;
  bool m_appendAvailability;
  Availability m_initial;
};

struct BatchState {
  int depth = 0;
  bool changed = false;
  void begin() noexcept { ++depth; }
  [[nodiscard]] bool defer() noexcept {
    if (depth <= 0) return false;
    changed = true;
    return true;
  }
  [[nodiscard]] bool finish() noexcept { return --depth == 0 && std::exchange(changed, false); }
};

// Coalesce nested editor mutations into one change notification on unwind.
template <class Editor>
class BatchGuard final {
 public:
  explicit BatchGuard(Editor& owner) noexcept : m_owner(&owner) { m_owner->beginBatchScope(); }
  ~BatchGuard() {
    if (m_owner) m_owner->finishBatch();
  }
  BatchGuard(const BatchGuard&) = delete;
  BatchGuard& operator=(const BatchGuard&) = delete;
  BatchGuard(BatchGuard&& other) noexcept : m_owner(std::exchange(other.m_owner, nullptr)) {}
  BatchGuard& operator=(BatchGuard&&) = delete;

 private:
  QPointer<Editor> m_owner;
};
}  // namespace uwf::app
