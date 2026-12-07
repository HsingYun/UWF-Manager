// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#include "presentation/views/commit/CommitInteractionAdapter.h"

#include <QPointer>
#include <QTimer>

#include "presentation/dialogs/Dialogs.h"
#include "presentation/dialogs/ModalExecution.h"
#include "presentation/viewmodels/commit/CommitOperationViewModel.h"
#include "presentation/views/commit/CommitOperationDialog.h"

namespace uwf::ui {
app::CommitInteraction commitInteraction(QWidget* parent, app::TextFileWriter writer, std::shared_ptr<dialogs::FileDialogProvider> files,
                                         std::function<void()> onExecuted) {
  return {[owner = QPointer<QWidget>(parent), needsParent = parent != nullptr, writer = std::move(writer), files = std::move(files),
           onExecuted = std::move(onExecuted)](const app::CommitRequest& request, std::shared_ptr<app::CommitBackend> backend) {
    if (needsParent && !owner) return;
    presentation::CommitOperationViewModel model(request, std::move(backend));
    if (onExecuted) QObject::connect(&model, &presentation::CommitOperationViewModel::executionFinished, &model, onExecuted);
    OwnedModal<CommitOperationDialog> dialog(model, *files, writer, resolveModalParent(owner));
    // Preparation starts after the dialog enters its event loop.
    QTimer::singleShot(0, &model, &presentation::CommitOperationViewModel::start);
    dialog->exec();
  }};
}
}  // namespace uwf::ui
