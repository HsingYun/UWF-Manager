// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#pragma once

// Presents supplied usage state and forwards user intents without reading UWF.
// The alert icon denotes disabled, unavailable or stale state.
// No tray objects are created when the system tray is unavailable.

#include <QObject>
#include <memory>

#include "application/overlay/contracts/OverlayUsage.h"

class QEvent;
class QWidget;

namespace uwf::ui {

class TrayController : public QObject {
  Q_OBJECT
 public:
  // ownerWindow parents menu widgets; controller lifetime is managed separately.
  explicit TrayController(QWidget* ownerWindow, QObject* parent = nullptr);
  ~TrayController() override;

  // Includes retained observations marked stale after a read failure.
  void applyUsageState(app::OverlayUsageState state);
  void setHubState(bool available, bool enabled);
  void setOperationAvailability(bool powerAllowed, bool exitAllowed);

 signals:
  void refreshRequested();
  void activateWindowRequested();
  void toggleHubRequested();
  void safeShutdownRequested();
  void safeRestartRequested();
  void exitApplicationRequested();

 protected:
  bool eventFilter(QObject* obj, QEvent* ev) override;

 private:
  struct Impl;
  std::unique_ptr<Impl> m_impl;
};

}  // namespace uwf::ui
