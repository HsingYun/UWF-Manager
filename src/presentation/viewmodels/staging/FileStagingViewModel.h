// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#pragma once

#include <QAbstractListModel>
#include <map>
#include <memory>
#include <optional>
#include <string>

#include "application/staging/contracts/AutomaticCommitDisposition.h"
#include "application/staging/contracts/FileStagingEditing.h"
#include "application/uwf/contracts/RuntimeWriteRestriction.h"
#include "presentation/models/ItemRoles.h"
#include "presentation/viewmodels/common/AsyncTask.h"
#include "presentation/viewmodels/common/AutomaticCommitText.h"
#include "presentation/viewmodels/common/FileCommitDecision.h"
#include "presentation/viewmodels/common/ModelPublishGate.h"

namespace uwf::presentation {

class FileStagingViewModel final : public QAbstractListModel {
  Q_OBJECT
 public:
  struct AutomaticCommitVolumes {
    // Keys are normalized volume GUIDs from the shared execution state.
    std::map<std::string, app::AutomaticCommitDisposition> dispositions;
    app::AutomaticCommitDisposition unregistered = app::AutomaticCommitDisposition::Unavailable;
    bool operator==(const AutomaticCommitVolumes&) const = default;
  };
  using VolumeCommitState = VolumeFileCommitState;
  struct CommitAvailability {
    VolumeCommitState page{};
    // Keys are normalized volume GUIDs from the shared execution state.
    std::optional<std::map<std::string, VolumeCommitState>> volumes{};
    QString globalRestriction{};
    QString unknownVolumeRestriction{};
    QString unresolvedTargetRestriction{};
    bool operator==(const CommitAvailability&) const = default;
  };
  struct CommitDecision {
    bool visible = false;
    bool allowed = false;
    bool directory = false;
    QString targetPath{};
    std::optional<app::FileCommitTarget> fileTarget{};
    QString restriction{};
    bool operator==(const CommitDecision&) const = default;
  };
  struct Availability {
    bool readOnly = false;
    bool enhancedModeAvailable = false;
    app::RuntimeWriteRestriction editingRestriction = app::RuntimeWriteRestriction::None;
    app::AutomaticCommitSummary automaticCommit{app::AutomaticCommitDisposition::Unavailable};
    std::optional<AutomaticCommitVolumes> automaticCommitVolumes{};
    bool additionsAllowed = true;
    CommitAvailability commit{};
    bool operator==(const Availability&) const = default;
  };
  struct ControlsPresentation {
    bool available = false;
    bool canAdd = false;
    bool canRemove = false;
    bool restore = false;
    QString summary;
    QString addToolTip;
    QString addFileToolTip;
    QString addDirectoryToolTip;
    QString removeLabel;
    QString removeToolTip;
  };
  [[nodiscard]] int rowCount(const QModelIndex& parent = {}) const override;
  [[nodiscard]] QVariant data(const QModelIndex& index, int role = Qt::DisplayRole) const override;
  explicit FileStagingViewModel(std::shared_ptr<app::FileStagingEditing> editing);
  ~FileStagingViewModel() override;
  [[nodiscard]] const QString& driveLetter() const { return m_editing->driveLetter(); }
  [[nodiscard]] const QList<app::FileStagingEntry>& entries() const { return m_entries; }
  [[nodiscard]] bool storageAvailable() const { return m_editing->storageAvailable(); }
  [[nodiscard]] const QString& storageError() const { return m_editing->storageError(); }
  [[nodiscard]] const Availability& availability() const { return m_availability; }
  [[nodiscard]] bool readOnly() const { return m_availability.readOnly; }
  [[nodiscard]] bool enhancedModeAvailable() const { return m_availability.enhancedModeAvailable; }
  [[nodiscard]] bool busy() const { return m_editing->busy(); }
  [[nodiscard]] bool writable() const { return !busy() && storageAvailable() && !readOnly() && editingRestriction() == app::RuntimeWriteRestriction::None; }
  [[nodiscard]] bool canAddEntries() const { return writable() && m_availability.additionsAllowed; }
  [[nodiscard]] app::RuntimeWriteRestriction editingRestriction() const { return m_availability.editingRestriction; }
  [[nodiscard]] QString editingRestrictionText() const;
  [[nodiscard]] AutomaticCommitPresentation automaticCommitPresentation() const;
  void load();
  void retranslate();
  [[nodiscard]] QString summaryText() const;
  [[nodiscard]] ControlsPresentation controlsPresentation(bool hasSelection, bool removedSelection) const;
  [[nodiscard]] CommitDecision commitDecision(const QModelIndex& index) const;
  [[nodiscard]] bool canCommit(const QModelIndex& index) const;
  [[nodiscard]] QString commitRestriction(const QModelIndex& index) const;
  void requestCommit(const QModelIndex& index);
  void setAvailability(Availability availability);
  void addEntries(const QList<app::FileStagingEntry>& entries);
  void removePaths(const QStringList& paths);
  void restorePaths(const QStringList& paths);

 signals:
  void entriesChanged();
  void storageUnavailable();
  void storageAvailabilityChanged();
  void modificationAvailabilityChanged();
  void enhancedModeAvailabilityChanged();
  void automaticCommitStateChanged();
  void commitAvailabilityChanged();
  void commitFileRequested(const QString& absolutePath, const std::optional<uwf::app::FileCommitTarget>& fileTarget = {},
                           const std::optional<uwf::app::CommitTargetKind>& expectedKind = {});
  void warningRaised(const QString& title, const QString& body);

 private:
  struct Row {
    app::FileStagingEntry entry;
    ItemStatus status;
  };
  void reportRejection(const app::FileStagingRejection& rejection);
  void rebuildEntries();
  void runPreparation(const std::function<app::FileStagingPreparation()>& create);
  [[nodiscard]] const Row* rowForIndex(const QModelIndex& index) const;
  [[nodiscard]] app::AutomaticCommitDisposition automaticCommitDisposition(const app::FileStagingEntry& entry) const;
  [[nodiscard]] app::AutomaticCommitSummary automaticCommitSummary() const;
  [[nodiscard]] AutomaticCommitPresentation automaticCommitPresentation(const app::FileStagingEntry& entry) const;

  std::shared_ptr<app::FileStagingEditing> m_editing;
  QList<app::FileStagingEntry> m_entries;
  QList<Row> m_rows;
  CoalescedRebuildGate m_rebuildGate;
  Availability m_availability;
  AsyncTask m_preparation;
  std::function<void()> m_cancelPreparation;
};

}  // namespace uwf::presentation
