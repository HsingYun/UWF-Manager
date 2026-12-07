// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#include "presentation/viewmodels/configuration/VolumeConfigurationViewModel.h"

#include <QPointer>
#include <QStringList>
#include <utility>

#include "application/localization/ConfigurationModeText.h"
#include "domain/uwf/policies/CommitPolicy.h"
#include "presentation/viewmodels/common/ByteFormat.h"
#include "presentation/viewmodels/common/PresentationText.h"

namespace uwf::presentation {
QString volumeSupportText(core::VolumeSupport s, const std::string& fileSystem) {
  switch (s) {
    case core::VolumeSupport::Supported:
      return {};
    case core::VolumeSupport::NotFixedLocalDisk:
      return PresentationText::tr("Unsupported drive type (only fixed local disks are supported).");
    case core::VolumeSupport::ExceedsMaxSize:
      return PresentationText::tr("Volume capacity exceeds the UWF limit of 16 TiB for a single protected volume.");
    case core::VolumeSupport::FileSystemLimited:
      // File-system capabilities do not establish physical registration
      // eligibility; volumeRegistrationText owns that independent decision.
      if (fileSystem.empty())
        return PresentationText::tr("The file system could not be identified. File exclusions and per-file commits are temporarily unavailable.");
      return PresentationText::tr("%1 file system: file exclusions and per-file commit are not supported.").arg(QString::fromStdString(fileSystem));
  }
  return {};
}

QString volumeRegistrationText(const core::VolumeInfo& volume) {
  if (!core::supportsVolumeProtection(volume.support)) return volumeSupportText(volume.support, volume.fileSystem);
  if (core::canRegisterVolume(volume)) return {};
  switch (core::physicalVolumeAdmission(volume.physical)) {
    case core::PhysicalVolumeAdmission::NotFixedMedia:
      return PresentationText::tr("Unsupported drive type (only fixed local disks are supported).");
    case core::PhysicalVolumeAdmission::UnsupportedBus:
      return PresentationText::tr("This volume cannot be registered with UWF because its storage bus is not supported.");
    case core::PhysicalVolumeAdmission::Unknown:
    case core::PhysicalVolumeAdmission::Eligible:
      return PresentationText::tr("Physical volume support could not be confirmed. Refresh before enabling protection.");
  }
  return {};
}

QString volumeCurrentProtectionText(const app::VolumeStatusEditor& status) {
  const auto current = status.currentProtection();
  return current ? (*current ? PresentationText::tr("Protected") : PresentationText::tr("Unprotected")) : QStringLiteral("—");
}

QString VolumeConfigurationViewModel::capacityText() const {
  const auto& item = volume();
  QStringList parts;
  if (!item.fileSystem.empty()) parts << QString::fromStdString(item.fileSystem);
  if (!item.driveLetter.empty() || item.freeBytes || item.totalBytes) {
    const auto sizeText = [](const std::optional<uint64_t> bytes) { return bytes ? formatBytes(*bytes, ByteDisplay::VolumeCapacity) : QStringLiteral("—"); };
    parts << PresentationText::tr("%1 free / %2").arg(sizeText(item.freeBytes), sizeText(item.totalBytes));
  }
  return parts.join(QStringLiteral(" · "));
}

VolumeConfigurationViewModel::HeaderPresentation VolumeConfigurationViewModel::headerPresentation() const {
  HeaderPresentation view;
  const auto& item = volume();
  view.heading = item.driveLetter.empty() ? PresentationText::tr("Partition") : QString::fromStdString(item.driveLetter);
  view.headingToolTip = QString::fromStdString(item.volumeName);
  view.label = QString::fromStdString(item.label);
  QStringList metadata;
  if (const auto capacity = capacityText(); !capacity.isEmpty()) metadata << capacity;
  if (!item.volumeName.empty()) metadata << volumeIdentity();
  view.metadata = metadata.join(QStringLiteral(" · "));
  if (!item.driveLetter.empty()) {
    if (!supportsProtection()) {
      view.supportBanner = HeaderPresentation::SupportBanner::Unsupported;
      view.supportText = volumeSupportText(item.support, item.fileSystem);
    } else if (!supportsFileOperations()) {
      view.supportBanner = HeaderPresentation::SupportBanner::Notice;
      view.supportText = volumeSupportText(item.support, item.fileSystem);
    }
  }
  return view;
}

bool VolumeConfigurationViewModel::currentReadOnlyMediaActive() const {
  const auto& state = snapshotState();
  return state.available && state.mode.filterEnabled == true && state.currentProtected() && core::effectiveReadOnlyMedia(state.mode.runtime) == true;
}

bool VolumeConfigurationViewModel::currentHormActive() const { return snapshotState().available && snapshotState().mode.runtime.hormEnabled == true; }

QString VolumeConfigurationViewModel::runtimeNotice() const {
  if (currentHormActive())
    return PresentationText::tr("HORM is active. UWF settings and individual commits are unavailable. Disable HORM and restart before changing them.");
  const auto restriction = core::configurationWriteRestriction(snapshotState().mode);
  if (restriction == core::ConfigurationWriteRestriction::RomVolatile) return app::configurationModeRestrictionText(restriction);
  if (currentReadOnlyMediaActive())
    return PresentationText::tr(
        "Exclusions do not bypass protection during this startup. Individual commits and automatic file staging commits are unavailable. Full volume "
        "commit affects all protected volumes; review its description before continuing.");
  if (restriction != core::ConfigurationWriteRestriction::None) return app::configurationModeRestrictionText(restriction);
  if (!status()->draft().hasConfiguration && core::supportsVolumeProtection(volume().support)) return volumeRegistrationText(volume());
  return {};
}

OverlayMaintenanceViewModel::RuntimeNotice VolumeConfigurationViewModel::runtimePresentation() const {
  using Tone = OverlayMaintenanceViewModel::NoticeTone;
  if (m_maintenance)
    if (const auto notice = m_maintenance->runtimeNotice()) return *notice;
  OverlayMaintenanceViewModel::RuntimeNotice notice;
  notice.text = runtimeNotice();
  if (currentHormActive())
    notice.heading = QStringLiteral("HORM · ") + PresentationText::tr("Enabled");
  else if (!notice.text.isEmpty()) {
    if (currentReadOnlyMediaActive())
      notice.heading = PresentationText::tr("Read-Only Media mode is active");
    else
      notice.tone = Tone::Warning;
  }
  return notice;
}

void VolumeConfigurationViewModel::updateRuntimePresentation() {
  const auto generation = ++m_presentationGeneration;
  const auto files = m_files;
  const auto registry = m_registry;
  const bool exclusionsEffective = !currentReadOnlyMediaActive() && !currentHormActive();
  const auto commits = commitAvailability();
  const QPointer self(this);
  const auto current = [&] { return self && m_presentationGeneration == generation; };
  const auto& state = snapshotState();
  files->setCurrentSessionExclusionsEffective(exclusionsEffective && state.mode.filterEnabled == true && state.currentProtected());
  if (!current()) return;
  if (registry) registry->setCurrentSessionExclusionsEffective(exclusionsEffective);
  if (!current()) return;
  files->setCommitAvailability(commits.files, commits.commitHint);
  if (!current()) return;
  if (registry) registry->setCommitAvailability(commits.registry, commits.commitHint);
  if (current()) emit stateChanged();
}

void VolumeConfigurationViewModel::setCommitContext(CommitContext context) {
  if (context.allowed) context.restriction.clear();
  if (m_commitContext == context) return;
  m_commitContext = std::move(context);
  updateRuntimePresentation();
}

void VolumeConfigurationViewModel::retranslate() {
  const QPointer self(this);
  updateRuntimePresentation();
  if (!self) return;
  m_files->retranslate();
  if (self && m_registry) m_registry->retranslate();
}

std::optional<QString> VolumeConfigurationViewModel::diagnostic() const {
  if (m_commitContext.workspaceDiagnostic) return m_commitContext.workspaceDiagnostic;
  const auto& state = snapshotState();
  return state.available ? std::nullopt : std::optional{state.unavailableReason};
}

void VolumeConfigurationViewModel::removeFullCommitDraft() {
  if (commitAvailability().removeFullCommitDraft) m_maintenance->unstageFullCommit();
}

VolumeConfigurationViewModel::CommitAvailability VolumeConfigurationViewModel::commitAvailability() const {
  CommitAvailability result;
  result.fullCommit = m_maintenance ? m_maintenance->fullCommitState() : OverlayMaintenanceViewModel::FullCommitState{};
  if (!m_maintenance) {
    result.fullCommit.label = PresentationText::tr("Full volume commit");
    result.fullCommit.hint = result.fullCommit.note = PresentationText::tr("Read the current UWF state first.");
  }
  result.removeFullCommitDraft = result.fullCommit.pending;
  const auto complete = [&] {
    const bool hasDiagnostic = diagnostic().has_value();
    if (hasDiagnostic) {
      result.files = result.registry = result.registryDeletion = result.overlay = result.fullCommit.available = result.removeFullCommitDraft = false;
      result.commitHint = result.overlayHint = result.fullCommit.hint = result.fullCommit.note = PresentationText::tr("UWF is currently unavailable");
    }
    result.registryHint = result.registry && !result.files
                              ? PresentationText::tr("Commit changes from the overlay to disk or the registry. This cannot be undone.")
                              : result.commitHint;
    result.registryDeletionHint = result.registryDeletion && !result.registry
                                      ? PresentationText::tr("Delete and commit registry changes from the active hive. This cannot be undone.")
                                      : result.registryHint;
    result.individualNote = !hasDiagnostic && (result.files || result.registry) ? QString{} : result.commitHint;
    result.menuHint = hasDiagnostic ? PresentationText::tr("UWF is currently unavailable")
                                    : PresentationText::tr("Review available commit operations and their requirements.");
    result.menu = result.files || result.registry || result.registryDeletion || result.fullCommit.available || result.removeFullCommitDraft;
    return result;
  };
  if (driveLetter().isEmpty()) {
    result.commitHint = result.overlayHint = PresentationText::tr("Read-only");
    return complete();
  }
  const auto& state = snapshotState();
  const auto& item = volume();
  const auto eligibility = m_editor->commitEligibility(m_commitContext.allowed);
  const bool globalFilterOn = eligibility.globalFilterOn;
  const auto volumeProtection = eligibility.volumeProtection;
  const bool thisVolumeProtected = volumeProtection == true;
  const bool hasRegistry = eligibility.hasRegistry;
  result.files = eligibility.files;
  result.registry = eligibility.registry;
  result.registryDeletion = eligibility.registryDeletion;
  const bool isNtfs = eligibility.isNtfs;
  result.overlay = eligibility.overlay;
  if (!state.available)
    result.overlayHint = PresentationText::tr("UWF is currently unavailable");
  else if (!state.elevated)
    result.overlayHint = PresentationText::tr("Read-only");
  else if (!isNtfs)
    result.overlayHint = PresentationText::tr("Overlay file listing is only supported on NTFS volumes.");
  else if (!globalFilterOn)
    result.overlayHint = PresentationText::tr("The UWF filter is disabled; no volume has an overlay to inspect.");
  else if (!volumeProtection.has_value())
    result.overlayHint = PresentationText::tr("The volume's current protection state could not be confirmed. Refresh before inspecting its overlay.");
  else if (!thisVolumeProtected)
    result.overlayHint = PresentationText::tr("This volume is not currently protected by UWF, so it has no overlay to inspect.");
  else
    result.overlayHint = PresentationText::tr("Open a diagnostic view of files currently cached in the overlay for this volume.");
  if (!state.available)
    result.commitHint = PresentationText::tr("UWF is currently unavailable");
  else if (!state.elevated)
    result.commitHint = PresentationText::tr("Read-only");
  else if (!globalFilterOn)
    result.commitHint = PresentationText::tr("The UWF filter is currently disabled; no overlay changes have been accumulated, so there is nothing to commit.");
  else if (hasRegistry && !volumeProtection.has_value())
    result.commitHint = PresentationText::tr("The volume's current protection state could not be confirmed. Refresh before committing changes.");
  else if (hasRegistry && !thisVolumeProtected)
    result.commitHint = PresentationText::tr("The system volume is not currently protected by UWF; there are no registry changes to commit.");
  else if (!supportsProtection())
    result.commitHint = PresentationText::tr("This volume is not supported by UWF.");
  else if (item.support == core::VolumeSupport::FileSystemLimited && item.fileSystem.empty())
    result.commitHint =
        result.registry
            ? PresentationText::tr("You can still commit registry changes. Per-file commits are unavailable because the file system could not be identified.")
            : volumeSupportText(item.support, item.fileSystem);
  else if (!supportsFileOperations())
    result.commitHint =
        (hasRegistry ? PresentationText::tr(
                           "Per-file commit is not supported on the %1 file system. Only registry commit is available (registry exclusions are global).")
                     : PresentationText::tr("Per-file commit is not supported on the %1 file system."))
            .arg(QString::fromStdString(item.fileSystem));
  else if (!volumeProtection.has_value())
    result.commitHint = PresentationText::tr("The volume's current protection state could not be confirmed. Refresh before committing changes.");
  else if (!thisVolumeProtected)
    result.commitHint = PresentationText::tr("This volume is not currently protected by UWF; there are no file changes to commit.");
  else
    result.commitHint = PresentationText::tr("Commit changes from the overlay to disk or the registry. This cannot be undone.");
  if (state.available && state.elevated && globalFilterOn && thisVolumeProtected && (supportsFileOperations() || hasRegistry)) {
    switch (eligibility.runtimeMode) {
      case core::CommitRuntimeMode::Normal:
      case core::CommitRuntimeMode::OverlayFlagsUnsupported:
        break;
      case core::CommitRuntimeMode::HormActive:
        result.commitHint = PresentationText::tr("File and registry commits are unavailable while HORM is active.");
        break;
      case core::CommitRuntimeMode::FullCommitActive:
        result.commitHint =
            result.registryDeletion
                ? PresentationText::tr("Full volume commit mode is active; new changes are saved directly. Only registry deletion remains available.")
                : PresentationText::tr("Full volume commit mode is active; individual file and registry commits are unavailable.");
        break;
      case core::CommitRuntimeMode::ReadOnlyMediaActive:
        result.commitHint = PresentationText::tr("File and registry commits are unavailable while Read-Only Media mode is active.");
        break;
      case core::CommitRuntimeMode::Unknown:
        result.commitHint = PresentationText::tr("The commit or HORM state is unknown. Refresh before continuing.");
        break;
    }
  }
  if (!m_commitContext.allowed)
    result.commitHint = m_commitContext.restriction;
  else if (state.editable && !m_editor->maintenanceEditingAllowed())
    result.commitHint = PresentationText::tr("Read-only");
  return complete();
}
VolumeConfigurationViewModel::VolumeConfigurationViewModel(std::shared_ptr<app::VolumeConfigurationEditor> editor,
                                                           std::shared_ptr<OverlayMaintenanceViewModel> maintenance)
    : m_editor(std::move(editor)), m_files(std::make_shared<ExclusionListViewModel>(m_editor->files())), m_maintenance(std::move(maintenance)) {
  if (m_maintenance) {
    connect(m_maintenance.get(), &OverlayMaintenanceViewModel::stateChanged, this, &VolumeConfigurationViewModel::stateChanged);
    connect(m_maintenance.get(), &OverlayMaintenanceViewModel::busyChanged, this, &VolumeConfigurationViewModel::stateChanged);
  }
  if (m_editor->registry()) m_registry = std::make_shared<ExclusionListViewModel>(m_editor->registry());
  connect(m_editor.get(), &app::VolumeConfigurationEditor::stateChanged, this, &VolumeConfigurationViewModel::updateRuntimePresentation);
  connect(m_editor.get(), &app::VolumeConfigurationEditor::pendingChanged, this, &VolumeConfigurationViewModel::pendingChanged);
  connect(m_editor->status().get(), &app::VolumeStatusEditor::availabilityChanged, this, &VolumeConfigurationViewModel::statusAvailabilityChanged);
  connect(m_editor->status().get(), &app::VolumeStatusEditor::stateChanged, this, &VolumeConfigurationViewModel::statusStateChanged);
  updateRuntimePresentation();
}
}  // namespace uwf::presentation

#include "moc_VolumeConfigurationViewModel.cpp"
