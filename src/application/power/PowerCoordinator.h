// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#pragma once

#include <QFuture>
#include <QObject>
#include <memory>
#include <stop_token>
#include <variant>

#include "application/commit/contracts/CommitTraversalSource.h"
#include "application/enhanced/contracts/PreshutdownCommitControl.h"
#include "application/execution/BackgroundWork.h"
#include "application/power/contracts/PowerInteraction.h"
#include "application/power/contracts/PowerTypes.h"
#include "application/staging/contracts/FileStagingStore.h"
#include "application/uwf/contracts/UwfMaintenanceRepository.h"

namespace uwf::app {

struct PowerServices {
  std::shared_ptr<UwfMaintenanceRepository> repository;
  std::shared_ptr<app::FileStagingStore> fileStaging;
  std::shared_ptr<const CommitTraversalSource> traversal;
  PreshutdownControlSource preshutdown{};
};

class PowerCoordinator : public QObject {
  Q_OBJECT
 public:
  PowerCoordinator(PowerServices services, PowerInteraction interaction, QObject* parent = nullptr);
  ~PowerCoordinator() override;

  [[nodiscard]] bool active() const { return m_actionActive; }
  void setSuspended(bool suspended) { m_suspended = suspended; }

 public slots:
  void safeShutdown();
  void safeRestart();
  void directRestart();

 signals:
  void activeChanged(bool active);

 private:
  class Operation;
  void execute(PowerAction action, PowerActionDialogMode mode);
  void finishAction();

  PowerServices m_services;
  PowerInteraction m_interaction;
  std::stop_source m_stop;
  QFuture<BackgroundResult<std::monostate>> m_dispatchFuture;
  bool m_actionActive = false;
  bool m_suspended = false;
};

}  // namespace uwf::app
