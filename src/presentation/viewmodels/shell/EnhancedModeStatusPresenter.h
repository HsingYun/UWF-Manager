// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#pragma once

#include <QObject>
#include <QTimer>
#include <exception>
#include <memory>

#include "application/enhanced/EnhancedModeSession.h"
#include "application/enhanced/contracts/EnhancedModeStatus.h"

namespace uwf::presentation {

// Owns the enhanced-mode session, status retry backoff, and icon-tone projection
// for the main window without exposing raw SCM/agent enums to the View.
class EnhancedModeStatusPresenter final : public QObject {
  Q_OBJECT
 public:
  enum class IconTone { Default, Accent, Success, Warning };

  explicit EnhancedModeStatusPresenter(std::unique_ptr<app::EnhancedModeSession> session, QObject* parent = nullptr);
  ~EnhancedModeStatusPresenter() override;

  [[nodiscard]] bool available() const { return static_cast<bool>(m_session); }
  [[nodiscard]] bool operationInProgress() const { return m_session && m_session->actions().operationInProgress(); }
  [[nodiscard]] const app::EnhancedModeStatus& status() const { return m_status; }
  [[nodiscard]] std::shared_ptr<app::EnhancedModeActions> sharedActions() const { return m_session ? m_session->sharedActions() : nullptr; }
  [[nodiscard]] IconTone iconTone() const;
  void refresh();

 signals:
  void statusChanged(const uwf::app::EnhancedModeStatus& status);
  void appearanceChanged();
  void operationAvailabilityChanged();

 private:
  void applyStatus(const app::EnhancedModeStatus& status);
  void handleRefreshFailure(std::exception_ptr failure);
  void recordFailure(const QString& detail);

  static constexpr int kRetryInitialMs = 1000;
  static constexpr int kRetryMaximumMs = 30'000;

  std::unique_ptr<app::EnhancedModeSession> m_session;
  app::EnhancedModeStatus m_status;
  QTimer m_retryTimer;
  int m_retryDelayMs = kRetryInitialMs;
};

}  // namespace uwf::presentation
