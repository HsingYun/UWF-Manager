// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#include "presentation/viewmodels/diagnostics/DiagnosticReportFormatter.h"

#include <QStringList>

namespace uwf::presentation {
namespace {
QString yesNo(const bool value) { return value ? QStringLiteral("yes") : QStringLiteral("no"); }

void addSection(QStringList& lines, const QString& title) {
  if (!lines.isEmpty()) lines.append(QString{});
  lines.append(QStringLiteral("[%1]").arg(title));
}

void addValue(QStringList& lines, const QString& key, const QString& value) {
  lines.append(QStringLiteral("%1 = %2").arg(key, value.isEmpty() ? QStringLiteral("<empty>") : value));
}

void appendSession(QStringList& lines, const QString& name, const app::DiagnosticSessionSummary& session) {
  addValue(lines, name + QStringLiteral(".filter.enabled"), yesNo(session.filterEnabled));
  addValue(lines, name + QStringLiteral(".overlay.type"), session.overlayType);
  addValue(lines, name + QStringLiteral(".overlay.maximum_mb"), QString::number(session.maximumSizeMb));
  addValue(lines, name + QStringLiteral(".registry.persist_domain_secret_key"),
           session.persistDomainSecretKey ? yesNo(*session.persistDomainSecretKey) : QStringLiteral("unknown"));
  addValue(lines, name + QStringLiteral(".registry.persist_tscal"), session.persistTscal ? yesNo(*session.persistTscal) : QStringLiteral("unknown"));
  addValue(lines, name + QStringLiteral(".volume_inventory_complete"), yesNo(session.volumeInventoryComplete));
}

void appendUwfInformation(QStringList& lines, const app::UwfDiagnosticSummary& summary) {
  addSection(lines, QStringLiteral("Unified Write Filter"));
  addValue(lines, QStringLiteral("capability"), summary.capability);
  addValue(lines, QStringLiteral("snapshot.available"), yesNo(summary.snapshot.has_value()));
  if (!summary.refreshFailure.isEmpty()) addValue(lines, QStringLiteral("refresh.failure"), summary.refreshFailure);
  if (!summary.snapshot) return;
  const auto& snap = *summary.snapshot;
  addValue(lines, QStringLiteral("snapshot.uwf_available"), yesNo(snap.uwfAvailable));
  addValue(lines, QStringLiteral("snapshot.elevated"), yesNo(snap.elevated));
  if (!snap.unavailableReason.isEmpty()) addValue(lines, QStringLiteral("snapshot.unavailable_reason"), snap.unavailableReason);
  if (!snap.uwfAvailable) return;
  const auto& usage = snap.overlayUsage;
  const QString usageStatus = usage.status == app::DiagnosticOverlayUsageStatus::Sampled    ? QStringLiteral("sampled")
                              : usage.status == app::DiagnosticOverlayUsageStatus::Disabled ? QStringLiteral("disabled")
                                                                                            : QStringLiteral("unavailable");
  addValue(lines, QStringLiteral("runtime.overlay_usage_status"), usageStatus);
  if (usage.status == app::DiagnosticOverlayUsageStatus::Sampled) {
    addValue(lines, QStringLiteral("runtime.overlay_consumption_mb"), QString::number(usage.consumptionMb));
    addValue(lines, QStringLiteral("runtime.overlay_available_mb"), QString::number(usage.availableMb));
  }
  addValue(lines, QStringLiteral("runtime.overlay_warning_mb"), QString::number(usage.warningThresholdMb));
  addValue(lines, QStringLiteral("runtime.overlay_critical_mb"), QString::number(usage.criticalThresholdMb));
  addValue(lines, QStringLiteral("runtime.overlay_usage_stale"), yesNo(usage.stale));
  if (!usage.lastSuccessUtc.isEmpty()) addValue(lines, QStringLiteral("runtime.overlay_usage_last_success_utc"), usage.lastSuccessUtc);
  if (!usage.error.isEmpty()) addValue(lines, QStringLiteral("runtime.overlay_usage_error"), usage.error);
  if (!snap.protectedVolumes.isEmpty()) addValue(lines, QStringLiteral("current.protected_volumes"), snap.protectedVolumes.join(QStringLiteral(", ")));
  if (!snap.nextProtectedVolumes.isEmpty()) addValue(lines, QStringLiteral("next.protected_volumes"), snap.nextProtectedVolumes.join(QStringLiteral(", ")));
  appendSession(lines, QStringLiteral("current"), snap.current);
  appendSession(lines, QStringLiteral("next"), snap.next);
}

QString enhancedModeStateText(const app::EnhancedModeState state) {
  switch (state) {
    case app::EnhancedModeState::Disabled:
      return QStringLiteral("disabled");
    case app::EnhancedModeState::Enabled:
      return QStringLiteral("enabled");
    case app::EnhancedModeState::Stopped:
      return QStringLiteral("stopped");
    case app::EnhancedModeState::RepairRequired:
      return QStringLiteral("repair-required");
  }
  return QStringLiteral("unknown");
}

QString enhancedModeAgentStateText(const app::EnhancedModeAgentState state) {
  switch (state) {
    case app::EnhancedModeAgentState::Unobserved:
      return QStringLiteral("unobserved");
    case app::EnhancedModeAgentState::Connecting:
      return QStringLiteral("connecting");
    case app::EnhancedModeAgentState::Disconnected:
      return QStringLiteral("disconnected");
    case app::EnhancedModeAgentState::Connected:
      return QStringLiteral("connected");
  }
  return QStringLiteral("unknown");
}

void appendEnhancedModeInformation(QStringList& lines, const std::optional<app::EnhancedModeStatus>& summary) {
  addSection(lines, QStringLiteral("Enhanced mode"));
  if (!summary) {
    addValue(lines, QStringLiteral("status"), QStringLiteral("not available in this application instance"));
    return;
  }
  const auto& service = summary->service;
  addValue(lines, QStringLiteral("state"), service ? enhancedModeStateText(summary->state) : QStringLiteral("unknown"));
  const auto serviceFlag = [&](const bool value) { return service ? yesNo(value) : QStringLiteral("unknown"); };
  addValue(lines, QStringLiteral("service.exists"), serviceFlag(service && service->exists));
  addValue(lines, QStringLiteral("service.registry_present"), serviceFlag(service && service->registryPresent));
  addValue(lines, QStringLiteral("service.own_process"), serviceFlag(service && service->config.ownProcess));
  addValue(lines, QStringLiteral("service.automatic_start"), serviceFlag(service && service->config.automaticStart));
  addValue(lines, QStringLiteral("service.local_system"), serviceFlag(service && service->config.localSystemAccount));
  addValue(lines, QStringLiteral("service.running"), serviceFlag(service && service->runtime.running));
  addValue(lines, QStringLiteral("service.executable_matches"), serviceFlag(service && service->config.executableMatches));
  addValue(lines, QStringLiteral("service.preshutdown_timeout_configured"), serviceFlag(service && service->config.preshutdownTimeoutConfigured));
  addValue(lines, QStringLiteral("service.required_privileges_configured"), serviceFlag(service && service->config.requiredPrivilegesConfigured));
  addValue(lines, QStringLiteral("service.preshutdown_accepted"), serviceFlag(service && service->runtime.preshutdownAccepted));
  addValue(lines, QStringLiteral("service.contract_satisfied"), serviceFlag(summary->serviceContractSatisfied()));
  addValue(lines, QStringLiteral("agent.state"), enhancedModeAgentStateText(summary->agentState));
  if (!summary->statusReadError.isEmpty()) addValue(lines, QStringLiteral("status.read_error"), summary->statusReadError);
}

void appendHardwareInformation(QStringList& lines, const app::DiagnosticReportData& report) {
  addSection(lines, QStringLiteral("Hardware"));
  if (!report.hardware) {
    addValue(lines, QStringLiteral("hardware.error"), report.hardwareError);
    return;
  }
  const auto& hardware = *report.hardware;
  addValue(lines, QStringLiteral("cpu.model"), QString::fromStdString(hardware.cpuModel));
  addValue(lines, QStringLiteral("memory.total_bytes"), QString::number(hardware.totalMemoryBytes));
  if (hardware.visibleMemoryBytes != 0 && hardware.visibleMemoryBytes != hardware.totalMemoryBytes)
    addValue(lines, QStringLiteral("memory.visible_bytes"), QString::number(hardware.visibleMemoryBytes));
  addValue(lines, QStringLiteral("memory.slots.total"), hardware.totalMemorySlots ? QString::number(*hardware.totalMemorySlots) : QStringLiteral("unknown"));
  addValue(lines, QStringLiteral("memory.modules.count"), hardware.memoryModules ? QString::number(hardware.memoryModules->size()) : QStringLiteral("unknown"));
  if (hardware.memoryModules) {
    for (std::size_t index = 0; index < hardware.memoryModules->size(); ++index) {
      const auto& module = (*hardware.memoryModules)[index];
      const auto prefix = QStringLiteral("memory.module.%1.").arg(index);
      addValue(lines, prefix + QStringLiteral("capacity_bytes"), QString::number(module.capacityBytes));
      addValue(lines, prefix + QStringLiteral("configured_speed_mt_per_second"), QString::number(module.configuredSpeedMtPerSecond));
      addValue(lines, prefix + QStringLiteral("type_smbios"), QString::number(static_cast<std::uint32_t>(module.memoryType)));
      addValue(lines, prefix + QStringLiteral("type"), QString::fromLatin1(app::physicalMemoryTypeName(module.memoryType)));
    }
  }
  addValue(lines, QStringLiteral("gpu.name"), QString::fromStdString(hardware.graphicsAdapter.name));
  addValue(lines, QStringLiteral("gpu.dedicated_memory_bytes"), QString::number(hardware.graphicsAdapter.dedicatedVideoMemoryBytes));
}

}  // namespace
QString DiagnosticReportFormatter::format(const app::DiagnosticReportData& report) {
  const auto& context = report.context;
  QStringList lines;
  lines.append(QStringLiteral("UWF Manager diagnostic report"));
  addValue(lines, QStringLiteral("generated.local"), report.generatedLocal);
  addValue(lines, QStringLiteral("generated.utc"), report.generatedUtc);

  addSection(lines, QStringLiteral("Application"));
  addValue(lines, QStringLiteral("version"), report.version);
  addValue(lines, QStringLiteral("qt.runtime"), report.qtRuntime);
  addValue(lines, QStringLiteral("qt.build"), report.qtBuild);
  addValue(lines, QStringLiteral("build.configuration"), report.buildConfiguration);
  addValue(lines, QStringLiteral("executable"), context.executable);
  addValue(lines, QStringLiteral("process.id"), QString::number(report.system.processId));
  addValue(lines, QStringLiteral("process.architecture"), report.processArchitecture);
  addValue(lines, QStringLiteral("compatibility_mode"), yesNo(context.compatibilityMode));

  addSection(lines, QStringLiteral("Windows"));
  if (!report.systemError.isEmpty()) addValue(lines, QStringLiteral("system.error"), report.systemError);
  if (report.system.windows) {
    const auto& version = *report.system.windows;
    addValue(lines, QStringLiteral("windows.product"), QString::fromStdString(version.productName));
    addValue(lines, QStringLiteral("windows.edition_id"), QString::fromStdString(version.editionId));
    addValue(lines, QStringLiteral("windows.display_version"), QString::fromStdString(version.displayVersion));
    addValue(lines, QStringLiteral("windows.version"),
             QStringLiteral("%1.%2.%3.%4").arg(version.major).arg(version.minor).arg(version.build).arg(version.revision));
    addValue(lines, QStringLiteral("windows.ltsc"), yesNo(version.longTermServicing));
  } else {
    addValue(lines, QStringLiteral("windows.error"), report.system.windowsError);
  }
  addValue(lines, QStringLiteral("system.architecture"), report.system.architecture);
  addValue(lines, QStringLiteral("system.locale"), report.system.locale);
  addValue(lines, QStringLiteral("system.ui_languages"), report.system.uiLanguages.join(QStringLiteral(", ")));
  addValue(lines, QStringLiteral("system.time_zone"), report.system.timeZone);
  addValue(lines, QStringLiteral("system.uptime_ms"), QString::number(report.system.uptimeMs));
  addValue(lines, QStringLiteral("system.boot_time.local"), report.bootTimeLocal);

  appendHardwareInformation(lines, report);

  addSection(lines, QStringLiteral("Security and process token"));
  for (const app::DiagnosticField& field : report.system.token) addValue(lines, field.key, field.value);

  appendUwfInformation(lines, context.uwf);
  appendEnhancedModeInformation(lines, context.enhancedMode);

  addSection(lines, QStringLiteral("Recent application log"));
  const auto& logs = report.logs;
  addValue(lines, QStringLiteral("lines.count"), QString::number(logs.size()));
  lines.append(QStringLiteral("--- begin log ---"));
  for (const auto& line : logs) lines.append(QString::fromStdString(line));
  lines.append(QStringLiteral("--- end log ---"));
  return lines.join(QChar('\n'));
}

}  // namespace uwf::presentation
