// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#include "presentation/platform/TrayController.h"

#include <utility>

namespace uwf::ui {

struct TrayController::Impl {
  app::OverlayUsageState usageState{app::OverlayUsageUnavailable{}};
};

TrayController::TrayController(QWidget*, QObject* parent) : QObject(parent), m_impl(std::make_unique<Impl>()) {}
TrayController::~TrayController() = default;
void TrayController::applyUsageState(app::OverlayUsageState state) { m_impl->usageState = std::move(state); }
void TrayController::setHubState(bool, bool) {}
void TrayController::setOperationAvailability(bool, bool) {}
bool TrayController::eventFilter(QObject*, QEvent*) { return false; }

}  // namespace uwf::ui

#include "presentation/platform/moc_TrayController.cpp"
