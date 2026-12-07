// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#pragma once

#include <QStringList>
#include <memory>

#include "application/diagnostics/contracts/SystemInformationSource.h"
#include "presentation/viewmodels/common/AsyncTask.h"
#include "presentation/viewmodels/diagnostics/DiagnosticReportViewModel.h"

namespace uwf::presentation {
class SystemInformationViewModel final : public QObject {
  Q_OBJECT
 public:
  explicit SystemInformationViewModel(std::shared_ptr<const app::SystemInformationSource> source);
  [[nodiscard]] uint32_t totalRamMb() const { return m_source->totalRamMb(); }
  [[nodiscard]] QString systemDriveLetter() const { return m_source->systemDriveLetter(); }
  [[nodiscard]] const QStringList& summaryParts() const { return m_summary; }
  void loadSummary();
  void loadDiagnosticDocument(app::DiagnosticReportContext context);
  void cancelDiagnosticDocument();

 signals:
  void summaryChanged(const QStringList& parts);
  void diagnosticDocumentReady(const uwf::presentation::DiagnosticReportViewModel& document);

 private:
  std::shared_ptr<const app::SystemInformationSource> m_source;
  QStringList m_summary;
  AsyncTask m_summaryTask{this};
  AsyncTask m_reportTask{this};
};
}  // namespace uwf::presentation
