// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#pragma once

#include <cstdint>

#include "application/configuration/volumes/VolumeConfigurationEditor.h"
#include "presentation/viewmodels/configuration/ExclusionListViewModel.h"
#include "presentation/viewmodels/configuration/OverlayMaintenanceViewModel.h"

namespace uwf::presentation {
[[nodiscard]] QString volumeSupportText(core::VolumeSupport support, const std::string& fileSystem);
[[nodiscard]] QString volumeRegistrationText(const core::VolumeInfo& volume);
[[nodiscard]] QString volumeCurrentProtectionText(const app::VolumeStatusEditor& status);
class VolumeConfigurationViewModel final : public QObject {
  Q_OBJECT
 public:
  using SnapshotState = app::VolumeConfigurationEditor::SnapshotState;
  struct CommitContext {
    bool allowed = true;
    QString restriction = {};
    std::optional<QString> workspaceDiagnostic = {};
    bool operator==(const CommitContext&) const = default;
  };
  struct HeaderPresentation {
    enum class SupportBanner { None, Unsupported, Notice };
    QString heading;
    QString headingToolTip;
    QString label;
    QString metadata;
    SupportBanner supportBanner = SupportBanner::None;
    QString supportText;
  };
  struct CommitAvailability {
    bool files = false;
    bool registry = false;
    bool registryDeletion = false;
    bool overlay = false;
    QString overlayHint, commitHint, registryHint, registryDeletionHint, individualNote, menuHint;
    OverlayMaintenanceViewModel::FullCommitState fullCommit;
    bool removeFullCommitDraft = false;
    bool menu = false;
  };
  explicit VolumeConfigurationViewModel(std::shared_ptr<app::VolumeConfigurationEditor> editor, std::shared_ptr<OverlayMaintenanceViewModel> maintenance = {});
  [[nodiscard]] const std::shared_ptr<app::VolumeConfigurationEditor>& editor() const { return m_editor; }
  [[nodiscard]] const core::VolumeInfo& volume() const { return m_editor->volume(); }
  [[nodiscard]] QString driveLetter() const { return m_editor->driveLetter(); }
  [[nodiscard]] QString volumeIdentity() const { return m_editor->volumeIdentity(); }
  [[nodiscard]] const std::shared_ptr<app::VolumeStatusEditor>& status() const { return m_editor->status(); }
  [[nodiscard]] const app::VolumeConfigurationDraft& statusDraft() const { return m_editor->status()->draft(); }
  [[nodiscard]] bool statusControlsEnabled() const { return m_editor->status()->controlsEnabled(); }
  [[nodiscard]] bool bindingEnabled() const { return m_editor->status()->bindingEnabled(); }
  [[nodiscard]] bool driveLetterBindingAllowed() const { return m_editor->status()->driveLetterBindingAllowed(); }
  [[nodiscard]] std::optional<bool> currentProtection() const { return m_editor->status()->currentProtection(); }
  [[nodiscard]] QString currentProtectionText() const { return volumeCurrentProtectionText(*m_editor->status()); }
  bool editProtection(bool value) { return m_editor->status()->editProtection(value); }
  bool editBinding(core::VolumeBinding value) { return m_editor->status()->editBinding(value); }
  [[nodiscard]] const std::shared_ptr<ExclusionListViewModel>& files() const { return m_files; }
  [[nodiscard]] const std::shared_ptr<ExclusionListViewModel>& registry() const { return m_registry; }
  [[nodiscard]] app::FileStagingConflictPolicy& fileConflicts() const { return m_editor->fileConflicts(); }
  [[nodiscard]] const SnapshotState& snapshotState() const { return m_editor->snapshotState(); }
  [[nodiscard]] bool supportsProtection() const { return m_editor->supportsProtection(); }
  [[nodiscard]] bool supportsFileOperations() const { return m_editor->supportsFileOperations(); }
  [[nodiscard]] QString capacityText() const;
  [[nodiscard]] HeaderPresentation headerPresentation() const;
  [[nodiscard]] CommitAvailability commitAvailability() const;
  [[nodiscard]] std::optional<QString> diagnostic() const;
  void removeFullCommitDraft();
  void setCommitContext(CommitContext context);
  void retranslate();
  [[nodiscard]] bool currentReadOnlyMediaActive() const;
  [[nodiscard]] bool currentHormActive() const;
  [[nodiscard]] QString runtimeNotice() const;
  [[nodiscard]] OverlayMaintenanceViewModel::RuntimeNotice runtimePresentation() const;
 signals:
  void stateChanged();
  void pendingChanged();
  void statusAvailabilityChanged();
  void statusStateChanged();

 private:
  void updateRuntimePresentation();
  std::shared_ptr<app::VolumeConfigurationEditor> m_editor;
  std::shared_ptr<ExclusionListViewModel> m_files;
  std::shared_ptr<ExclusionListViewModel> m_registry;
  std::shared_ptr<OverlayMaintenanceViewModel> m_maintenance;
  CommitContext m_commitContext;
  std::uint64_t m_presentationGeneration = 0;
};
}  // namespace uwf::presentation
