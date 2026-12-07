// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>

#include "application/configuration/editing/EditorUpdate.h"
#include "application/configuration/exclusions/ExclusionEditor.h"
#include "application/configuration/volumes/VolumeStatusEditor.h"
#include "domain/uwf/policies/CommitPolicy.h"
#include "domain/uwf/policies/ConfigurationModePolicy.h"

namespace uwf::app {

class VolumeConfigurationEditor final : public QObject {
  Q_OBJECT
 public:
  struct Dependencies {
    std::shared_ptr<app::VolumeConfigurationState> state;
    std::shared_ptr<ExclusionEditor> registry;
    std::shared_ptr<const FileBrowser> files;
  };
  struct SnapshotState {
    bool available = false;
    QString unavailableReason;
    bool editable = false;
    bool elevated = false;
    core::ConfigurationModeState mode{false, {}, {}};
    std::optional<core::VolumeRecord> current, next;
    std::optional<bool> currentProtection;
    [[nodiscard]] bool currentProtected() const { return currentProtection == true; }
  };

  VolumeConfigurationEditor(core::VolumeInfo volume, bool hostsRegistry, Dependencies dependencies = {});
  [[nodiscard]] const core::VolumeInfo& volume() const { return m_volume; }
  [[nodiscard]] static QString volumeIdentity(const core::VolumeInfo& volume);
  [[nodiscard]] QString volumeIdentity() const { return volumeIdentity(m_volume); }
  [[nodiscard]] QString configurationVolumeId() const;
  [[nodiscard]] QString driveLetter() const { return QString::fromStdString(m_volume.driveLetter); }
  [[nodiscard]] bool editingAllowed() const { return m_status->editingAllowed(); }
  // Manual data maintenance has a target-specific capability check. A locked
  // ordinary configuration hive must not act as a second, broader commit gate.
  [[nodiscard]] bool maintenanceEditingAllowed() const { return m_editingAllowed && m_snapshot.editable; }
  [[nodiscard]] bool protectionEditingAllowed() const { return m_status->controlsEnabled(); }
  struct CommitEligibility {
    bool globalFilterOn = false;
    std::optional<bool> volumeProtection;
    bool hasRegistry = false;
    bool supportsFileOperations = false;
    bool isNtfs = false;
    core::CommitRuntimeMode runtimeMode = core::CommitRuntimeMode::Unknown;
    bool files = false;
    bool registry = false;
    bool registryDeletion = false;
    bool overlay = false;
  };
  [[nodiscard]] bool supportsProtection() const { return m_state->supported; }
  [[nodiscard]] bool supportsFileOperations() const { return !m_volume.driveLetter.empty() && core::supportsFileOverlayOperations(m_volume.support); }
  [[nodiscard]] CommitEligibility commitEligibility(bool hostAllowed) const;
  [[nodiscard]] const std::shared_ptr<VolumeStatusEditor>& status() const { return m_status; }
  [[nodiscard]] const std::shared_ptr<ExclusionEditor>& files() const { return m_files; }
  [[nodiscard]] const std::shared_ptr<ExclusionEditor>& registry() const { return m_registry; }
  [[nodiscard]] app::FileStagingConflictPolicy& fileConflicts() const { return m_state->conflicts; }
  [[nodiscard]] const SnapshotState& snapshotState() const { return m_snapshot; }
  class Update final : public EditorSignalScope<VolumeConfigurationEditor> {
   public:
    explicit Update(VolumeConfigurationEditor& editor);
    [[nodiscard]] bool publishDraft(bool statusChanged, bool filesChanged, const std::function<bool()>& guard);
    [[nodiscard]] bool publishSnapshot(const std::function<bool()>& continuePublishing = {});
    [[nodiscard]] bool publishAvailability(const std::function<bool()>& continuePublishing = {});

   private:
    std::shared_ptr<VolumeStatusEditor> m_status;
    std::shared_ptr<ExclusionEditor> m_files;
    std::shared_ptr<ExclusionEditor> m_registry;
    bool m_supported;
    bool m_publishStatus;
    EditorAvailability<VolumeStatusEditor, &VolumeStatusEditor::controlsEnabled, &VolumeStatusEditor::editingAllowed> m_statusAvailability;
    ExclusionEditor::Update::Availability m_fileAvailability;
    bool m_registryReadOnly;
    bool m_editingAllowed;
  };
  // Resume all participants before publishing any part of a shared update.
  [[nodiscard]] Update beginUpdate() { return Update(*this); }
  void setEditingAllowed(bool allowed);
  void applySnapshot(const core::UwfSnapshot& snapshot);
  void setBulkProtection(const VolumeBulkProtection& value, bool resetOverrides = false);
  struct PendingChanges {
    std::optional<bool> protection{};
    std::optional<core::VolumeBinding> binding{};
    std::vector<std::string> added{};
    std::vector<std::string> removed{};
    bool keepDriveLetterTarget = false;
  };
  void restoreChanges(const PendingChanges& changes);
  bool importProtect(bool value, const QString& target = {});
  app::ExclusionImportOutcome importAddFileExclusion(const QString& path);
  app::ExclusionImportOutcome importRemoveFileExclusion(const QString& path);

 signals:
  void stateChanged();
  void pendingChanged();

 private:
  void updateEditingAvailability();
  core::VolumeInfo m_volume;
  std::shared_ptr<app::VolumeConfigurationState> m_state;
  std::shared_ptr<VolumeStatusEditor> m_status;
  std::shared_ptr<ExclusionEditor> m_files;
  std::shared_ptr<ExclusionEditor> m_registry;
  SnapshotState m_snapshot;
  bool m_editingAllowed = true;
  bool m_ownsRegistry = false;
};

}  // namespace uwf::app
