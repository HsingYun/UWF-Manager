// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#include "presentation/views/files/FilePickerDialogFactory.h"

#include <utility>

#include "presentation/dialogs/ModalExecution.h"
#include "presentation/viewmodels/files/FilePickerViewModel.h"
#include "presentation/views/files/FilePickerDialog.h"

namespace uwf::ui {
namespace {
using dialogs::FileDialogProvider;
using dialogs::FileDialogRequest;
class FilePickerDialogProvider final : public FileDialogProvider {
  std::shared_ptr<const app::FileBrowser> m_browser;
  [[nodiscard]] std::shared_ptr<presentation::FilePickerViewModel> prepareModel(const presentation::FilePickerViewModel::Mode mode,
                                                                                const FileDialogRequest& request) const {
    auto model = std::make_shared<presentation::FilePickerViewModel>(mode, m_browser);
    model->setFilters(request.filter);
    model->setAllowedRoots(request.allowedRoots);
    model->setAllowVolumeRoot(!request.disallowVolumeRoot);
    return model;
  }
  QStringList pick(QWidget* parent, const FileDialogRequest& request, const presentation::FilePickerViewModel::Mode mode) {
    auto model = prepareModel(mode, request);
    OwnedModal<FilePickerDialog> dialog(model, request.title, resolveModalParent(parent));
    model->start(request.initialPath);
    return dialog->exec() == QDialog::Accepted && dialog ? dialog->selectedPaths() : QStringList{};
  }

 public:
  explicit FilePickerDialogProvider(std::shared_ptr<const app::FileBrowser> browser) : m_browser(std::move(browser)) {}
  QStringList openFiles(QWidget* parent, const FileDialogRequest& request) override {
    return pick(parent, request, presentation::FilePickerViewModel::Mode::OpenFiles);
  }
  QString openFile(QWidget* parent, const FileDialogRequest& request) override {
    return pick(parent, request, presentation::FilePickerViewModel::Mode::OpenFile).value(0);
  }
  QString selectDirectory(QWidget* parent, const FileDialogRequest& request) override {
    return pick(parent, request, presentation::FilePickerViewModel::Mode::Directory).value(0);
  }
  QString saveFile(QWidget* parent, const FileDialogRequest& request) override {
    return pick(parent, request, presentation::FilePickerViewModel::Mode::SaveFile).value(0);
  }
  QVector<app::FileBrowserEntry> openItems(QWidget* parent, const FileDialogRequest& request) override {
    auto model = prepareModel(presentation::FilePickerViewModel::Mode::Mixed, request);
    OwnedModal<FilePickerDialog> dialog(model, request.title, resolveModalParent(parent));
    model->start(request.initialPath);
    return dialog->exec() == QDialog::Accepted && dialog ? dialog->selectedItems() : QVector<app::FileBrowserEntry>{};
  }
};
}  // namespace
std::unique_ptr<dialogs::FileDialogProvider> createFilePickerDialogs(std::shared_ptr<const app::FileBrowser> browser) {
  return std::make_unique<FilePickerDialogProvider>(std::move(browser));
}
}  // namespace uwf::ui
