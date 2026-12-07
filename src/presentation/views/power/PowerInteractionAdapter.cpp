// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#include "presentation/views/power/PowerInteractionAdapter.h"

#include <QPointer>
#include <QWidget>
#include <utility>

#include "application/power/contracts/PowerInteraction.h"
#include "presentation/dialogs/Dialogs.h"
#include "presentation/dialogs/ModalExecution.h"
#include "presentation/viewmodels/staging/FileStagingResultText.h"
#include "presentation/views/power/PowerActionDialog.h"

namespace uwf::ui {

app::PowerInteraction powerInteraction(QWidget* parent) {
  const QPointer<QWidget> dialogParent(parent);
  return app::PowerInteraction{[dialogParent, needsParent = parent != nullptr](app::PowerActionDialogRequest request) {
                                 return (!needsParent || dialogParent) ? runPowerActionDialog(resolveModalParent(dialogParent), std::move(request))
                                                                       : app::PowerActionDialogOutcome::Canceled;
                               },
                               [dialogParent, needsParent = parent != nullptr](const QString& title, const QString& message) {
                                 if (!needsParent || dialogParent) dialogs::warning(resolveModalParent(dialogParent), title, message);
                               },
                               [](const app::FileStagingCommitResult& result) { return presentation::renderFileStagingResult(result); }};
}

}  // namespace uwf::ui
