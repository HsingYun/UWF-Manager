// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#include "application/diagnostics/DiagnosticReportService.h"

#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QSysInfo>
#include <QThread>
#include <algorithm>
#include <chrono>
#include <exception>
#include <limits>
#include <utility>

#include "domain/uwf/policies/VolumePolicy.h"
#include "foundation/logging/Log.h"
#include "uwf_version.h"

namespace uwf::app {
namespace {
QString overlayTypeCode(const core::OverlayType type) {
  switch (type) {
    case core::OverlayType::RAM:
      return QStringLiteral("RAM");
    case core::OverlayType::Disk:
      return QStringLiteral("disk");
    case core::OverlayType::Unknown:
      return QStringLiteral("unknown");
  }
  return QStringLiteral("unknown");
}

DiagnosticSessionSummary captureSession(const core::SessionSnapshot& session) {
  return {
      .filterEnabled = session.filter.enabled,
      .overlayType = overlayTypeCode(session.overlay.type),
      .maximumSizeMb = session.overlay.maximumSizeMb,
      .persistDomainSecretKey = session.persistDomainSecretKey,
      .persistTscal = session.persistTSCAL,
      .volumeInventoryComplete = session.volumeInventoryComplete,
  };
}

QStringList collectProtectedVolumes(const core::SessionSnapshot& session) {
  QStringList volumes;
  for (const auto& volume : session.volumes) {
    if (!volume.isProtected) continue;
    const auto address = core::volumeMountDriveLetter(volume);
    volumes.append(QString::fromStdString(address.empty() ? volume.volumeName : address));
  }
  volumes.removeDuplicates();
  return volumes;
}

}  // namespace
DiagnosticReportService::DiagnosticReportService(const SystemInformationSource& source, LogReader logReader)
    : m_source(source),
      m_logReader(logReader ? std::move(logReader)
                            : LogReader{[](const std::size_t maxLines, const std::size_t maxLineBytes) { return recentLogLines(maxLines, maxLineBytes); }}) {}

DiagnosticReportContext DiagnosticReportService::capture(const DiagnosticCaptureInput& input) {
  DiagnosticReportContext context;
  context.compatibilityMode = input.compatibilityMode;
  // Capture executable path on the UI/application thread: QCoreApplication::applicationFilePath()
  // is not synchronized for concurrent worker-thread access.
  if (QCoreApplication::instance()) context.executable = QDir::toNativeSeparators(QCoreApplication::applicationFilePath());
  context.uwf.capability = !input.capability                                    ? QStringLiteral("unknown")
                           : *input.capability == app::UwfCapability::Available ? QStringLiteral("available")
                                                                                : QStringLiteral("unavailable");
  if (input.refreshFailure) context.uwf.refreshFailure = *input.refreshFailure;
  if (const auto* snapshot = input.snapshot) {
    auto& summary = context.uwf.snapshot.emplace();
    summary.uwfAvailable = snapshot->uwfAvailable;
    summary.elevated = snapshot->elevated;
    summary.unavailableReason = QString::fromStdString(snapshot->unavailableReason);
    auto& usage = summary.overlayUsage;
    usage.consumptionMb = snapshot->runtime.currentConsumptionMb;
    usage.availableMb = snapshot->runtime.availableSpaceMb;
    usage.warningThresholdMb = snapshot->current.overlay.warningThresholdMb;
    usage.criticalThresholdMb = snapshot->current.overlay.criticalThresholdMb;
    usage.status = snapshot->uwfAvailable && snapshot->current.filter.enabled ? DiagnosticOverlayUsageStatus::Sampled
                   : snapshot->uwfAvailable                                   ? DiagnosticOverlayUsageStatus::Disabled
                                                                              : DiagnosticOverlayUsageStatus::Unavailable;
    if (snapshot->uwfAvailable && input.liveUsage) {
      const auto* liveUsage = input.liveUsage;
      const auto& observation = overlayUsageObservation(*liveUsage);
      usage.stale = observation.stale();
      if (observation.lastSuccess) {
        const auto milliseconds = std::chrono::duration_cast<std::chrono::milliseconds>(observation.lastSuccess->time_since_epoch()).count();
        usage.lastSuccessUtc = QDateTime::fromMSecsSinceEpoch(milliseconds).toUTC().toString(Qt::ISODateWithMs);
      }
      if (observation.error) usage.error = QString::fromStdString(*observation.error);
      if (const auto* live = std::get_if<OverlayUsageEnabled>(liveUsage)) {
        usage.status = DiagnosticOverlayUsageStatus::Sampled;
        usage.consumptionMb = live->runtime.currentConsumptionMb;
        usage.availableMb = live->runtime.availableSpaceMb;
      } else if (std::holds_alternative<OverlayUsageDisabled>(*liveUsage)) {
        usage.status = DiagnosticOverlayUsageStatus::Disabled;
        usage.consumptionMb = 0;
        usage.availableMb = 0;
      } else {
        usage.status = DiagnosticOverlayUsageStatus::Unavailable;
        usage.consumptionMb = 0;
        usage.availableMb = 0;
      }
    }
    summary.current = captureSession(snapshot->current);
    summary.next = captureSession(snapshot->next);
    summary.protectedVolumes = collectProtectedVolumes(snapshot->current);
    summary.nextProtectedVolumes = collectProtectedVolumes(snapshot->next);
  }
  if (input.enhancedMode) context.enhancedMode = *input.enhancedMode;
  return context;
}

DiagnosticReportData DiagnosticReportService::collect(const DiagnosticReportContext& context, const std::stop_token stop) const {
  DiagnosticReportData report;
  report.context = context;
  report.generatedLocal = QDateTime::currentDateTime().toString(Qt::ISODateWithMs);
  report.generatedUtc = QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs);
  report.version = QString::fromLatin1(UWF_VER_STRING);
  report.qtRuntime = QString::fromLatin1(qVersion());
  report.qtBuild = QString::fromLatin1(QT_VERSION_STR);
#if defined(NDEBUG)
  report.buildConfiguration = QStringLiteral("release");
#else
  report.buildConfiguration = QStringLiteral("debug");
#endif
  if (report.context.executable.isEmpty() && QCoreApplication::instance() && QThread::currentThread() == QCoreApplication::instance()->thread())
    report.context.executable = QDir::toNativeSeparators(QCoreApplication::applicationFilePath());
  report.processArchitecture = QSysInfo::buildCpuArchitecture();
  try {
    report.system = m_source.diagnostics();
  } catch (const std::exception& error) {
    report.systemError = QString::fromUtf8(error.what());
    UWF_LOG_W("diagnostics") << "system diagnostics unavailable: error=" << error.what();
  } catch (...) {
    report.systemError = QStringLiteral("Unexpected error while reading system diagnostics");
    UWF_LOG_W("diagnostics") << "system diagnostics unavailable: error=unknown";
  }
  try {
    report.hardware = m_source.hardware(stop);
  } catch (const std::exception& error) {
    report.hardwareError = QString::fromUtf8(error.what());
  } catch (...) {
    report.hardwareError = QStringLiteral("Unexpected error while reading hardware information");
  }
  if (report.systemError.isEmpty() && report.system.uptimeMs > 0) {
    const quint64 boundedUptime = std::min(report.system.uptimeMs, static_cast<quint64>(std::numeric_limits<qint64>::max()));
    report.bootTimeLocal = QDateTime::currentDateTime().addMSecs(-static_cast<qint64>(boundedUptime)).toString(Qt::ISODateWithMs);
  }
  constexpr std::size_t kDiagnosticLogLines = 64;
  constexpr std::size_t kDiagnosticLogLineBytes = 1024;
  report.logs = m_logReader(kDiagnosticLogLines, kDiagnosticLogLineBytes);
  return report;
}
}  // namespace uwf::app
