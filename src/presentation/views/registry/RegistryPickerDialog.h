// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#pragma once

#include <QString>
#include <memory>
#include <optional>

#include "presentation/dialogs/PanelDialog.h"
#include "presentation/viewmodels/registry/RegistryPickerViewModel.h"

class QLineEdit;
class QPushButton;
class QTableView;
class QTreeView;
class QStackedWidget;
class QVBoxLayout;

namespace uwf::ui {

class ContentHintBox;
class DialogLayout;
class VerticalScrollArea;
class ContentState;
class TextLabel;

// The view renders model snapshots; registry I/O and navigation run asynchronously.

class RegistryPickerDialog : public PanelDialog {
  Q_OBJECT
 public:
  using Mode = presentation::RegistryPickerViewModel::Mode;
  using Result = presentation::RegistryPickerViewModel::Result;
  using KeyAvailability = presentation::RegistryPickerViewModel::KeyAvailability;
  using AvailabilityChecker = presentation::RegistryPickerViewModel::AvailabilityChecker;

  RegistryPickerDialog(std::shared_ptr<presentation::RegistryPickerViewModel> model, const QString& title, QWidget* parent = nullptr);

  // Overrides node selection, expansion and acceptance policy.
  void setAvailabilityChecker(AvailabilityChecker checker);

  // Selects the path or its deepest accessible ancestor.
  void preselectKey(const QString& key);

  // Cancellation returns nullopt.
  [[nodiscard]] std::optional<Result> selection() const { return m_viewModel->selection(); }

  // Runs the modal picker with an optional availability policy.
  [[nodiscard]] static std::optional<Result> pick(std::shared_ptr<presentation::RegistryPickerViewModel> model, const QString& title, QWidget* parent = nullptr,
                                                  AvailabilityChecker checker = {}, const QString& preselectKey = {});

 private:
  bool requestRejection() override;

  void buildUi();
  void buildAddressBar(QVBoxLayout* root);
  void buildBrowserSplitter(QVBoxLayout* root);
  void buildSelectionSummary(QVBoxLayout* root, DialogLayout* frame);
  void expandMachineRoot();
  void populateRootHives();
  void onTreeSelectionChanged();
  void onValueSelectionChanged();
  void onAddressBarReturnPressed();
  void onRefresh();
  void refreshValueTable(const QString& keyPath);
  void renderAccessState();
  void navigateTo(const QString& keyPath,
                  presentation::RegistryPickerViewModel::NavigationMode mode = presentation::RegistryPickerViewModel::NavigationMode::FallbackToAncestor);
  void refreshSelectionLabels();
  void syncAddressBar();
  void updateOkButton();
  void clearNavigationNotice();
  void tryRestoreRefreshedValue();

  [[nodiscard]] QString currentKeyPath() const;
  [[nodiscard]] std::optional<QString> currentValueName() const;

  [[nodiscard]] bool supportsValueSelection() const { return m_viewModel->supportsValueSelection(); }

 private:
  struct RefreshRestore {
    QString key;
    std::optional<QString> valueName;
  };
  std::shared_ptr<presentation::RegistryPickerViewModel> m_viewModel;
  std::optional<RefreshRestore> m_pendingRefreshRestore;
  QString m_exactAddressLookup;
  QString m_navigationNotice;
  bool m_applyingNavigation = false;

  QLineEdit* m_addressBar = nullptr;
  QTreeView* m_tree = nullptr;
  QTableView* m_valueTable = nullptr;
  QStackedWidget* m_details = nullptr;
  ContentState* m_accessError = nullptr;
  ContentHintBox* m_errorPath = nullptr;
  ContentHintBox* m_errorDetail = nullptr;
  TextLabel* m_keyLabel = nullptr;
  TextLabel* m_valueLabel = nullptr;
  QPushButton* m_wholeKey = nullptr;
  QPushButton* m_okBtn = nullptr;
};

}  // namespace uwf::ui
