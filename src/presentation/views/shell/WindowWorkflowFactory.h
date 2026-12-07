// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#pragma once

#include <QString>
#include <cstdint>
#include <functional>
#include <memory>

#include "presentation/viewmodels/commit/CommitDispatcher.h"
#include "presentation/viewmodels/shell/MainWindowViewModel.h"
class QWidget;

namespace uwf::ui {
class WindowWorkflowFactory {
 public:
  virtual ~WindowWorkflowFactory() = default;
  // Implementations bind the created view model to the desktop language-change
  // lifecycle so both MainWindow and headless callers observe retranslation once.
  virtual std::unique_ptr<presentation::MainWindowViewModel> mainWindow(std::shared_ptr<presentation::ViewModelFactory> models, uint32_t totalRamMb,
                                                                        QString systemDrive, QWidget* parent) = 0;
  virtual std::unique_ptr<presentation::CommitDispatcher> commit(std::function<void()> onCommitExecuted,
                                                                 presentation::CommitDispatcher::ActivityChanged activityChanged, QWidget* parent) = 0;
};
}  // namespace uwf::ui
