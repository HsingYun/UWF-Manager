// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#include "presentation/viewmodels/diagnostics/SystemInformationViewModel.h"

#include <QPointer>
#include <optional>
#include <stdexcept>
#include <utility>

#include "application/diagnostics/DiagnosticReportService.h"

namespace uwf::presentation {
namespace {
QStringList summaryFor(const app::WindowsVersionInfo& version, const app::SystemHardwareInfo& info) {
  QStringList parts;
  QString windows = QString::fromStdString(version.productName).trimmed();
  parts << (windows.isEmpty() ? QStringLiteral("Windows") : windows);
  constexpr std::uint64_t kBytesPerGiB = 1ULL << 30;
  const auto gib = info.totalMemoryBytes / kBytesPerGiB + (info.totalMemoryBytes % kBytesPerGiB >= kBytesPerGiB / 2 ? 1 : 0);
  if (gib > 0) parts << QStringLiteral("%1G").arg(gib);
  QString gpu = QString::fromStdString(info.graphicsAdapter.name).simplified();
  for (const auto* prefix : {"NVIDIA GeForce ", "NVIDIA ", "AMD Radeon ", "AMD ", "Intel(R) ", "Intel "}) {
    const QString value = QString::fromLatin1(prefix);
    if (gpu.startsWith(value, Qt::CaseInsensitive)) {
      gpu.remove(0, value.size());
      break;
    }
  }
  gpu.remove(QStringLiteral("(TM)"), Qt::CaseInsensitive).remove(QStringLiteral("(R)"), Qt::CaseInsensitive);
  if (!gpu.isEmpty()) parts << gpu.simplified();
  return parts;
}

struct CollectedDiagnostics {
  app::DiagnosticReportData data;
  uint32_t totalRamMb = 0;
  std::optional<QStringList> summary;
};
}  // namespace

SystemInformationViewModel::SystemInformationViewModel(std::shared_ptr<const app::SystemInformationSource> source) : m_source(std::move(source)) {
  if (!m_source) throw std::invalid_argument("System information requires an owned source");
}

void SystemInformationViewModel::loadSummary() {
  m_summaryTask.start([source = m_source](const std::stop_token stop) { return summaryFor(source->windowsVersion(), source->hardware(stop)); },
                      [this](AsyncResult<QStringList> result) {
                        const auto* parts = std::get_if<QStringList>(&result);
                        m_summary = parts ? *parts : QStringList{QStringLiteral("Windows")};
                        emit summaryChanged(m_summary);
                      });
}

void SystemInformationViewModel::loadDiagnosticDocument(app::DiagnosticReportContext context) {
  m_reportTask.start(
      [source = m_source, context = std::move(context)](const std::stop_token stop) {
        auto data = app::DiagnosticReportService(*source).collect(context, stop);
        std::optional<QStringList> summary;
        if (data.system.windows && data.hardware) summary = summaryFor(*data.system.windows, *data.hardware);
        return CollectedDiagnostics{std::move(data), source->totalRamMb(), std::move(summary)};
      },
      [this](AsyncResult<CollectedDiagnostics> result) {
        if (const auto* collected = std::get_if<CollectedDiagnostics>(&result)) {
          QPointer self(this);
          if (collected->summary) {
            m_summaryTask.cancel();
            if (m_summary != *collected->summary) {
              m_summary = *collected->summary;
              emit summaryChanged(m_summary);
            }
          }
          if (self) emit diagnosticDocumentReady(DiagnosticReportViewModel(collected->data, collected->totalRamMb));
          return;
        }
        QString message;
        try {
          std::rethrow_exception(std::get<std::exception_ptr>(result));
        } catch (const std::exception& error) {
          message = QString::fromUtf8(error.what());
        } catch (...) {
          message = QStringLiteral("Unknown error");
        }
        emit diagnosticDocumentReady(DiagnosticReportViewModel(QStringLiteral("UWF Manager diagnostic report\n\n[Collection failure]\n%1").arg(message)));
      });
}

void SystemInformationViewModel::cancelDiagnosticDocument() { m_reportTask.cancel(); }

}  // namespace uwf::presentation
#include "moc_SystemInformationViewModel.cpp"
