// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#pragma once

#include <QAbstractTableModel>
#include <optional>
#include <string>
#include <vector>

#include "application/commit/contracts/CommitPlan.h"
#include "application/files/contracts/TextFileIo.h"
#include "application/overlay/files/OverlayFileCatalog.h"
#include "application/overlay/files/OverlayFilesFailure.h"
#include "application/overlay/files/OverlayFilesQueryManager.h"
#include "application/paths/PathPolicy.h"
#include "presentation/viewmodels/common/AsyncTask.h"
#include "presentation/viewmodels/common/ContentLoadState.h"
#include "presentation/viewmodels/common/LoadingGate.h"
#include "presentation/viewmodels/common/ModelPublishGate.h"

namespace uwf::presentation {
class OverlayFilesViewModel final : public QAbstractTableModel {
  Q_OBJECT
 public:
  [[nodiscard]] int rowCount(const QModelIndex& parent = {}) const override;
  [[nodiscard]] int columnCount(const QModelIndex& parent = {}) const override;
  [[nodiscard]] QVariant headerData(int section, Qt::Orientation orientation, int role = Qt::DisplayRole) const override;
  [[nodiscard]] QVariant data(const QModelIndex& index, int role = Qt::DisplayRole) const override;
  OverlayFilesViewModel(const QString& driveLetter, const QString& volumeGuid, std::shared_ptr<app::OverlayFilesQueryManager> queries,
                        app::TextFileWriter textFileWriter = {});
  ~OverlayFilesViewModel() override;
  [[nodiscard]] const QString& driveLetter() const { return m_driveLetter; }
  [[nodiscard]] qulonglong totalBytes() const { return m_catalog.totalBytes; }
  [[nodiscard]] bool loaded() const { return m_loaded; }
  [[nodiscard]] bool loading() const { return m_loading.isActive(); }
  [[nodiscard]] ContentLoadState loadState() const { return m_state; }
  [[nodiscard]] QString errorText() const;
  [[nodiscard]] QString errorHint() const;
  [[nodiscard]] QString errorDetail() const;
  [[nodiscard]] bool reloadAllowed() const { return !m_failure || m_failure->kind != app::OverlayFilesFailure::Kind::CompletionUnknown; }
  [[nodiscard]] bool canExport() const {
    return !m_export.isRunning() && m_state == ContentLoadState::Ready && !m_catalog.entries.isEmpty() && m_textFileWriter;
  }
  struct CommitDecision {
    bool allowed = false;
    bool diagnosticOnly = false;
    QString targetPath{};
    std::optional<app::FileCommitTarget> fileTarget{};
    QString restriction{};
  };
  void exportFile(const QString& path);
  void setCommitAvailability(bool allowed, QString reason = {});
  void setFileExclusions(std::vector<std::string> exclusions);
  [[nodiscard]] CommitDecision commitDecision(const QString& path) const;
  [[nodiscard]] bool canCommit(const QString& path) const;
  [[nodiscard]] QString commitRestriction(const QString& path) const;
  void requestCommit(const QString& path);
  void startLoading();
  void cancelLoading();
  void retranslate();
 signals:
  void loadingStarted();
  void loadingStopped();
  void loadFailed(const QString& summary);
  void entriesLoaded();
  void exportStarted();
  void exportFinished(const QString& path, qsizetype count, const QString& error);
  void commitAvailabilityChanged();
  void commitFileRequested(const QString& absolutePath, const std::optional<uwf::app::FileCommitTarget>& fileTarget = {});

 private:
  using LoadResult = AsyncResult<app::OverlayFileCatalog>;
  enum class FailureStage { Query, Subscribe, Catalog };
  [[nodiscard]] std::optional<app::paths::VolumeFilePath> commitTarget(const QString& path) const;
  void onQueryFinished(LoadingGate::Ticket generation, app::OverlayFilesQueryManager::Result result);
  void onLoadFinished(LoadingGate::Ticket generation, LoadResult result, FailureStage failureStage = FailureStage::Catalog);
  void publishLoad(LoadingGate::Ticket generation, LoadResult result, FailureStage failureStage);
  struct PendingLoad {
    LoadingGate::Ticket generation;
    LoadResult result;
    FailureStage failureStage = FailureStage::Catalog;
  };
  LatestPublishGate<PendingLoad> m_publishGate;
  QString m_driveLetter;
  QString m_volumeGuid;
  std::shared_ptr<app::OverlayFilesQueryManager> m_queries;
  app::OverlayFilesQueryManager::Subscription m_subscription;
  app::TextFileWriter m_textFileWriter;
  app::OverlayFileCatalog m_catalog;
  bool m_commitsAllowed = false;
  QString m_commitRestriction;
  std::vector<std::string> m_fileExclusions;
  bool m_loaded = false;
  ContentLoadState m_state = ContentLoadState::Idle;
  std::optional<app::OverlayFilesFailure> m_failure;
  LoadingGate m_loading{this};
  AsyncTask m_worker{this};
  AsyncTask m_export{this};
};
}  // namespace uwf::presentation
