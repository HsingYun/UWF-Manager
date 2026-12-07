// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#pragma once

#include <QList>
#include <QPointer>
#include <QScopeGuard>
#include <optional>
#include <utility>

namespace uwf::presentation {

// Serializes reentrant model publication on a QObject owner, coalescing
// overlapping updates so only the latest payload is applied next.
template <typename Payload>
class LatestPublishGate final {
 public:
  [[nodiscard]] bool active() const noexcept { return m_active; }

  template <typename Owner, typename Publish>
  void publish(Owner* const owner, Payload payload, Publish&& apply) {
    m_pending = std::move(payload);
    if (m_active) return;
    m_active = true;
    const QPointer<Owner> guard(owner);
    const auto release = qScopeGuard([this, guard] {
      if (guard) m_active = false;
    });
    while (m_pending) {
      auto next = std::move(*std::exchange(m_pending, std::nullopt));
      apply(std::move(next));
      if (!guard) return;
    }
  }

 private:
  std::optional<Payload> m_pending;
  bool m_active = false;
};

// Serializes reentrant parameterless model rebuilds on a QObject owner,
// coalescing overlapping invalidations into one follow-up pass.
class CoalescedRebuildGate final {
 public:
  template <typename Owner, typename Rebuild>
  void run(Owner* const owner, Rebuild&& rebuild) {
    m_pending = true;
    if (m_active) return;
    m_active = true;
    const QPointer<Owner> guard(owner);
    const auto release = qScopeGuard([this, guard] {
      if (guard) m_active = false;
    });
    while (m_pending) {
      m_pending = false;
      rebuild();
      if (!guard) return;
    }
  }

 private:
  bool m_active = false;
  bool m_pending = false;
};

// Serializes reentrant FIFO model insertions on a QObject owner so nested
// appends never overlap beginInsertRows/endInsertRows pairs.
template <typename Payload>
class QueuedPublishGate final {
 public:
  [[nodiscard]] bool active() const noexcept { return m_active; }

  template <typename Owner, typename Publish>
  void publish(Owner* const owner, Payload payload, Publish&& apply) {
    m_pending.append(std::move(payload));
    if (m_active) return;
    m_active = true;
    const QPointer<Owner> guard(owner);
    const auto release = qScopeGuard([this, guard] {
      if (guard) m_active = false;
    });
    while (!m_pending.isEmpty()) {
      auto next = m_pending.takeFirst();
      apply(std::move(next));
      if (!guard) return;
    }
  }

 private:
  QList<Payload> m_pending;
  bool m_active = false;
};

}  // namespace uwf::presentation
