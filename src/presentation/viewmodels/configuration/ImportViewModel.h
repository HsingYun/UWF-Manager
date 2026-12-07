// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#pragma once

#include <QAbstractTableModel>
#include <QString>
#include <functional>

#include "application/configuration/commands/UwfmgrCommand.h"
#include "application/configuration/importing/ImportReport.h"
#include "application/configuration/importing/RecommendedExclusions.h"
#include "application/files/contracts/TextFileIo.h"
#include "presentation/viewmodels/common/AsyncTask.h"
#include "presentation/viewmodels/common/ModelPublishGate.h"

namespace uwf::presentation {

class ImportViewModel final : public QAbstractTableModel {
  Q_OBJECT
 public:
  using RecommendedSection = app::RecommendedExclusionSection;
  using enum app::RecommendedExclusionSection;
  explicit ImportViewModel(app::TextFileReader reader = {}, QString systemDrive = QStringLiteral("C:"))
      : m_textFileReader(std::move(reader)), m_recommendations(app::recommendedExclusions(systemDrive.toStdString())) {}
  [[nodiscard]] int rowCount(const QModelIndex& parent = {}) const override;
  [[nodiscard]] QVariant data(const QModelIndex& index, int role = Qt::DisplayRole) const override;
  [[nodiscard]] int columnCount(const QModelIndex& parent = {}) const override;
  [[nodiscard]] QVariant headerData(int section, Qt::Orientation orientation, int role = Qt::DisplayRole) const override;
  using ImportSource = std::function<app::ImportOperation()>;
  using Totals = app::ImportTotals;
  struct RecommendedGroup {
    RecommendedSection section;
    QString title;
  };
  void setImportSource(ImportSource source) { m_importSource = std::move(source); }
  void setPreparing(bool preparing);
  void setReviewAllowed(bool allowed);
  [[nodiscard]] bool preparing() const { return m_preparing; }
  [[nodiscard]] bool busy() const { return m_task.isRunning(); }
  [[nodiscard]] bool canImport(const bool hasInput) const { return !busy() && !m_preparing && hasInput; }
  [[nodiscard]] bool canReview() const { return !busy() && !m_preparing && m_totals.success > 0 && m_reviewAllowed; }
  [[nodiscard]] const Totals& totals() const { return m_totals; }
  [[nodiscard]] const QList<QList<app::ImportResult>>& batches() const { return m_batches; }
  void importText(QString text);
  void appendReport(const QList<app::ImportResult>& rows);
  Qt::ItemFlags flags(const QModelIndex& index) const override;
  void loadFiles(const QStringList& paths);
  [[nodiscard]] bool canLoadFiles() const { return !busy() && static_cast<bool>(m_textFileReader); }
  [[nodiscard]] QList<RecommendedGroup> recommendedGroups() const;
  [[nodiscard]] QString defaultRulesText(int sections) const;
  [[nodiscard]] QString defaultRulesText(const RecommendedSection section) const { return defaultRulesText(static_cast<int>(section)); }

 signals:
  void availabilityChanged();
  void warningRaised(const QString& title, const QString& body);
  void textBlockReady(const QString& block);
  void reportAppended(const QList<uwf::app::ImportResult>& rows);

 private:
  struct Row {
    int batch;
    int entry;
  };
  struct PendingReport {
    app::ImportReport report;
    bool notifyAvailability = false;
  };
  [[nodiscard]] Row locate(int row) const;
  void publishReport(app::ImportReport report, bool alwaysNotifyAvailability);
  QList<int> m_batchEnds;
  ImportSource m_importSource;
  app::TextFileReader m_textFileReader;
  std::vector<app::RecommendedExclusionGroup> m_recommendations;
  Totals m_totals;
  QList<QList<app::ImportResult>> m_batches;
  QueuedPublishGate<PendingReport> m_reportGate;
  bool m_preparing = false;
  bool m_reviewAllowed = true;
  AsyncTask m_task;
};

}  // namespace uwf::presentation
