// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#pragma once

#include <QElapsedTimer>
#include <QObject>
#include <QTimer>
#include <chrono>

#include "presentation/viewmodels/common/AutomaticCommitText.h"
#include "presentation/viewmodels/common/PresentationTiming.h"
#include "presentation/viewmodels/power/PowerDialogState.h"

namespace uwf::presentation {

class PowerDialogViewModel final : public QObject {
  Q_OBJECT
 public:
  enum class TotalEmphasis { Compact, Standard, Hero };
  struct PresentationState {
    QString windowTitle;
    QString description;
    QString headerIcon;
    QString summaryIcon;
    QString summaryTitle;
    QString totalText;
    QString unitsText;
    QString detailText;
    QString percentageText;
    QString currentPath;
    QString noteText;
    QString noteIcon;
    QString failureNoticeText;
    QString footerIcon;
    QString footerText;
    QString actionText;
    QString actionIcon;
    QString cancelText;
    TotalEmphasis totalEmphasis = TotalEmphasis::Standard;
    int progressMaximum = 1;
    int progressValue = 0;
    bool totalMuted = false;
    bool spinnerVisible = false;
    bool totalsVisible = true;
    bool unitsVisible = false;
    bool detailVisible = false;
    bool progressVisible = false;
    bool percentageVisible = false;
    bool currentPathVisible = false;
    bool failureDisclosureVisible = false;
    bool noteVisible = true;
    bool failureNoticeVisible = false;
    bool leadingVisible = true;
    bool directVisible = true;
    bool directEnabled = true;
    bool footerInfoVisible = false;
    bool actionVisible = true;
    bool actionEnabled = false;
    bool actionDestructive = false;
    bool rejectionEnabled = true;
    bool failureLayout = false;
  };
  explicit PowerDialogViewModel(app::PowerActionDialogRequest request,
                                std::chrono::milliseconds minimumPreparationDuration = timing::kMinimumProgressDisplayDuration);
  [[nodiscard]] bool preparationRequired() const { return m_preparation.required; }
  [[nodiscard]] std::size_t filesToCommit() const { return m_plan.filesToCommit; }
  [[nodiscard]] bool hasStaging() const { return static_cast<bool>(m_plan.advance); }
  [[nodiscard]] const app::AutomaticCommitSummary& automaticCommitSummary() const { return m_plan.automaticCommit; }
  [[nodiscard]] AutomaticCommitPresentation automaticCommitPresentation() const;
  [[nodiscard]] PresentationState presentationState() const;
  [[nodiscard]] bool stagingStarted() const { return m_execution.started; }
  [[nodiscard]] bool canContinueAfterStagingFailure() const { return m_execution.failureCanContinue; }
  [[nodiscard]] PowerDialogState::State state() const { return m_lifecycle.state(); }
  void start();
  void confirm();
  void confirmDirect();
  void beginDirectConfirmation();
  void cancelDirectConfirmation();
  [[nodiscard]] app::PowerActionDialogOutcome finish(bool accepted);
 signals:
  void failureObserved(const uwf::app::PowerStagingProgress& status);
  void progressChanged(const uwf::app::PowerStagingProgress& status);
  void preparationReady();
  void stagingBegan();
  void preparationBegan();
  void accepted();

 private:
  struct StagingPlan {
    std::size_t filesToCommit = 0;
    app::AutomaticCommitSummary automaticCommit{};
    app::AutomaticCommitProposal proposal{};
    std::function<app::PowerStagingProgress()> advance;
  };
  struct ReviewedPlan {
    std::size_t filesToCommit = 0;
    bool hasStaging = false;
    app::AutomaticCommitSummary automaticCommit{};
    app::AutomaticCommitProposal proposal{};
    bool operator==(const ReviewedPlan&) const = default;
  };
  struct PreparationState {
    bool required = false;
    QTimer timer;
    QElapsedTimer elapsed;
    std::chrono::milliseconds minimumDuration{};
    std::optional<app::PowerStagingPreparation> completed;
    bool directConfirmationOpen = false;
    bool polling = false;
    bool revalidating = false;
    bool finalChecked = false;
  };
  struct ExecutionState {
    QTimer stepTimer;
    bool started = false;
    bool failureCanContinue = false;
    int displayedProgress = 0;
    bool hasProgress = false;
    app::PowerStagingProgress lastProgress{};
    QString lastCurrentPath;
    void resetForRun() {
      started = true;
      displayedProgress = 0;
      hasProgress = false;
      lastProgress = {};
      lastCurrentPath.clear();
    }
  };
  [[nodiscard]] ReviewedPlan currentReviewedPlan() const { return {m_plan.filesToCommit, hasStaging(), m_plan.automaticCommit, m_plan.proposal}; }
  void pollPreparation();
  void advanceStaging();
  void showFailure(const app::PowerStagingProgress& status);
  void recordProgress(const app::PowerStagingProgress& status);
  app::PowerActionDialogRequest m_request;
  PowerDialogState m_lifecycle;
  StagingPlan m_plan;
  ReviewedPlan m_reviewed;
  PreparationState m_preparation;
  ExecutionState m_execution;
};
}  // namespace uwf::presentation
