// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#pragma once

#include <QStringList>
#include <optional>
#include <string>
#include <vector>

#include "application/diagnostics/contracts/SystemInformation.h"
#include "application/enhanced/contracts/EnhancedModeStatus.h"

namespace uwf::app {
struct DiagnosticSessionSummary {
  bool filterEnabled = false;
  QString overlayType;
  std::uint32_t maximumSizeMb = 0;
  std::optional<bool> persistDomainSecretKey{};
  std::optional<bool> persistTscal{};
  bool volumeInventoryComplete = true;
};

enum class DiagnosticOverlayUsageStatus { Sampled, Disabled, Unavailable };

struct DiagnosticOverlayUsage {
  DiagnosticOverlayUsageStatus status = DiagnosticOverlayUsageStatus::Sampled;
  std::uint32_t consumptionMb = 0;
  std::uint32_t availableMb = 0;
  std::uint32_t warningThresholdMb = 0;
  std::uint32_t criticalThresholdMb = 0;
  bool stale = false;
  QString lastSuccessUtc;
  QString error;
};

struct DiagnosticUwfSnapshotSummary {
  bool uwfAvailable = false;
  bool elevated = false;
  QString unavailableReason;
  DiagnosticOverlayUsage overlayUsage{};
  QStringList protectedVolumes;
  QStringList nextProtectedVolumes;
  DiagnosticSessionSummary current{};
  DiagnosticSessionSummary next{};
};

struct UwfDiagnosticSummary {
  QString capability = QStringLiteral("unknown");
  QString refreshFailure;
  std::optional<DiagnosticUwfSnapshotSummary> snapshot{};
};

// Capture only report scalars, without copying complete volume, exclusion, or overlay-file inventories.
struct DiagnosticReportContext {
  bool compatibilityMode = false;
  QString executable;
  UwfDiagnosticSummary uwf;
  std::optional<EnhancedModeStatus> enhancedMode;
};

struct DiagnosticField {
  QString key;
  QString value;
};
struct SystemDiagnosticFacts {
  std::optional<WindowsVersionInfo> windows;
  QString windowsError;
  QString architecture;
  QString locale;
  QStringList uiLanguages;
  QString timeZone;
  quint64 uptimeMs = 0;
  quint32 processId = 0;
  std::vector<DiagnosticField> token;
};
struct DiagnosticReportData {
  DiagnosticReportContext context;
  SystemDiagnosticFacts system;
  QString systemError;
  std::optional<SystemHardwareInfo> hardware;
  QString hardwareError;
  QString generatedLocal;
  QString generatedUtc;
  QString bootTimeLocal;
  QString version;
  QString qtRuntime;
  QString qtBuild;
  QString buildConfiguration;
  QString processArchitecture;
  std::vector<std::string> logs;
};
}  // namespace uwf::app
