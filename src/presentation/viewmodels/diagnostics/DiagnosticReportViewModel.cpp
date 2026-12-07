// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#include "presentation/viewmodels/diagnostics/DiagnosticReportViewModel.h"

#include <QDateTime>
#include <QLocale>
#include <utility>

#include "application/localization/OverlayTypeText.h"
#include "presentation/viewmodels/common/PresentationText.h"
#include "presentation/viewmodels/diagnostics/DiagnosticReportFormatter.h"
#include "presentation/viewmodels/overlay/OverlayUsagePresentation.h"

namespace uwf::presentation {
DiagnosticReportViewModel::DiagnosticReportViewModel(QString report) : m_report(std::move(report)) {}
DiagnosticReportViewModel::DiagnosticReportViewModel(const app::DiagnosticReportData& report, const quint32 totalRamMb)
    : m_report(DiagnosticReportFormatter::format(report)),
      m_partial(!report.system.windows || !report.system.windowsError.isEmpty() || !report.hardware || totalRamMb == 0) {
  const auto unknown = PresentationText::tr("Unavailable");
  const auto& uwf = report.context.uwf;
  const auto& snap = uwf.snapshot;
  const auto& enhanced = report.context.enhancedMode;
  const QString typeCode = snap ? snap->current.overlayType : QString{};
  const auto overlayType = typeCode.compare(QLatin1String("RAM"), Qt::CaseInsensitive) == 0    ? core::OverlayType::RAM
                           : typeCode.compare(QLatin1String("Disk"), Qt::CaseInsensitive) == 0 ? core::OverlayType::Disk
                                                                                               : core::OverlayType::Unknown;
  const auto enabled = [&](const bool value) { return value ? PresentationText::tr("Enabled") : PresentationText::tr("Disabled"); };
  const QLocale numbers;
  const auto capacity = totalRamMb >= 1024 ? numbers.toString(qRound(static_cast<double>(totalRamMb) / 1024.0)) + QStringLiteral(" GB")
                        : totalRamMb       ? numbers.toString(totalRamMb) + QStringLiteral(" MB")
                                           : unknown;
  const QString architecture = report.system.architecture.isEmpty() ? report.processArchitecture : report.system.architecture;
  const QString architectureText = architecture == QLatin1String("x64")   ? PresentationText::tr("64-bit")
                                   : architecture == QLatin1String("x86") ? PresentationText::tr("32-bit")
                                   : architecture.isEmpty()               ? unknown
                                                                          : architecture;
  m_sections.append({PresentationText::tr("System"),
                     QStringLiteral(":/icons/service.svg"),
                     {{PresentationText::tr("Operating system"), report.system.windows ? QString::fromStdString(report.system.windows->productName) : unknown},
                      {PresentationText::tr("Architecture"), architectureText},
                      {PresentationText::tr("System memory"), capacity}}});
  const QString uwfFeatureText = snap                                             ? (snap->uwfAvailable ? PresentationText::tr("Available") : unknown)
                                 : uwf.capability == QLatin1String("available")   ? PresentationText::tr("Available")
                                 : uwf.capability == QLatin1String("unavailable") ? unknown
                                                                                  : PresentationText::tr("Unknown");
  m_sections.append(
      {PresentationText::tr("Permissions and protection"),
       QStringLiteral(":/icons/enhanced.svg"),
       {{PresentationText::tr("Privileges"), snap ? snap->elevated ? PresentationText::tr("Administrator") : PresentationText::tr("Standard user") : unknown},
        {PresentationText::tr("UWF feature"), uwfFeatureText},
        {PresentationText::tr("Current filter"), snap && snap->uwfAvailable ? enabled(snap->current.filterEnabled) : unknown}}});
  QString usage = unknown;
  const bool usageSampled = snap && snap->uwfAvailable && snap->overlayUsage.status == app::DiagnosticOverlayUsageStatus::Sampled;
  if (snap && snap->uwfAvailable) {
    const auto& overlayUsage = snap->overlayUsage;
    if (overlayUsage.status == app::DiagnosticOverlayUsageStatus::Disabled) {
      usage = PresentationText::tr("Filter is disabled");
    } else if (usageSampled) {
      usage = formatOverlayUsageValue(overlayUsage.consumptionMb, static_cast<std::uint64_t>(overlayUsage.consumptionMb) + overlayUsage.availableMb);
      if (overlayUsage.stale) {
        usage.prepend(QStringLiteral("~ "));
        if (const auto sampled = QDateTime::fromString(overlayUsage.lastSuccessUtc, Qt::ISODateWithMs); sampled.isValid())
          usage += QStringLiteral(" · ") + formatOverlayUsageTimestamp(sampled);
      }
    }
  }
  QList<Field> overlayFields{
      {PresentationText::tr("Type"), snap && snap->uwfAvailable ? app::overlayTypeText(overlayType) : unknown},
      {usageSampled && snap->overlayUsage.stale ? PresentationText::tr("Last observed usage") : PresentationText::tr("Current usage"), usage},
      {PresentationText::tr("Protected volumes"),
       snap && snap->uwfAvailable ? snap->protectedVolumes.isEmpty() ? PresentationText::tr("None") : snap->protectedVolumes.join(QStringLiteral(" · "))
                                  : unknown}};
  if (snap && snap->uwfAvailable && !snap->overlayUsage.error.isEmpty())
    overlayFields.append({PresentationText::tr("Usage refresh error"), snap->overlayUsage.error});
  if (!uwf.refreshFailure.isEmpty()) overlayFields.append({PresentationText::tr("Last refresh error"), uwf.refreshFailure});
  m_sections.append({PresentationText::tr("Overlay"), QStringLiteral(":/icons/disk.svg"), std::move(overlayFields)});
  const auto agent = !enhanced                                                         ? unknown
                     : enhanced->agentState == app::EnhancedModeAgentState::Connected  ? PresentationText::tr("Connected and authenticated")
                     : enhanced->agentState == app::EnhancedModeAgentState::Connecting ? PresentationText::tr("Connecting…")
                     : enhanced->agentState == app::EnhancedModeAgentState::Unobserved ? PresentationText::tr("Unknown")
                                                                                       : PresentationText::tr("Not connected");
  const auto* service = enhanced && enhanced->service ? &*enhanced->service : nullptr;
  m_sections.append(
      {PresentationText::tr("Enhanced mode"),
       QStringLiteral(":/icons/file_staging.svg"),
       {{PresentationText::tr("Service status"), service ? service->runtime.running ? PresentationText::tr("Running")
                                                           : service->exists        ? PresentationText::tr("Stopped")
                                                                                    : PresentationText::tr("Not installed")
                                                         : unknown},
        {PresentationText::tr("Service account"), service && service->exists && service->config.localSystemAccount ? QStringLiteral("LocalSystem") : unknown},
        {PresentationText::tr("UI agent"), agent}}});
}
}  // namespace uwf::presentation
