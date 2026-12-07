// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#pragma once

#include <QObject>
#include <QString>
#include <memory>

#include "application/startup/ApplicationCommand.h"

namespace uwf::windows {

// Coordinates primary-instance ownership and activation through authenticated IPC.
class SecureSingleInstance final : public QObject {
  Q_OBJECT
 public:
  struct Scope {
    // Empty selects the default scope. Other values are hashed into the pipe
    // name to isolate logical instances without changing peer authentication.
    QString discriminator;
  };

  enum class AcquireResult {
    Primary,
    ForwardedExisting,
    ExistingUnacknowledged,
    Unprotected,
  };

  explicit SecureSingleInstance(QObject* parent = nullptr);
  explicit SecureSingleInstance(const Scope& scope, QObject* parent = nullptr);
  ~SecureSingleInstance() override;

  SecureSingleInstance(const SecureSingleInstance&) = delete;
  SecureSingleInstance& operator=(const SecureSingleInstance&) = delete;

  // Forwards Activate/EnsureRunning to a trusted peer with a correlated reply,
  // or registers this process. An existing listener retains its scope even if
  // the exchange fails. Unprotected permits startup when ownership and
  // forwarding are both unavailable.
  [[nodiscard]] AcquireResult acquire(app::ApplicationCommandKind command = app::ApplicationCommandKind::Activate);
  [[nodiscard]] QString errorString() const;

  // Call after connecting activationRequested; earlier requests are coalesced.
  void enableCommandNotifications();
  void stop();

 signals:
  void activationRequested();

 private:
  class Impl;
  std::unique_ptr<Impl> m_impl;

  void deliverPendingActivation();
};

}  // namespace uwf::windows
