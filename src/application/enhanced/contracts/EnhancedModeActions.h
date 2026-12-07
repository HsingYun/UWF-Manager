// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#pragma once

#include <QObject>
#include <exception>
#include <functional>
#include <stop_token>

#include "application/enhanced/contracts/EnhancedModeStatus.h"

namespace uwf::app {
class EnhancedModeActions : public QObject {
  Q_OBJECT
 public:
  using QObject::QObject;
  ~EnhancedModeActions() override;
  // An observation completes through statusChanged or refreshFailed on the owner's thread.
  virtual void requestRefresh() = 0;
  virtual void setAgentState(EnhancedModeAgentState state) = 0;
  void requestChange(EnhancedModeAction action, const QString& serviceDescription = {});
  [[nodiscard]] bool operationInProgress() const { return m_operationInProgress; }
 signals:
  void statusChanged(uwf::app::EnhancedModeStatus status);
  void refreshFailed(std::exception_ptr failure);
  void agentConnectionStateChanged(uwf::app::EnhancedModeAgentState state);
  void operationStarted();
  void operationFinished(uwf::app::EnhancedModeAction action, const uwf::app::EnhancedModeChangeResult& result, std::exception_ptr failure);

 protected:
  using ChangeWork = std::function<EnhancedModeChangeResult()>;
  // Only requestChange admits work. Prepared work owns its inputs and must not
  // capture the QObject receiver.
  [[nodiscard]] virtual ChangeWork prepareChange(EnhancedModeAction action, const QString& serviceDescription) = 0;
  virtual void acceptChangeResult(EnhancedModeChangeResult& result) {
    if (result.status) emit statusChanged(*result.status);
  }
  [[nodiscard]] std::stop_token stopToken() const noexcept { return m_stop.get_token(); }

 private:
  bool m_operationInProgress = false;
  std::stop_source m_stop;
};
}  // namespace uwf::app
