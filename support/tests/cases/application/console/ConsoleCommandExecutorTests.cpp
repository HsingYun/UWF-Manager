// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#include <QTest>
#include <algorithm>
#include <array>
#include <memory>
#include <optional>
#include <stdexcept>
#include <stop_token>
#include <string>
#include <utility>
#include <vector>

#include "application/configuration/commands/UwfmgrCommandParser.h"
#include "application/console/ConsoleCommandExecutor.h"
#include "application/uwf/UwfRequestPrecheck.h"
#include "domain/uwf/model/OverlayType.h"
#include "simulation/app/SimulatedUwf.h"
#include "simulation/uwf/FakeUwfBackend.h"
#include "support/uwf/FakeUwfTrace.h"
#include "support/uwf/RecordingUwf.h"
#include "support/uwf/RequestOnlyUwf.h"

namespace {
using namespace uwf;
using Fake = uwf::simulation::FakeUwfBackend;
constexpr auto volumeId = "11111111-2222-3333-4444-555555555555";
constexpr auto otherVolumeId = "22222222-2222-3333-4444-555555555555";
constexpr auto registryKey = "HKLM\\SOFTWARE\\UwfConsoleTest";

struct Environment final : app::ConsoleEnvironment {
  mutable std::vector<std::string> volumeOperands;
  mutable std::vector<std::string> fileOperands;
  std::string resolvedDriveLetter = "C:";
  app::ConsoleVolumeTarget resolveVolume(const std::string& operand) const override {
    volumeOperands.push_back(operand);
    return {volumeId, resolvedDriveLetter, true};
  }
  app::ConsoleFileTarget resolveFile(const std::string& operand) const override {
    fileOperands.push_back(operand);
    return {volumeId, operand.starts_with("C:") ? operand.substr(2) : operand};
  }
};

Fake::State initialState(const int profile = 0) {
  Fake::State state;
  state.current.volumes[volumeId] = {.volume = {volumeId, "C:", false, false, false}, .fileExclusions = {}};
  state.runtime.host.systemVolumeId = volumeId;
  state.runtime.host.fileMaintenancePrefixes[volumeId] = "C:";
  if (profile != 0) {
    state.current.filterEnabled = true;
    state.current.volumes.at(volumeId).volume.protectedVolume = true;
  }
  if (profile == 1 || profile == 2 || profile == 4) state.current.overlayFlags = compat::flags::readOnlyMedia;
  if (profile == 2) {
    state.runtime.horm.enabled = true;
    state.runtime.horm.romDisposition = compat::disposition::horm;
  }
  if (profile == 3) {
    state.current.overlayType = static_cast<std::uint32_t>(core::OverlayType::Disk);
    state.current.overlayFlags = compat::flags::persistent;
  }
  state.next = state.current;
  return state;
}

app::UwfmgrCommand parsed(const QStringList& input) {
  std::vector<std::string> arguments;
  for (const auto& argument : input) arguments.push_back(argument.toUtf8().toStdString());
  return app::parseUwfmgrArguments(arguments);
}

const app::ConsoleSection* findSection(const std::vector<app::ConsoleSection>& sections, const std::string& title) {
  for (const auto& section : sections) {
    if (section.title == title) return &section;
    if (const auto* nested = findSection(section.children, title)) return nested;
  }
  return nullptr;
}
const app::ConsoleSection* findSection(const app::ConsoleCommandResult& result, const std::string& title) { return findSection(result.sections, title); }
const app::ConsoleField* findField(const app::ConsoleSection& section, const std::string& name) {
  const auto field = std::ranges::find(section.fields, name, &app::ConsoleField::name);
  return field == section.fields.end() ? nullptr : &*field;
}
bool fieldEquals(const app::ConsoleSection& section, const std::string& name, const std::string& value) {
  const auto* field = findField(section, name);
  return field && !field->failure && field->value == value;
}
bool fieldEquals(const app::ConsoleCommandResult& result, const std::string& title, const std::string& name, const std::string& value) {
  const auto* section = findSection(result, title);
  return section && fieldEquals(*section, name, value);
}
bool fieldFails(const app::ConsoleCommandResult& result, const std::string& title, const std::string& name, const compat::ErrorKind kind) {
  const auto* section = findSection(result, title);
  const auto* field = section ? findField(*section, name) : nullptr;
  return field && field->value.empty() && field->failure && field->failure->kind == kind;
}
bool hasStatus(const app::ConsoleSection& section, const std::string& status) {
  if (fieldEquals(section, "Status", status)) return true;
  return std::ranges::any_of(section.children, [&](const auto& child) { return hasStatus(child, status); });
}
bool sessionStatus(const app::ConsoleCommandResult& result, const std::string& session, const std::string& status) {
  const auto* group = findSection(result, session + " session");
  return group && hasStatus(*group, status);
}
std::vector<std::pair<std::string, std::string>> fields(const app::ConsoleSection& section) {
  std::vector<std::pair<std::string, std::string>> result;
  for (const auto& field : section.fields) result.emplace_back(field.name, field.value);
  return result;
}

class ConsoleCommandExecutorTests final : public QObject {
  Q_OBJECT
 private slots:
  void everyPublicCommandUsesTheCompletePort_data();
  void everyPublicCommandUsesTheCompletePort();
  void reportsKeepSessionAndOriginalCollectionIdentity();
  void aReadFailureIsVisibleAndNeverBecomesAFalseValue();
  void fileAndRegistryMaintenanceUseExactTargets();
  void permissionFailureDoesNotBecomeSuccessfulConfiguration();
  void updateOutcomeControlsExitStatus_data();
  void updateOutcomeControlsExitStatus();
  void cancellationStopsBeforeDispatchAndBetweenReportReads();
  void allProtectionUsesThePublishedScope();
  void allProtectionReportsPartialCompletionWhenRegistrationIsUnavailable();
  void allProtectionExceptionsRetainTheirEffectBoundary();
  void originalFailureDiagnosticsAndUncertainEffectsSurvive();
  void failurePresentationUsesStableEnglishAndExitCodes_data();
  void failurePresentationUsesStableEnglishAndExitCodes();
  void invalidCommandsCannotReachTheBackendOrResolver();
  void bareVolumeSelectorsDoNotBecomeRootWriteIntents();
  void targetedReportsUseAuthoritativeSessionInventory_data();
  void targetedReportsUseAuthoritativeSessionInventory();
  void targetInventoryAndDetailErrorsNeverBecomeAbsence_data();
  void targetInventoryAndDetailErrorsNeverBecomeAbsence();
  void cancellationBetweenTargetInventoryAndDetailsStopsReads();
  void usageDistinguishesInactiveZeroAndFailedObservations_data();
  void usageDistinguishesInactiveZeroAndFailedObservations();
  void unconfirmedEmptyUsageIsReportedAsUnavailable_data();
  void unconfirmedEmptyUsageIsReportedAsUnavailable();
  void overlayReportsKeepScopeUnitsAndRuntimePolicy_data();
  void overlayReportsKeepScopeUnitsAndRuntimePolicy();
  void fullReportReusesFailedFilterObservation();
  void overlayReportsPreserveOpaqueOptionsWithoutRawFlagNoise();
  void readFailuresRemainIndependentAndCountsTrackRequests_data();
  void readFailuresRemainIndependentAndCountsTrackRequests();
  void fullReportsGroupSessionsAndKeepEveryCollectionEntry_data();
  void fullReportsGroupSessionsAndKeepEveryCollectionEntry();
  void swapfileHostMeaningIsSharedAcrossReports_data();
  void swapfileHostMeaningIsSharedAcrossReports();
  void interruptionTracksControlFlowWithoutInventingReadFailures_data();
  void interruptionTracksControlFlowWithoutInventingReadFailures();
  void publicInputReasonsAreLimitedToTheResolutionBoundary_data();
  void publicInputReasonsAreLimitedToTheResolutionBoundary();
  void usageLazyFetchTerminatesWhenStateDoesNotAdvance();
  void readOnlyReportsShareOneReadViewThroughPrecheckedUwf();
  void optionalReportFieldsDegradeOnlyWhenCapabilityIsAbsentOnHost();
  void partialVolumeInventoryReportsObservedCountAndPartialStatus();
  void targetedReportsIsolateUnrelatedVolumeErrorsAndNonAuthoritativeNotFound();
};

void ConsoleCommandExecutorTests::everyPublicCommandUsesTheCompletePort_data() {
  QTest::addColumn<QStringList>("arguments");
  QTest::addColumn<int>("profile");
  QTest::addColumn<QString>("operation");
  const auto row = [](const char* name, const QStringList& arguments, const int profile, const char* operation) {
    QTest::newRow(name) << arguments << profile << QString::fromLatin1(operation);
  };
  row("filter-enable", {"filter", "enable"}, 0, "SetFilterEnabled");
  row("filter-disable", {"filter", "disable"}, 0, "SetFilterEnabled");
  row("horm-enable", {"filter", "enable-horm"}, 1, "SetHormEnabled");
  row("horm-disable", {"filter", "disable-horm"}, 2, "SetHormEnabled");
  row("reset-settings", {"filter", "reset-settings"}, 0, "ResetSettings");
  row("volume-protect", {"volume", "protect", "C:"}, 0, "SetVolumeProtection");
  row("volume-unprotect", {"volume", "unprotect", "C:"}, 0, "SetVolumeProtection");
  row("swapfile", {"volume", "create-swapfile", "C:"}, 0, "CreateSwapfile");
  row("volume-report", {"volume", "get-config"}, 0, "GetVolumes");
  row("file-add", {"file", "add-exclusion", "C:\\Data\\Cache"}, 0, "EditFileExclusion");
  row("file-remove", {"file", "remove-exclusion", "C:\\Data\\Cache"}, 0, "EditFileExclusion");
  row("file-list", {"file", "get-exclusions"}, 0, "GetVolumes");
  row("file-commit", {"file", "commit", "C:\\Data\\File"}, 5, "CommitFile");
  row("file-delete", {"file", "commit-delete", "C:\\Data\\File"}, 5, "CommitFileDeletion");
  row("overlay-size", {"overlay", "set-size", "2048"}, 0, "SetMaximumOverlaySize");
  row("overlay-type", {"overlay", "set-type", "Disk"}, 0, "SetOverlayType");
  row("overlay-passthrough", {"overlay", "set-passthrough", "on"}, 0, "SetPassthrough");
  row("overlay-persistent", {"overlay", "set-persistent", "on"}, 0, "SetPersistent");
  row("overlay-rom", {"overlay", "set-rom-mode", "on"}, 0, "SetReadOnlyMedia");
  row("overlay-reset", {"overlay", "reset-persistentstate", "rollback"}, 3, "SetResetPersistentState");
  row("overlay-warning", {"overlay", "set-warningthreshold", "0"}, 0, "SetWarningThreshold");
  row("overlay-critical", {"overlay", "set-criticalthreshold", "1024"}, 0, "SetCriticalThreshold");
  row("overlay-report", {"overlay", "get-config"}, 0, "GetFilterEnabled");
  row("overlay-available", {"overlay", "get-availablespace"}, 5, "GetFilterEnabled");
  row("overlay-consumption", {"overlay", "get-consumption"}, 5, "GetFilterEnabled");
  row("overlay-commit", {"overlay", "commit"}, 4, "SetOverlayCommit");
  row("registry-add", {"registry", "add-exclusion", registryKey}, 0, "EditRegistryExclusion");
  row("registry-remove", {"registry", "remove-exclusion", registryKey}, 0, "EditRegistryExclusion");
  row("registry-list", {"registry", "get-exclusions"}, 0, "GetRegistryExclusions");
  row("registry-commit", {"registry", "commit", registryKey, "Value"}, 5, "CommitRegistry");
  row("registry-delete", {"registry", "commit-delete", registryKey, "Value"}, 5, "CommitRegistryDeletion");
  row("servicing-enable", {"servicing", "enable"}, 0, "SetServicingEnabled");
  row("servicing-disable", {"servicing", "disable"}, 0, "SetServicingEnabled");
  row("windows-update", {"servicing", "update-windows"}, 0, "UpdateWindows");
  row("servicing-report", {"servicing", "get-config"}, 0, "GetServicingEnabled");
  row("full-report", {"get-config"}, 0, "GetHormEnabled");
}

void ConsoleCommandExecutorTests::everyPublicCommandUsesTheCompletePort() {
  QFETCH(QStringList, arguments);
  QFETCH(int, profile);
  QFETCH(QString, operation);
  const auto command = parsed(arguments);
  QCOMPARE(command.parseError, app::ParseError::None);
  const auto backend = std::make_shared<Fake>(initialState(profile));
  test::RecordingUwf system(simulation::makeSimulatedUwf(backend));
  backend->seedFile(volumeId, "\\Data\\File", "Before");
  backend->seedRegistryValue(registryKey, "Value", "Before");
  if (profile == 5) {
    backend->writeFile(volumeId, "\\Data\\File", "After");
    backend->writeRegistryValue(registryKey, "Value", "After");
  }
  Environment environment;
  const auto result = app::executeConsoleCommand(command, system, environment);
  const auto& trace = system.requests;
  QVERIFY(!trace.empty());
  QCOMPARE(QString::fromStdString(compat::operationName(trace.front())), operation);
  QVERIFY2(!result.failure, result.failure ? result.failure->primary.message.c_str() : "");
  QCOMPARE(result.exitCode, 0);
  QVERIFY(!result.sections.empty());
}

void ConsoleCommandExecutorTests::reportsKeepSessionAndOriginalCollectionIdentity() {
  auto state = initialState();
  state.current.volumes.at(volumeId).fileExclusions = {"\\Current\\", "\\Current\\"};
  state.next.volumes.at(volumeId).fileExclusions = {"\\Next"};
  state.current.registryExclusions = {"HKLM\\SOFTWARE\\Current"};
  state.next.registryExclusions = {"HKLM\\SOFTWARE\\Next"};
  state.next.servicingEnabled = true;
  const auto backend = std::make_shared<Fake>(state);
  const auto system = simulation::makeSimulatedUwf(backend);
  backend->clearTrace();
  Environment environment;
  auto result = app::executeConsoleCommand(parsed({"file", "get-exclusions", "C:", "current"}), *system, environment);
  QVERIFY(!result.failure);
  const auto* exclusions = findSection(result, "C:");
  QVERIFY(exclusions);
  QCOMPARE(exclusions->items, (std::vector<std::string>{"\\Current\\", "\\Current\\"}));
  const auto trace = backend->trace();
  QCOMPARE(trace.size(), std::size_t{2});
  QCOMPARE(trace.front().request, (compat::Request{compat::GetVolume{volumeId, compat::Session::Current}}));
  QCOMPARE(trace.back().request, (compat::Request{compat::GetFileExclusions{volumeId, compat::Session::Current}}));
  backend->clearTrace();
  result = app::executeConsoleCommand(parsed({"servicing", "get-config", "next"}), *system, environment);
  QVERIFY(fieldEquals(result, "Next session", "Servicing", "Enabled"));
  QCOMPARE(backend->trace().size(), std::size_t{1});
  QCOMPARE(backend->trace().front().request, (compat::Request{compat::GetBoolean{compat::BooleanProperty::ServicingEnabled, compat::Session::Next}}));
  result = app::executeConsoleCommand(parsed({"registry", "get-exclusions", "next"}), *system, environment);
  QCOMPARE(result.sections.front().items, state.next.registryExclusions);
}

void ConsoleCommandExecutorTests::aReadFailureIsVisibleAndNeverBecomesAFalseValue() {
  const auto backend = std::make_shared<Fake>(initialState());
  const auto system = simulation::makeSimulatedUwf(backend);
  backend->inject({.request = compat::GetNumber{compat::NumberProperty::OverlayFlags, compat::Session::Current},
                   .operation = {},
                   .kind = compat::ErrorKind::AccessDenied,
                   .message = "Flags are unreadable",
                   .code = 0x80070005});
  Environment environment;
  const auto result = app::executeConsoleCommand(parsed({"overlay", "get-config"}), *system, environment);
  QVERIFY(result.failure.has_value());
  QCOMPARE(result.failure->primary.kind, compat::ErrorKind::AccessDenied);
  QCOMPARE(result.exitCode, 5);
  QVERIFY(fieldFails(result, "Current session", "Overlay options", compat::ErrorKind::AccessDenied));
  QCOMPARE(result.failure->primary.message, std::string("Flags are unreadable"));
  QVERIFY(result.failure->publicReason.empty());
  QVERIFY(!fieldEquals(result, "Current session", "Read-only media mode", "Disabled"));
  QVERIFY(fieldEquals(result, "Next session", "Read-only media mode", "Disabled"));
  QCOMPARE(result.effect, compat::Effect::None);
  QVERIFY(!result.failure->primary.diagnostics.empty());
}

void ConsoleCommandExecutorTests::fileAndRegistryMaintenanceUseExactTargets() {
  const auto backend = std::make_shared<Fake>(initialState(5));
  const auto system = simulation::makeSimulatedUwf(backend);
  backend->seedFile(volumeId, "\\Data\\资料 %TEMP% !name!", "Before");
  backend->writeFile(volumeId, "\\Data\\资料 %TEMP% !name!", "After");
  backend->seedRegistryValue(registryKey, "", "Before");
  backend->writeRegistryValue(registryKey, "", "After");
  Environment environment;
  auto result = app::executeConsoleCommand(parsed({"file", "commit", QStringLiteral("C:\\Data\\资料 %TEMP% !name!")}), *system, environment);
  QVERIFY2(!result.failure, result.failure ? result.failure->primary.message.c_str() : "");
  QCOMPARE(environment.fileOperands.back(), std::string("C:\\Data\\资料 %TEMP% !name!"));
  QCOMPARE(backend->readFile(volumeId, "\\Data\\资料 %TEMP% !name!"), std::optional<std::string>{"After"});
  result = app::executeConsoleCommand(parsed({"registry", "commit", registryKey, ""}), *system, environment);
  QVERIFY(!result.failure);
  QCOMPARE(backend->readRegistryValue(registryKey, ""), std::optional<std::string>{"After"});
  const auto deletedDefault = parsed({"registry", "commit-delete", registryKey, ""});
  result = app::executeConsoleCommand(deletedDefault, *system, environment);
  QVERIFY(result.failure.has_value());
  QCOMPARE(result.failure->primary.kind, compat::ErrorKind::Unsupported);
  QCOMPARE(backend->visibleRegistryValue(registryKey, ""), std::optional<std::string>{"After"});
  backend->seedRegistryKey("HKLM\\SOFTWARE\\UwfConsoleEmptyKey");
  result = app::executeConsoleCommand(parsed({"registry", "commit-delete", "HKLM\\SOFTWARE\\UwfConsoleEmptyKey"}), *system, environment);
  QVERIFY2(!result.failure, result.failure ? result.failure->primary.message.c_str() : "");
  QVERIFY(!backend->visibleRegistryKey("HKLM\\SOFTWARE\\UwfConsoleEmptyKey"));
}

void ConsoleCommandExecutorTests::permissionFailureDoesNotBecomeSuccessfulConfiguration() {
  auto state = initialState();
  state.runtime.host.administrator = false;
  const auto backend = std::make_shared<Fake>(state);
  const auto system = simulation::makeSimulatedUwf(backend);
  Environment environment;
  const auto result = app::executeConsoleCommand(parsed({"overlay", "set-size", "2048"}), *system, environment);
  QVERIFY(result.failure.has_value());
  QCOMPARE(result.exitCode, 5);
  QCOMPARE(result.effect, compat::Effect::None);
  QCOMPARE(backend->snapshot().next.maximumOverlaySize, state.next.maximumOverlaySize);
  QVERIFY(result.sections.empty());
}

void ConsoleCommandExecutorTests::updateOutcomeControlsExitStatus_data() {
  QTest::addColumn<compat::WindowsUpdateOutcome>("outcome");
  QTest::addColumn<int>("exitCode");
  QTest::addColumn<bool>("failure");
  QTest::newRow("completed") << compat::WindowsUpdateOutcome::Completed << 0 << false;
  QTest::newRow("restart-required") << compat::WindowsUpdateOutcome::RebootRequired << 3010 << false;
  QTest::newRow("reported-failed") << compat::WindowsUpdateOutcome::Failed << 1 << true;
}

void ConsoleCommandExecutorTests::updateOutcomeControlsExitStatus() {
  QFETCH(compat::WindowsUpdateOutcome, outcome);
  QFETCH(int, exitCode);
  QFETCH(bool, failure);
  auto state = initialState();
  state.windowsUpdateOutcome = outcome;
  const auto backend = std::make_shared<Fake>(state);
  const auto system = simulation::makeSimulatedUwf(backend);
  Environment environment;
  const auto result = app::executeConsoleCommand(parsed({"servicing", "update-windows"}), *system, environment);
  QCOMPARE(result.exitCode, exitCode);
  QCOMPARE(result.failure.has_value(), failure);
  QCOMPARE(backend->snapshot().windowsUpdates, std::uint32_t{1});
  QVERIFY(backend->snapshot().powerRequests.empty());
}

void ConsoleCommandExecutorTests::cancellationStopsBeforeDispatchAndBetweenReportReads() {
  const auto backend = std::make_shared<Fake>(initialState());
  const auto system = simulation::makeSimulatedUwf(backend);
  backend->clearTrace();
  Environment environment;
  std::stop_source stop;
  stop.request_stop();
  auto result = app::executeConsoleCommand(parsed({"file", "commit", "C:\\Data\\File"}), *system, environment, {stop.get_token()});
  QCOMPARE(result.exitCode, 1223);
  QVERIFY(backend->trace().empty());
  QVERIFY(environment.fileOperands.empty());

  class CancelAfterFirstRead final : public uwf::test::RequestOnlyUwf {
   public:
    Fake backend{initialState()};
    mutable std::stop_source stop;
    compat::Capability probeImpl(const compat::Request& request) const override { return backend.probe(request); }
    compat::Response dispatch(const compat::Request& request, const compat::Context& context) const override {
      const auto response = backend.execute(request, context);
      stop.request_stop();
      return response;
    }
  } canceled;
  result = app::executeConsoleCommand(parsed({"overlay", "get-config"}), canceled, environment, {canceled.stop.get_token()});
  QCOMPARE(result.exitCode, 1223);
  QCOMPARE(canceled.backend.trace().size(), std::size_t{1});
  QCOMPARE(result.effect, compat::Effect::None);
}

void ConsoleCommandExecutorTests::allProtectionUsesThePublishedScope() {
  auto initial = initialState();
  initial.runtime.host.physicalVolumes = {{volumeId, {true, true}}, {otherVolumeId, {true, true}}};
  const auto backend = std::make_shared<Fake>(initial);
  const auto system = simulation::makeSimulatedUwf(backend);
  backend->clearPrimitiveRequests();
  auto unread = system->state();
  unread.runtime.protectScope = {};
  system->updateState(std::move(unread));
  Environment environment;
  auto result = app::executeConsoleCommand(parsed({"volume", "protect", "all"}), *system, environment);
  QVERIFY(result.failure);
  QCOMPARE(result.failure->primary.kind, compat::ErrorKind::Unavailable);
  QCOMPARE(result.effect, compat::Effect::None);
  QVERIFY(backend->primitiveRequests().empty());

  // Console startup publishes this complete physical scope before executing writes.
  auto facts = system->state();
  facts.runtime.protectScope = std::vector<std::string>{volumeId, otherVolumeId};
  system->updateState(std::move(facts));
  result = app::executeConsoleCommand(parsed({"volume", "protect", "all"}), *system, environment);
  QVERIFY2(!result.failure, result.failure ? result.failure->primary.message.c_str() : "");
  QVERIFY(backend->snapshot().next.volumes.at(volumeId).volume.protectedVolume);
  QVERIFY(backend->snapshot().next.volumes.at(otherVolumeId).volume.protectedVolume);
  QVERIFY(!backend->snapshot().current.volumes.at(volumeId).volume.protectedVolume);
  QVERIFY(environment.volumeOperands.empty());
  QCOMPARE(result.sections.front().items.size(), std::size_t{2});
  QCOMPARE(result.sections.front().fields.front().name, std::string("Processed targets"));
  QCOMPARE(result.sections.front().fields.front().value, std::string("2"));
  QVERIFY(!backend->snapshot().current.volumes.contains(otherVolumeId));
  QVERIFY(!backend->snapshot().next.volumes.at(otherVolumeId).volume.bindByDriveLetter);
  const std::vector<compat::Request> expected{
      compat::SetVolume{volumeId, compat::VolumeProperty::Protected, true},
      compat::AddVolume{otherVolumeId, {}},
      compat::SetVolume{otherVolumeId, compat::VolumeProperty::Protected, true},
  };
  QCOMPARE(test::writeRequests(*backend), expected);
  result = app::executeConsoleCommand(parsed({"volume", "protect", "all"}), *system, environment);
  QCOMPARE(result.exitCode, 0);
  QCOMPARE(result.effect, compat::Effect::None);
}

void ConsoleCommandExecutorTests::allProtectionReportsPartialCompletionWhenRegistrationIsUnavailable() {
  auto state = initialState();
  state.runtime.host.defaultVolumeEligibility.reset();
  const auto backend = std::make_shared<Fake>(state);
  const auto system = simulation::makeSimulatedUwf(backend);
  backend->clearPrimitiveRequests();
  auto facts = system->state();
  facts.runtime.protectScope = std::vector<std::string>{volumeId, otherVolumeId};
  system->updateState(std::move(facts));
  Environment environment;
  const auto result = app::executeConsoleCommand(parsed({"volume", "protect", "all"}), *system, environment);
  QVERIFY(result.failure);
  QCOMPARE(result.failure->primary.kind, compat::ErrorKind::Unavailable);
  QCOMPARE(result.effect, compat::Effect::Confirmed);
  QCOMPARE(result.failure->details.size(), std::size_t{1});
  QCOMPARE(result.failure->details.front().operation, "ProtectAllVolumes " + compat::volumePath(otherVolumeId));
  const auto* section = findSection(result, "Volume protection - Next");
  QVERIFY(section);
  QCOMPARE(section->items.size(), std::size_t{2});
  QCOMPARE(section->items.front(), compat::volumePath(volumeId) + ": Protected");
  QVERIFY(section->items.back().starts_with(compat::volumePath(otherVolumeId) + ": Error:"));
  QVERIFY(backend->snapshot().next.volumes.at(volumeId).volume.protectedVolume);
  QVERIFY(!backend->snapshot().next.volumes.contains(otherVolumeId));
  QCOMPARE(backend->primitiveRequests().size(), std::size_t{1});
}

void ConsoleCommandExecutorTests::allProtectionExceptionsRetainTheirEffectBoundary() {
  class ThrowingProtection final : public uwf::test::RequestOnlyUwf {
   public:
    bool typed = false;
    mutable int calls = 0;
    compat::Capability probeImpl(const compat::Request&) const override { return {compat::Support::Supported, {}}; }
    compat::Response dispatch(const compat::Request& request, const compat::Context&) const override {
      if (!std::holds_alternative<compat::ProtectAll>(request)) throw std::logic_error("Unexpected request");
      ++calls;
      if (typed)
        throw compat::Error(
            {compat::ErrorKind::AccessDenied, compat::Effect::None, "Admission rejected before writes", {{"Fake", "ProtectAll", 5, "Access denied"}}});
      throw std::runtime_error("The mutating protection port raised an unexpected exception");
    }
  } system;
  Environment environment;
  auto result = app::executeConsoleCommand(parsed({"volume", "protect", "all"}), system, environment);
  QCOMPARE(result.exitCode, 1);
  QCOMPARE(result.effect, compat::Effect::Uncertain);
  QVERIFY(result.failure.has_value());
  QCOMPARE(result.failure->primary.effect, compat::Effect::Uncertain);
  system.typed = true;
  result = app::executeConsoleCommand(parsed({"volume", "protect", "all"}), system, environment);
  QCOMPARE(result.exitCode, 5);
  QCOMPARE(result.effect, compat::Effect::None);
  QVERIFY(result.failure.has_value());
  QCOMPARE(result.failure->primary.diagnostics.front().detail, std::string("Access denied"));
  QCOMPARE(system.calls, 2);
}

void ConsoleCommandExecutorTests::originalFailureDiagnosticsAndUncertainEffectsSurvive() {
  class FailedPort final : public uwf::test::RequestOnlyUwf {
   public:
    compat::Capability probeImpl(const compat::Request&) const override { return {compat::Support::Supported, {}}; }
    compat::Response dispatch(const compat::Request&, const compat::Context&) const override {
      return compat::Response::fail(compat::ErrorKind::Failed, "The write could not be confirmed", compat::Effect::Uncertain,
                                    {{"CSP", "SetFilterEnabled", 0x80070005, "Original transport detail"}});
    }
  } system;
  Environment environment;
  const auto result = app::executeConsoleCommand(parsed({"filter", "enable"}), system, environment);
  QCOMPARE(result.exitCode, 1);
  QCOMPARE(result.effect, compat::Effect::Uncertain);
  QVERIFY(result.failure.has_value());
  QCOMPARE(result.failure->primary.effect, compat::Effect::Uncertain);
  QCOMPARE(result.failure->primary.diagnostics.front().code, std::int64_t{0x80070005});
  QCOMPARE(result.failure->primary.diagnostics.front().detail, std::string("Original transport detail"));
  QVERIFY(result.sections.empty());
}

void ConsoleCommandExecutorTests::failurePresentationUsesStableEnglishAndExitCodes_data() {
  QTest::addColumn<compat::ErrorKind>("kind");
  QTest::addColumn<int>("exitCode");
  QTest::addColumn<QString>("summary");
  QTest::newRow("unsupported") << compat::ErrorKind::Unsupported << 50 << QStringLiteral("Unsupported operation");
  QTest::newRow("unavailable") << compat::ErrorKind::Unavailable << 1722 << QStringLiteral("UWF operation unavailable");
  QTest::newRow("access-denied") << compat::ErrorKind::AccessDenied << 5 << QStringLiteral("Access denied");
  QTest::newRow("not-found") << compat::ErrorKind::NotFound << 1168 << QStringLiteral("Target not found");
  QTest::newRow("invalid-argument") << compat::ErrorKind::InvalidArgument << 87 << QStringLiteral("Invalid argument");
  QTest::newRow("canceled") << compat::ErrorKind::Canceled << 1223 << QStringLiteral("Operation canceled");
  QTest::newRow("resources") << compat::ErrorKind::ResourceExhausted << 8 << QStringLiteral("Insufficient resources");
  QTest::newRow("conflict") << compat::ErrorKind::Conflict << 5023 << QStringLiteral("Operation conflicts with the current state");
  QTest::newRow("protocol") << compat::ErrorKind::Protocol << 13 << QStringLiteral("Invalid UWF response");
  QTest::newRow("failed") << compat::ErrorKind::Failed << 1 << QStringLiteral("Operation failed");
}

void ConsoleCommandExecutorTests::failurePresentationUsesStableEnglishAndExitCodes() {
  QFETCH(compat::ErrorKind, kind);
  QFETCH(int, exitCode);
  QFETCH(QString, summary);
  QCOMPARE(app::consoleFailureExitCode(kind), exitCode);
  QCOMPARE(QString::fromStdString(std::string(app::consoleFailureSummary(kind))), summary);
}

void ConsoleCommandExecutorTests::invalidCommandsCannotReachTheBackendOrResolver() {
  const auto backend = std::make_shared<Fake>(initialState());
  const auto system = simulation::makeSimulatedUwf(backend);
  backend->clearTrace();
  Environment environment;
  for (const auto& input : {QStringList{"registry", "commit", registryKey}, QStringList{"file", "commit"}, QStringList{"overlay", "set-size", "4294967296"},
                            QStringList{"filter", "enable", "extra"}}) {
    const auto result = app::executeConsoleCommand(parsed(input), *system, environment);
    QCOMPARE(result.exitCode, 87);
    QVERIFY(result.failure && !result.failure->publicReason.empty());
    QVERIFY(!result.reads.interrupted);
    QCOMPARE(result.reads.succeeded, std::size_t{0});
    QCOMPARE(result.reads.failed, std::size_t{0});
  }
  for (const auto kind : {app::UwfmgrKind::OverlaySetType, app::UwfmgrKind::OverlaySetPersistent, app::UwfmgrKind::OverlayResetPersistentState}) {
    app::UwfmgrCommand command;
    command.kind = kind;
    command.args = {"unknown"};
    QCOMPARE(app::executeConsoleCommand(command, *system, environment).exitCode, 87);
  }
  QVERIFY(backend->trace().empty());
  QVERIFY(environment.volumeOperands.empty());
  QVERIFY(environment.fileOperands.empty());
}
void ConsoleCommandExecutorTests::bareVolumeSelectorsDoNotBecomeRootWriteIntents() {
  for (const auto* verb : {"add-exclusion", "commit", "commit-delete"}) {
    const auto backend = std::make_shared<Fake>(initialState());
    const auto system = simulation::makeSimulatedUwf(backend);
    const auto before = backend->snapshot();
    Environment environment;
    const auto result = app::executeConsoleCommand(parsed({"file", QString::fromLatin1(verb), "C:"}), *system, environment);
    QVERIFY(result.failure.has_value());
    QCOMPARE(result.failure->primary.kind, compat::ErrorKind::InvalidArgument);
    QCOMPARE(result.effect, compat::Effect::None);
    QVERIFY(result.failure->publicReason.empty());
    QVERIFY(backend->snapshot() == before);
  }
}

void ConsoleCommandExecutorTests::targetedReportsUseAuthoritativeSessionInventory_data() {
  QTest::addColumn<bool>("files");
  QTest::addColumn<bool>("guid");
  QTest::addColumn<int>("presence");
  for (const bool files : {false, true})
    for (const bool guid : {false, true})
      for (const int presence : {0, 1, 2, 3})
        QTest::newRow(qPrintable(QStringLiteral("%1-%2-current%3-next%4")
                                     .arg(files ? "files" : "volume", guid ? "guid" : "physical-letter")
                                     .arg((presence & 1) != 0)
                                     .arg((presence & 2) != 0)))
            << files << guid << presence;
}

void ConsoleCommandExecutorTests::targetedReportsUseAuthoritativeSessionInventory() {
  QFETCH(bool, files);
  QFETCH(bool, guid);
  QFETCH(int, presence);
  auto state = initialState();
  state.current.volumes.clear();
  state.next.volumes.clear();
  if ((presence & 1) != 0)
    state.current.volumes[volumeId] = {.volume = {volumeId, "C:", true, false, true}, .fileExclusions = {"\\Current\\", "\\Current\\"}, .swapfileSize = 7};
  if ((presence & 2) != 0) state.next.volumes[volumeId] = {.volume = {volumeId, "D:", false, true, false}, .fileExclusions = {"\\Next"}, .swapfileSize = 1};
  for (auto* configuration : {&state.current, &state.next})
    configuration->volumes[otherVolumeId] = {.volume = {otherVolumeId, "E:", true, false, {}}, .fileExclusions = {"\\Unrelated"}};
  const auto backend = std::make_shared<Fake>(state);
  const auto system = simulation::makeSimulatedUwf(backend);
  backend->clearTrace();
  const auto before = backend->snapshot();
  Environment environment;
  environment.resolvedDriveLetter = guid ? "" : "Z:";
  const auto operand = guid ? QString::fromStdString(compat::volumePath(volumeId)) : QStringLiteral("Z:");
  const auto result = app::executeConsoleCommand(parsed({files ? "file" : "volume", files ? "get-exclusions" : "get-config", operand}), *system, environment);
  QCOMPARE(result.exitCode, presence == 0 ? 1168 : 0);
  QCOMPARE(result.failure.has_value(), presence == 0);
  QVERIFY(!result.reads.interrupted);
  if (result.failure) QCOMPARE(result.failure->primary.kind, compat::ErrorKind::NotFound);
  const auto trace = backend->trace();
  const int expectedDirectLookups = ((presence & 1) != 0 ? 1 : 0) + ((presence & 2) != 0 ? 1 : 0);
  QCOMPARE(std::ranges::count_if(trace, [](const auto& entry) { return std::holds_alternative<compat::GetVolume>(entry.request); }), expectedDirectLookups);
  QCOMPARE(std::ranges::count_if(trace, [](const auto& entry) { return std::holds_alternative<compat::GetVolumes>(entry.request); }), 0);
  QVERIFY(std::ranges::none_of(trace, [](const auto& entry) { return compat::isWrite(entry.request); }));
  for (const auto session : {compat::Session::Current, compat::Session::Next}) {
    const bool current = session == compat::Session::Current;
    const bool present = (presence & (current ? 1 : 2)) != 0;
    const std::string scope = current ? "Current" : "Next";
    QCOMPARE(sessionStatus(result, scope, "Not configured"), !present);
    if (!present) {
      QVERIFY(std::ranges::none_of(trace, [&](const auto& entry) {
        if (const auto* request = std::get_if<compat::GetFileExclusions>(&entry.request)) return request->volume == volumeId && request->session == session;
        if (const auto* request = std::get_if<compat::GetSwapfileSize>(&entry.request)) return request->volume == volumeId && request->session == session;
        if (const auto* request = std::get_if<compat::GetVolumeProperty>(&entry.request)) return request->volume == volumeId && request->session == session;
        return false;
      }));
      continue;
    }
    const auto all = app::executeConsoleCommand(parsed({files ? "file" : "volume", files ? "get-exclusions" : "get-config", "all"}), *system, environment);
    QVERIFY(!all.failure);
    const auto* targetedSession = findSection(result, scope + " session");
    const auto* completeSession = findSection(all, scope + " session");
    QVERIFY(targetedSession);
    QVERIFY(completeSession);
    const auto* target = findSection(targetedSession->children, current ? "C:" : "D:");
    const auto* complete = findSection(completeSession->children, current ? "C:" : "D:");
    QVERIFY(target);
    QVERIFY(complete);
    QCOMPARE(fields(*target), fields(*complete));
    QCOMPARE(target->items, complete->items);
    QVERIFY(fieldEquals(*target, "Volume GUID", compat::volumePath(volumeId)));
    if (!files) {
      QVERIFY(fieldEquals(*target, "Drive letter", current ? "C:" : "D:"));
      QVERIFY(fieldEquals(*target, "Binding", current ? "Volume identity" : "Drive letter"));
      QVERIFY(fieldEquals(*target, "Commit pending", current ? "Enabled" : "Disabled"));
      QVERIFY(fieldEquals(*target, "Swapfile host", current ? "Unknown (7)" : "Yes"));
      const auto* exclusions = findSection(target->children, "File exclusions");
      const auto* allExclusions = findSection(complete->children, "File exclusions");
      QVERIFY(exclusions);
      QVERIFY(allExclusions);
      QCOMPARE(exclusions->items, allExclusions->items);
      QCOMPARE(exclusions->items, current ? std::vector<std::string>({"\\Current\\", "\\Current\\"}) : std::vector<std::string>{"\\Next"});
      QVERIFY(!findField(*exclusions, "Volume GUID"));
    }
  }
  QCOMPARE(backend->snapshot(), before);
  QCOMPARE(result.effect, compat::Effect::None);
}

void ConsoleCommandExecutorTests::targetInventoryAndDetailErrorsNeverBecomeAbsence_data() {
  QTest::addColumn<bool>("files");
  QTest::addColumn<int>("failurePhase");
  QTest::addColumn<compat::ErrorKind>("failureKind");
  for (const bool files : {false, true})
    for (const int phase : {0, 1, 2}) {
      if (files && phase == 2) continue;
      // Phase 0 queries GetVolume directly, where clean NotFound is authoritative absence;
      // non-absence lookup errors (AccessDenied/Unavailable) and detail errors (including
      // NotFound on exclusions/swapfile after GetVolume succeeded) must never become absence.
      const auto kinds = phase == 0 ? std::array{compat::ErrorKind::AccessDenied, compat::ErrorKind::Unavailable}
                                    : std::array{compat::ErrorKind::AccessDenied, compat::ErrorKind::NotFound};
      for (const auto kind : kinds)
        QTest::newRow(qPrintable(QStringLiteral("%1-phase%2-%3")
                                     .arg(files ? "files" : "volume")
                                     .arg(phase)
                                     .arg(kind == compat::ErrorKind::NotFound      ? "missing"
                                          : kind == compat::ErrorKind::Unavailable ? "unavailable"
                                                                                   : "denied")))
            << files << phase << kind;
    }
}

void ConsoleCommandExecutorTests::targetInventoryAndDetailErrorsNeverBecomeAbsence() {
  QFETCH(bool, files);
  QFETCH(int, failurePhase);
  QFETCH(compat::ErrorKind, failureKind);
  const auto backend = std::make_shared<Fake>(initialState());
  const auto system = simulation::makeSimulatedUwf(backend);
  backend->clearTrace();
  const compat::Request failed = failurePhase == 0   ? compat::Request{compat::GetVolume{volumeId, compat::Session::Current}}
                                 : failurePhase == 1 ? compat::Request{compat::GetFileExclusions{volumeId, compat::Session::Current}}
                                                     : compat::Request{compat::GetSwapfileSize{volumeId, compat::Session::Current}};
  backend->inject({.request = failed, .operation = {}, .kind = failureKind, .message = "Original scope/detail read failure", .code = 5});
  Environment environment;
  const auto before = backend->snapshot();
  const auto result = app::executeConsoleCommand(parsed({files ? "file" : "volume", files ? "get-exclusions" : "get-config", "C:"}), *system, environment);
  QCOMPARE(result.exitCode, failureKind == compat::ErrorKind::NotFound ? 1168 : failureKind == compat::ErrorKind::Unavailable ? 1722 : 5);
  QVERIFY(result.failure.has_value());
  QCOMPARE(result.failure->primary.kind, failureKind);
  QCOMPARE(result.failure->primary.message, std::string("Original scope/detail read failure"));
  QVERIFY(!sessionStatus(result, "Current", "Not configured"));
  QVERIFY(!sessionStatus(result, "Next", "Not configured"));
  const auto* nextSession = findSection(result, "Next session");
  QVERIFY(nextSession);
  QVERIFY(findSection(nextSession->children, "C:"));
  if (failurePhase == 0) {
    const auto trace = backend->trace();
    QVERIFY(std::ranges::none_of(trace, [](const auto& entry) {
      if (const auto* request = std::get_if<compat::GetFileExclusions>(&entry.request)) return request->session == compat::Session::Current;
      if (const auto* request = std::get_if<compat::GetSwapfileSize>(&entry.request)) return request->session == compat::Session::Current;
      return false;
    }));
  }
  QCOMPARE(result.effect, compat::Effect::None);
  QCOMPARE(backend->snapshot(), before);
}

void ConsoleCommandExecutorTests::cancellationBetweenTargetInventoryAndDetailsStopsReads() {
  class CancelAfterInventory final : public uwf::test::RequestOnlyUwf {
   public:
    Fake backend{initialState()};
    mutable std::stop_source stop;
    compat::Capability probeImpl(const compat::Request& request) const override { return backend.probe(request); }
    compat::Response dispatch(const compat::Request& request, const compat::Context& context) const override {
      auto response = backend.execute(request, context);
      if (std::holds_alternative<compat::GetVolume>(request)) stop.request_stop();
      return response;
    }
  };
  for (const bool files : {false, true}) {
    CancelAfterInventory system;
    Environment environment;
    const auto result = app::executeConsoleCommand(parsed({files ? "file" : "volume", files ? "get-exclusions" : "get-config", "C:"}), system, environment,
                                                   {system.stop.get_token()});
    QCOMPARE(result.exitCode, 1223);
    QCOMPARE(system.backend.trace().size(), std::size_t{1});
    QVERIFY(!sessionStatus(result, "Current", "Not configured"));
    QVERIFY(!sessionStatus(result, "Next", "Not configured"));
    QCOMPARE(result.effect, compat::Effect::None);
  }
}

void ConsoleCommandExecutorTests::usageDistinguishesInactiveZeroAndFailedObservations_data() {
  QTest::addColumn<bool>("available");
  QTest::addColumn<int>("observation");
  for (const bool available : {false, true})
    for (const int observation : {0, 1, 2, 3, 4})
      QTest::newRow(qPrintable(QStringLiteral("%1-observation%2").arg(available ? "available" : "consumption").arg(observation))) << available << observation;
}

void ConsoleCommandExecutorTests::usageDistinguishesInactiveZeroAndFailedObservations() {
  QFETCH(bool, available);
  QFETCH(int, observation);
  auto state = initialState(observation == 0 ? 0 : 5);
  const auto capacity = state.current.maximumOverlaySize;
  const auto zeroUsage = available ? compat::OverlayUsage{capacity, 0} : compat::OverlayUsage{0, capacity};
  state.runtime.diagnostics.usageOverride = observation == 1 ? zeroUsage : compat::OverlayUsage{7, 93};
  const auto backend = std::make_shared<Fake>(state);
  const auto system = simulation::makeSimulatedUwf(backend);
  backend->clearTrace();
  if (observation == 3 || observation == 4)
    backend->inject({.request = observation == 3 ? compat::Request{compat::GetBoolean{compat::BooleanProperty::FilterEnabled, compat::Session::Current}}
                                                 : compat::Request{compat::GetOverlayUsage{}},
                     .operation = {},
                     .kind = compat::ErrorKind::AccessDenied,
                     .message = "Original usage observation failure",
                     .code = 5});
  Environment environment;
  const auto result = app::executeConsoleCommand(parsed({"overlay", available ? "get-availablespace" : "get-consumption"}), *system, environment);
  const auto trace = backend->trace();
  QVERIFY(!trace.empty());
  QCOMPARE(trace.front().request, (compat::Request{compat::GetBoolean{compat::BooleanProperty::FilterEnabled, compat::Session::Current}}));
  const auto usageCalls = std::ranges::count_if(trace, [](const auto& entry) { return std::holds_alternative<compat::GetOverlayUsage>(entry.request); });
  QCOMPARE(usageCalls, observation == 0 || observation == 3 ? 0 : 1);
  if (observation == 2) {
    // Normal positive usage samples must not prefetch extra management queries.
    QCOMPARE(trace.size(), std::size_t{2});
    QCOMPARE(trace.back().request, compat::Request{compat::GetOverlayUsage{}});
  }
  const auto label = available ? "Available space (MB)" : "Consumption (MB)";
  if (observation >= 3) {
    QCOMPARE(result.exitCode, 5);
    QVERIFY(result.failure.has_value());
    QCOMPARE(result.failure->primary.message, std::string("Original usage observation failure"));
    QVERIFY(!fieldEquals(result, "Overlay - Current", label, "Not applicable (UWF is disabled)"));
    QVERIFY(!fieldEquals(result, "Overlay - Current", label, "0"));
  } else {
    QVERIFY(!result.failure);
    QCOMPARE(result.exitCode, 0);
    const auto expected = observation == 0 ? "Not applicable (UWF is disabled)" : observation == 1 ? "0" : available ? "93" : "7";
    QVERIFY(fieldEquals(result, "Overlay - Current", label, expected));
  }
  QCOMPARE(result.effect, compat::Effect::None);
  QVERIFY(std::ranges::none_of(trace, [](const auto& entry) { return compat::isWrite(entry.request); }));
}

void ConsoleCommandExecutorTests::unconfirmedEmptyUsageIsReportedAsUnavailable_data() {
  QTest::addColumn<bool>("available");
  QTest::newRow("consumption") << false;
  QTest::newRow("available") << true;
}

void ConsoleCommandExecutorTests::unconfirmedEmptyUsageIsReportedAsUnavailable() {
  QFETCH(bool, available);
  auto state = initialState(5);
  state.runtime.diagnostics.usageOverride = compat::OverlayUsage{0, 0};
  const auto backend = std::make_shared<Fake>(state);
  const auto system = simulation::makeSimulatedUwf(backend);
  backend->clearTrace();
  Environment environment;
  const auto result = app::executeConsoleCommand(parsed({"overlay", available ? "get-availablespace" : "get-consumption"}), *system, environment);
  QVERIFY(result.failure);
  QCOMPARE(result.failure->primary.kind, compat::ErrorKind::Unavailable);
  QCOMPARE(result.exitCode, app::consoleFailureExitCode(compat::ErrorKind::Unavailable));
  QVERIFY(fieldFails(result, "Overlay - Current", "Overlay usage", compat::ErrorKind::Unavailable));
  const auto label = available ? "Available space (MB)" : "Consumption (MB)";
  QVERIFY(!fieldEquals(result, "Overlay - Current", label, "0"));
  QVERIFY(!fieldEquals(result, "Overlay - Current", label, "Not applicable (UWF is disabled)"));
  const auto trace = backend->trace();
  QCOMPARE(std::ranges::count_if(trace, [](const auto& entry) { return std::holds_alternative<compat::GetOverlayUsage>(entry.request); }), 1);
  QCOMPARE(result.effect, compat::Effect::None);
  QVERIFY(std::ranges::none_of(trace, [](const auto& entry) { return compat::isWrite(entry.request); }));
}

void ConsoleCommandExecutorTests::overlayReportsKeepScopeUnitsAndRuntimePolicy_data() {
  QTest::addColumn<int>("selection");
  QTest::addColumn<int>("filterState");
  QTest::addColumn<bool>("unknownPolicy");
  for (const int selection : {0, 1, 2})
    for (const int filter : {0, 1, 2})
      for (const bool unknown : {false, true})
        QTest::newRow(qPrintable(QStringLiteral("scope%1-filter%2-policy%3").arg(selection).arg(filter).arg(unknown ? "unknown" : "known")))
            << selection << filter << unknown;
}

void ConsoleCommandExecutorTests::overlayReportsKeepScopeUnitsAndRuntimePolicy() {
  QFETCH(int, selection);
  QFETCH(int, filterState);
  QFETCH(bool, unknownPolicy);
  auto state = initialState(filterState == 0 ? 0 : 5);
  state.current.overlayType = static_cast<std::uint32_t>(core::OverlayType::Disk);
  state.current.maximumOverlaySize = 1024;
  state.current.warningThreshold = 64;
  state.current.criticalThreshold = 128;
  state.current.overlayFlags = compat::flags::passthrough | compat::flags::persistent;
  state.next.filterEnabled = false;
  state.next.overlayType = static_cast<std::uint32_t>(core::OverlayType::RAM);
  state.next.maximumOverlaySize = 2048;
  state.next.warningThreshold = 777;
  state.next.criticalThreshold = 999;
  state.next.overlayFlags = compat::flags::persistent | compat::flags::readOnlyMedia;
  state.runtime.reset.state = unknownPolicy ? 7U : 255U;
  state.next.resetPersistentStateSavedMode = unknownPolicy ? 9U : 2U;
  const auto backend = std::make_shared<Fake>(state);
  const auto system = simulation::makeSimulatedUwf(backend);
  backend->clearTrace();
  if (filterState == 2)
    backend->inject({.request = compat::GetBoolean{compat::BooleanProperty::FilterEnabled, compat::Session::Current},
                     .operation = {},
                     .kind = compat::ErrorKind::AccessDenied,
                     .message = "Current filter observation is unavailable",
                     .code = 5});
  Environment environment;
  QStringList arguments{"overlay", "get-config"};
  if (selection != 0) arguments.append(selection == 1 ? "current" : "next");
  const auto result = app::executeConsoleCommand(parsed(arguments), *system, environment);
  const bool current = selection != 2;
  const bool next = selection != 1;
  QCOMPARE(result.failure.has_value(), current && filterState == 2);
  QCOMPARE(result.exitCode, current && filterState == 2 ? 5 : 0);
  QCOMPARE(result.title, std::string("Overlay configuration"));
  QCOMPARE(findSection(result, "Current session") != nullptr, current);
  QCOMPARE(findSection(result, "Next session") != nullptr, next);
  if (current) {
    QVERIFY(fieldEquals(result, "Current session", "Overlay type", "Disk"));
    QVERIFY(fieldEquals(result, "Current session", "Maximum size", "1024 MB"));
    QVERIFY(fieldEquals(result, "Current session", "Warning threshold", "64 MB"));
    QVERIFY(fieldEquals(result, "Current session", "Critical threshold", "128 MB"));
    QVERIFY(fieldEquals(result, "Current session", "Free-space passthrough", "Enabled"));
    QVERIFY(fieldEquals(result, "Current session", "Persistent overlay", "Enabled"));
    if (filterState == 1)
      QVERIFY(fieldEquals(result, "Current session", "Reset on next boot", unknownPolicy ? "Unknown (7)" : "Use saved mode"));
    else if (filterState == 0)
      QVERIFY(fieldEquals(result, "Current session", "Reset on next boot", "Not applicable (UWF is disabled)"));
    else
      QVERIFY(!fieldEquals(result, "Current session", "Reset on next boot", "Not applicable (UWF is disabled)"));
  }
  if (next) {
    QVERIFY(fieldEquals(result, "Next session", "UWF filter", "Disabled"));
    QVERIFY(fieldEquals(result, "Next session", "Overlay type", "RAM"));
    QVERIFY(fieldEquals(result, "Next session", "Maximum size", "2048 MB"));
    QVERIFY(fieldEquals(result, "Next session", "Read-only media mode", "Enabled"));
    QVERIFY(fieldEquals(result, "Next session", "Reset on next boot", filterState == 0 ? "Preserve" : unknownPolicy ? "Unknown (7)" : "Use saved mode"));
    QVERIFY(fieldEquals(result, "Next session", "Default reset policy", unknownPolicy ? "Unknown (9)" : "Commit"));
    QVERIFY(!fieldEquals(result, "Next session", "Warning threshold", "64 MB"));
    QVERIFY(!fieldEquals(result, "Next session", "Critical threshold", "128 MB"));
    QVERIFY(std::ranges::find(result.notes, "Changes to next-session configuration take effect after restarting Windows.") != result.notes.end());
  }
  const auto trace = backend->trace();
  const auto count = [&](const compat::NumberProperty property) {
    return std::ranges::count_if(trace, [&](const auto& entry) {
      const auto* request = std::get_if<compat::GetNumber>(&entry.request);
      return request && request->property == property;
    });
  };
  QCOMPARE(count(compat::NumberProperty::WarningThreshold), current ? 1 : 0);
  QCOMPARE(count(compat::NumberProperty::CriticalThreshold), current ? 1 : 0);
  QCOMPARE(count(compat::NumberProperty::ResetPersistentState), next || (current && filterState == 1) ? 1 : 0);
  QCOMPARE(count(compat::NumberProperty::ResetPersistentStateSavedMode), next ? 1 : 0);
  QCOMPARE(result.effect, compat::Effect::None);
}

void ConsoleCommandExecutorTests::fullReportReusesFailedFilterObservation() {
  class FilterReadFailure final : public uwf::test::RequestOnlyUwf {
   public:
    Fake backend{initialState(3)};
    mutable int filterReads = 0;
    compat::Capability probeImpl(const compat::Request& request) const override { return backend.probe(request); }
    compat::Response dispatch(const compat::Request& request, const compat::Context& context) const override {
      if (request == compat::Request{compat::GetBoolean{compat::BooleanProperty::FilterEnabled, compat::Session::Current}}) {
        ++filterReads;
        return compat::Response::fail(compat::ErrorKind::AccessDenied, "Original filter observation failure");
      }
      return backend.execute(request, context);
    }
  } system;
  Environment environment;
  const auto result = app::executeConsoleCommand(parsed({"get-config", "current"}), system, environment);
  QCOMPARE(result.exitCode, 5);
  QCOMPARE(system.filterReads, 1);
  QVERIFY(fieldFails(result, "Current session", "UWF filter", compat::ErrorKind::AccessDenied));
  const auto* overlay = findSection(result, "Overlay");
  QVERIFY(overlay);
  QVERIFY(!findField(*overlay, "UWF filter"));
  QVERIFY(!fieldEquals(*overlay, "Reset on next boot", "Not applicable (UWF is disabled)"));
  QCOMPARE(result.reads.failed, std::size_t{1});
  QVERIFY(result.failure);
  QCOMPARE(result.failure->details.size(), std::size_t{1});
  QCOMPARE(result.failure->details.front().operation, std::string("GetFilterEnabled"));
  const auto trace = system.backend.trace();
  QVERIFY(std::ranges::none_of(trace, [](const auto& entry) {
    const auto* number = std::get_if<compat::GetNumber>(&entry.request);
    return number && number->property == compat::NumberProperty::ResetPersistentState;
  }));
  QCOMPARE(result.effect, compat::Effect::None);
}

void ConsoleCommandExecutorTests::overlayReportsPreserveOpaqueOptionsWithoutRawFlagNoise() {
  struct Options {
    std::uint32_t additional;
    const char* display;
  };
  for (const auto& options : {Options{0, ""}, Options{8, "0x00000008"}, Options{0x80000000U, "0x80000000"}})
    for (const bool next : {false, true}) {
      auto state = initialState();
      (next ? state.next : state.current).overlayFlags = compat::flags::passthrough | compat::flags::readOnlyMedia | options.additional;
      const auto backend = std::make_shared<Fake>(state);
      const auto system = simulation::makeSimulatedUwf(backend);
      Environment environment;
      const auto result = app::executeConsoleCommand(parsed({"overlay", "get-config", next ? "next" : "current"}), *system, environment);
      QVERIFY(!result.failure);
      const auto title = next ? "Next session" : "Current session";
      const auto* section = findSection(result, title);
      QVERIFY(section);
      QVERIFY(std::ranges::none_of(section->fields, [](const auto& field) { return field.name == "Flags"; }));
      const auto additional = std::ranges::find(section->fields, std::string("Additional flags"), &app::ConsoleField::name);
      QCOMPARE(additional != section->fields.end(), options.additional != 0);
      if (additional != section->fields.end()) QCOMPARE(additional->value, std::string(options.display));
      QVERIFY(fieldEquals(result, title, "Free-space passthrough", "Enabled"));
      QVERIFY(fieldEquals(result, title, "Read-only media mode", "Enabled"));
    }
}

void ConsoleCommandExecutorTests::readFailuresRemainIndependentAndCountsTrackRequests_data() {
  QTest::addColumn<int>("failureMask");
  QTest::newRow("complete") << 0;
  QTest::newRow("size-failed") << 1;
  QTest::newRow("options-failed") << 2;
  QTest::newRow("independent-size-and-options-failures") << 3;
  QTest::newRow("canceled-receipt-without-interruption") << 4;
}

void ConsoleCommandExecutorTests::readFailuresRemainIndependentAndCountsTrackRequests() {
  QFETCH(int, failureMask);
  class ReadFailures final : public uwf::test::RequestOnlyUwf {
   public:
    Fake backend{initialState()};
    int mask = 0;
    mutable std::vector<compat::Request> requests;
    compat::Capability probeImpl(const compat::Request& request) const override { return backend.probe(request); }
    compat::Response dispatch(const compat::Request& request, const compat::Context& context) const override {
      requests.push_back(request);
      if (((mask & 1) != 0 || mask == 4) && request == compat::Request{compat::GetNumber{compat::NumberProperty::MaximumOverlaySize, compat::Session::Current}})
        return compat::Response::fail(mask == 4 ? compat::ErrorKind::Canceled : compat::ErrorKind::AccessDenied, "Original size failure", compat::Effect::None,
                                      {{"WMI", "ReadMaximumSize", mask == 4 ? 0x800704C7 : 0x80070005, "Untranslated native size detail"}});
      if ((mask & 2) != 0 && request == compat::Request{compat::GetNumber{compat::NumberProperty::OverlayFlags, compat::Session::Current}}) {
        auto response = compat::Response::fail(compat::ErrorKind::Failed, "Original option failure", compat::Effect::None,
                                               {{"CSP", "ReadOverlayFlags", 0x8000FFFF, "<provider-error>Original XML detail</provider-error>"}});
        response.warnings = {"Original provider warning"};
        return response;
      }
      return backend.execute(request, context);
    }
  } system;
  system.mask = failureMask;
  Environment environment;
  const auto result = app::executeConsoleCommand(parsed({"overlay", "get-config", "current"}), system, environment);
  const std::vector<compat::Request> expected{compat::GetBoolean{compat::BooleanProperty::FilterEnabled, compat::Session::Current},
                                              compat::GetNumber{compat::NumberProperty::OverlayType, compat::Session::Current},
                                              compat::GetNumber{compat::NumberProperty::MaximumOverlaySize, compat::Session::Current},
                                              compat::GetNumber{compat::NumberProperty::OverlayFlags, compat::Session::Current},
                                              compat::GetNumber{compat::NumberProperty::WarningThreshold, compat::Session::Current},
                                              compat::GetNumber{compat::NumberProperty::CriticalThreshold, compat::Session::Current}};
  QCOMPARE(system.requests, expected);
  const bool sizeFailed = (failureMask & 1) != 0 || failureMask == 4;
  const auto failures = static_cast<std::size_t>(sizeFailed) + static_cast<std::size_t>((failureMask & 2) != 0);
  QCOMPARE(result.reads.failed, failures);
  QCOMPARE(result.reads.succeeded, expected.size() - failures);
  QCOMPARE(result.failure.has_value(), failureMask != 0);
  QCOMPARE(result.failure ? result.failure->details.size() : std::size_t{0}, failures);
  QCOMPARE(result.exitCode, failureMask == 4 ? 1223 : (failureMask & 1) != 0 ? 5 : (failureMask & 2) != 0 ? 1 : 0);
  QVERIFY(!result.reads.interrupted);
  QCOMPARE(result.effect, compat::Effect::None);
  QVERIFY(!result.failure || result.failure->publicReason.empty());
  QCOMPARE(result.warnings, (failureMask & 2) != 0 ? std::vector<std::string>{"Original provider warning"} : std::vector<std::string>{});
  std::size_t index = 0;
  if (sizeFailed) {
    const auto& failure = result.failure->details[index++];
    QCOMPARE(failure.operation, std::string("GetMaximumOverlaySize"));
    QCOMPARE(failure.failure.message, std::string("Original size failure"));
    QCOMPARE(failure.failure.diagnostics.size(), std::size_t{1});
    QCOMPARE(failure.failure.diagnostics.front().backend, std::string("WMI"));
    QCOMPARE(failure.failure.diagnostics.front().operation, std::string("ReadMaximumSize"));
    QCOMPARE(failure.failure.diagnostics.front().code, failureMask == 4 ? std::int64_t{0x800704C7} : std::int64_t{0x80070005});
    QCOMPARE(failure.failure.diagnostics.front().detail, std::string("Untranslated native size detail"));
    QVERIFY(fieldFails(result, "Current session", "Maximum size", failureMask == 4 ? compat::ErrorKind::Canceled : compat::ErrorKind::AccessDenied));
  }
  if ((failureMask & 2) != 0) {
    const auto& failure = result.failure->details[index++];
    QCOMPARE(failure.operation, std::string("GetOverlayFlags"));
    QCOMPARE(failure.failure.message, std::string("Original option failure"));
    QCOMPARE(failure.failure.diagnostics.size(), std::size_t{1});
    QCOMPARE(failure.failure.diagnostics.front().backend, std::string("CSP"));
    QCOMPARE(failure.failure.diagnostics.front().operation, std::string("ReadOverlayFlags"));
    QCOMPARE(failure.failure.diagnostics.front().code, std::int64_t{0x8000FFFF});
    QCOMPARE(failure.failure.diagnostics.front().detail, std::string("<provider-error>Original XML detail</provider-error>"));
    QVERIFY(fieldFails(result, "Current session", "Overlay options", compat::ErrorKind::Failed));
  }
  QCOMPARE(index, failures);
  if (result.failure) {
    for (const auto& failure : result.failure->details) {
      QCOMPARE(failure.failure.effect, compat::Effect::None);
      for (const auto& diagnostic : failure.failure.diagnostics) {
        QVERIFY(!diagnostic.backend.empty());
        QVERIFY(diagnostic.operation != "ConsoleCommand");
        QVERIFY(diagnostic.code != 0);
      }
    }
    // The primary failure keeps only its original diagnostics. Later failures
    // remain independent rather than being packed into an anonymous record.
    QCOMPARE(result.failure->primary.diagnostics.size(), std::size_t{1});
    QCOMPARE(result.failure->primary.message, result.failure->details.front().failure.message);
    QCOMPARE(result.failure->primary.diagnostics.front().detail, result.failure->details.front().failure.diagnostics.front().detail);
  }
  QVERIFY(fieldEquals(result, "Current session", "UWF filter", "Disabled"));
  QVERIFY(fieldEquals(result, "Current session", "Warning threshold", "512 MB"));
  QVERIFY(fieldEquals(result, "Current session", "Critical threshold", "768 MB"));
}

void ConsoleCommandExecutorTests::fullReportsGroupSessionsAndKeepEveryCollectionEntry_data() {
  QTest::addColumn<int>("selection");
  QTest::newRow("both") << 0;
  QTest::newRow("current") << 1;
  QTest::newRow("next") << 2;
}

void ConsoleCommandExecutorTests::fullReportsGroupSessionsAndKeepEveryCollectionEntry() {
  QFETCH(int, selection);
  auto state = initialState(5);
  state.current.volumes.at(volumeId).fileExclusions = {"\\Current\\", "\\Current\\"};
  state.next.volumes.at(volumeId).volume.driveLetter = "D:";
  state.next.volumes.at(volumeId).volume.bindByDriveLetter = true;
  state.next.volumes.at(volumeId).fileExclusions = {"\\Next"};
  state.current.volumes[otherVolumeId] = {.volume = {otherVolumeId, {}, false, false, {}}, .fileExclusions = {}};
  state.next.volumes[otherVolumeId] = state.current.volumes.at(otherVolumeId);
  state.current.registryExclusions = {"HKLM\\SOFTWARE\\Current"};
  state.next.registryExclusions = {"HKLM\\SOFTWARE\\Next"};
  state.next.servicingEnabled = true;
  const auto backend = std::make_shared<Fake>(state);
  const auto system = simulation::makeSimulatedUwf(backend);
  backend->clearTrace();
  const auto before = backend->snapshot();
  Environment environment;
  QStringList arguments{"get-config"};
  if (selection != 0) arguments.append(selection == 1 ? "current" : "next");
  const auto result = app::executeConsoleCommand(parsed(arguments), *system, environment);
  QVERIFY2(!result.failure, result.failure ? result.failure->primary.message.c_str() : "");
  QCOMPARE(result.title, std::string("UWF configuration"));
  QCOMPARE(result.sections.size(), selection == 0 ? std::size_t{3} : std::size_t{2});
  QCOMPARE(result.sections.front().title, std::string("Runtime"));
  QCOMPARE(result.sections.front().fields.size(), std::size_t{3});
  const auto trace = backend->trace();
  QCOMPARE(result.reads.succeeded, trace.size());
  QCOMPARE(result.reads.failed, std::size_t{0});
  QVERIFY(!result.failure);
  for (const auto session : {compat::Session::Current, compat::Session::Next}) {
    const bool current = session == compat::Session::Current;
    const bool included = selection == 0 || current == (selection == 1);
    const auto* group = findSection(result, current ? "Current session" : "Next session");
    QCOMPARE(group != nullptr, included);
    const auto filterReads = std::ranges::count_if(
        trace, [session](const auto& entry) { return entry.request == compat::Request{compat::GetBoolean{compat::BooleanProperty::FilterEnabled, session}}; });
    QCOMPARE(filterReads, included ? 1 : 0);
    if (!included) continue;
    QCOMPARE(group->fields.size(), std::size_t{2});
    QVERIFY(fieldEquals(*group, "UWF filter", "Enabled"));
    QVERIFY(fieldEquals(*group, "Servicing", current ? "Disabled" : "Enabled"));
    QCOMPARE(group->children.size(), std::size_t{3});
    QCOMPARE(group->children[0].title, std::string("Overlay"));
    QCOMPARE(group->children[1].title, std::string("Volumes"));
    QCOMPARE(group->children[2].title, std::string("Registry exclusions"));
    const auto& overlay = group->children[0];
    QVERIFY(!findField(overlay, "UWF filter"));
    QCOMPARE(findField(overlay, "Warning threshold") != nullptr, current);
    const auto& volumes = group->children[1];
    QVERIFY(fieldEquals(volumes, "Count", "2"));
    QCOMPARE(volumes.children.size(), std::size_t{2});
    const auto* volume = findSection(volumes.children, current ? "C:" : "D:");
    QVERIFY(volume);
    QVERIFY(fieldEquals(*volume, "Volume GUID", compat::volumePath(volumeId)));
    QVERIFY(fieldEquals(*volume, "Drive letter", current ? "C:" : "D:"));
    QVERIFY(fieldEquals(*volume, "Binding", current ? "Volume identity" : "Drive letter"));
    const auto* exclusions = findSection(volume->children, "File exclusions");
    QVERIFY(exclusions);
    QVERIFY(fieldEquals(*exclusions, "Count", current ? "2" : "1"));
    QCOMPARE(exclusions->items, current ? std::vector<std::string>({"\\Current\\", "\\Current\\"}) : std::vector<std::string>{"\\Next"});
    QVERIFY(!findField(*exclusions, "Volume GUID"));
    const auto* letterless = findSection(volumes.children, compat::volumePath(otherVolumeId));
    QVERIFY(letterless);
    QVERIFY(fieldEquals(*letterless, "Volume GUID", compat::volumePath(otherVolumeId)));
    QVERIFY(fieldEquals(*letterless, "Drive letter", "(none reported)"));
    const auto* empty = findSection(letterless->children, "File exclusions");
    QVERIFY(empty);
    QVERIFY(fieldEquals(*empty, "Count", "0"));
    QVERIFY(empty->items.empty());
    const auto& registry = group->children[2];
    QVERIFY(fieldEquals(registry, "Count", "1"));
    QCOMPARE(registry.items, current ? state.current.registryExclusions : state.next.registryExclusions);
  }
  QCOMPARE(result.effect, compat::Effect::None);
  QCOMPARE(backend->snapshot(), before);
}

void ConsoleCommandExecutorTests::swapfileHostMeaningIsSharedAcrossReports_data() {
  QTest::addColumn<int>("report");
  QTest::addColumn<bool>("current");
  QTest::addColumn<int>("observation");
  constexpr std::array reports{"target-volume", "all-volumes", "full-configuration"};
  constexpr std::array observations{"zero", "one", "unknown", "read-failed"};
  for (std::size_t report = 0; report < reports.size(); ++report)
    for (const bool current : {false, true})
      for (std::size_t observation = 0; observation < observations.size(); ++observation)
        QTest::newRow(qPrintable(
            QStringLiteral("%1/%2/%3").arg(QString::fromLatin1(reports[report]), current ? "Current" : "Next", QString::fromLatin1(observations[observation]))))
            << static_cast<int>(report) << current << static_cast<int>(observation);
}

void ConsoleCommandExecutorTests::swapfileHostMeaningIsSharedAcrossReports() {
  QFETCH(int, report);
  QFETCH(bool, current);
  QFETCH(int, observation);
  auto state = initialState();
  const auto marker = observation < 2 ? static_cast<std::uint32_t>(observation) : std::uint32_t{7};
  (current ? state.current : state.next).volumes.at(volumeId).swapfileSize = marker;
  const auto backend = std::make_shared<Fake>(state);
  test::RecordingUwf system(simulation::makeSimulatedUwf(backend));
  const auto before = backend->snapshot();
  const auto session = current ? compat::Session::Current : compat::Session::Next;
  if (observation == 3)
    backend->inject({.request = compat::GetSwapfileSize{volumeId, session},
                     .operation = {},
                     .kind = compat::ErrorKind::AccessDenied,
                     .message = "Original host marker read failure",
                     .code = 0x80070005});
  Environment environment;
  const QStringList arguments = report == 0   ? QStringList{"volume", "get-config", "C:"}
                                : report == 1 ? QStringList{"volume", "get-config", "all"}
                                              : QStringList{"get-config", current ? "current" : "next"};
  const auto result = app::executeConsoleCommand(parsed(arguments), system, environment);
  const auto* group = findSection(result, current ? "Current session" : "Next session");
  QVERIFY(group);
  const auto* volume = findSection(group->children, "C:");
  QVERIFY(volume);
  const auto* host = findField(*volume, "Swapfile host");
  QVERIFY(host);
  QVERIFY(!findField(*volume, "Swapfile host marker"));
  if (observation == 3) {
    QVERIFY(host->failure);
    QVERIFY(host->value.empty());
    QCOMPARE(host->failure->kind, compat::ErrorKind::AccessDenied);
    QCOMPARE(host->failure->message, std::string("Original host marker read failure"));
    QCOMPARE(host->failure->diagnostics.front().code, std::int64_t{0x80070005});
    QCOMPARE(result.exitCode, 5);
    QCOMPARE(result.reads.failed, std::size_t{1});
    QVERIFY(result.failure);
    QCOMPARE(result.failure->details.size(), std::size_t{1});
    QVERIFY(result.failure->publicReason.empty());
  } else {
    QVERIFY(!host->failure);
    QCOMPARE(host->value, std::string(observation == 0 ? "No" : observation == 1 ? "Yes" : "Unknown (7)"));
    QVERIFY(host->value.find("MB") == std::string::npos);
    QVERIFY(!result.failure);
    QCOMPARE(result.exitCode, 0);
    QCOMPARE(result.reads.failed, std::size_t{0});
  }
  QCOMPARE(result.reads.succeeded + result.reads.failed, system.requests.size());
  QCOMPARE(result.effect, compat::Effect::None);
  QCOMPARE(backend->snapshot(), before);
}

void ConsoleCommandExecutorTests::interruptionTracksControlFlowWithoutInventingReadFailures_data() {
  QTest::addColumn<int>("stopPoint");
  QTest::newRow("before-first-request") << 0;
  QTest::newRow("after-successful-field") << 1;
  QTest::newRow("after-failed-field") << 2;
}

void ConsoleCommandExecutorTests::interruptionTracksControlFlowWithoutInventingReadFailures() {
  QFETCH(int, stopPoint);
  class InterruptedRead final : public uwf::test::RequestOnlyUwf {
   public:
    Fake backend{initialState()};
    int stopPoint = 0;
    mutable std::stop_source stop;
    mutable int requests = 0;
    compat::Capability probeImpl(const compat::Request& request) const override { return backend.probe(request); }
    compat::Response dispatch(const compat::Request& request, const compat::Context& context) const override {
      ++requests;
      if (stopPoint == 2) {
        stop.request_stop();
        return compat::Response::fail(compat::ErrorKind::AccessDenied, "Original field failure before cancellation", compat::Effect::None,
                                      {{"WMI", "GetFilterEnabled", 0x80070005, "Original access diagnosis"}});
      }
      auto response = backend.execute(request, context);
      stop.request_stop();
      return response;
    }
  } system;
  system.stopPoint = stopPoint;
  if (stopPoint == 0) system.stop.request_stop();
  Environment environment;
  const auto result = app::executeConsoleCommand(parsed({"overlay", "get-config", "current"}), system, environment, {system.stop.get_token()});
  QVERIFY(result.reads.interrupted);
  QCOMPARE(system.requests, stopPoint == 0 ? 0 : 1);
  QCOMPARE(result.reads.succeeded, stopPoint == 1 ? std::size_t{1} : std::size_t{0});
  QCOMPARE(result.reads.failed, stopPoint == 2 ? std::size_t{1} : std::size_t{0});
  QCOMPARE(result.reads.succeeded + result.reads.failed, static_cast<std::size_t>(system.requests));
  QVERIFY(result.failure);
  QCOMPARE(result.failure->details.size(), stopPoint == 2 ? std::size_t{2} : std::size_t{1});
  QCOMPARE(result.failure->primary.kind, stopPoint == 2 ? compat::ErrorKind::AccessDenied : compat::ErrorKind::Canceled);
  QCOMPARE(result.exitCode, stopPoint == 2 ? 5 : 1223);
  QCOMPARE(result.failure->details.back().failure.kind, compat::ErrorKind::Canceled);
  if (stopPoint == 1) QVERIFY(fieldEquals(result, "Current session", "UWF filter", "Disabled"));
  if (stopPoint == 2) {
    QVERIFY(fieldFails(result, "Current session", "UWF filter", compat::ErrorKind::AccessDenied));
    QCOMPARE(result.failure->primary.message, std::string("Original field failure before cancellation"));
    QCOMPARE(result.failure->primary.diagnostics.size(), std::size_t{1});
    QCOMPARE(result.failure->primary.diagnostics.front().detail, std::string("Original access diagnosis"));
    QCOMPARE(result.failure->details.front().operation, std::string("GetFilterEnabled"));
  }
}

void ConsoleCommandExecutorTests::publicInputReasonsAreLimitedToTheResolutionBoundary_data() {
  QTest::addColumn<bool>("volume");
  QTest::addColumn<bool>("nativeDiagnostic");
  for (const bool volume : {false, true})
    for (const bool diagnostic : {false, true})
      QTest::newRow(qPrintable(QStringLiteral("%1/%2").arg(volume ? "volume" : "file", diagnostic ? "native-diagnostic" : "input-contract")))
          << volume << diagnostic;
}

void ConsoleCommandExecutorTests::publicInputReasonsAreLimitedToTheResolutionBoundary() {
  QFETCH(bool, volume);
  QFETCH(bool, nativeDiagnostic);
  class InvalidTarget final : public app::ConsoleEnvironment {
   public:
    bool nativeDiagnostic = false;
    [[noreturn]] void reject() const {
      std::vector<compat::Diagnostic> diagnostics;
      if (nativeDiagnostic) diagnostics.push_back({"Windows", "Resolve", 87, "Original native resolver diagnostic"});
      throw compat::Error(
          {compat::ErrorKind::InvalidArgument, compat::Effect::None, "A local absolute path with an explicit volume is required", std::move(diagnostics)});
    }
    app::ConsoleVolumeTarget resolveVolume(const std::string&) const override { reject(); }
    app::ConsoleFileTarget resolveFile(const std::string&) const override { reject(); }
  } environment;
  environment.nativeDiagnostic = nativeDiagnostic;
  const auto backend = std::make_shared<Fake>(initialState());
  const auto system = simulation::makeSimulatedUwf(backend);
  backend->clearTrace();
  const auto result = app::executeConsoleCommand(parsed(volume ? QStringList{"volume", "protect", "C:"} : QStringList{"file", "commit", "C:\\Data\\file"}),
                                                 *system, environment);
  QVERIFY(result.failure);
  QCOMPARE(result.failure->primary.kind, compat::ErrorKind::InvalidArgument);
  QCOMPARE(result.exitCode, 87);
  QCOMPARE(result.failure->publicReason, nativeDiagnostic ? std::string{} : std::string("A local absolute path with an explicit volume is required"));
  QCOMPARE(result.failure->primary.diagnostics.size(), nativeDiagnostic ? std::size_t{1} : std::size_t{0});
  QCOMPARE(result.reads.succeeded, std::size_t{0});
  QCOMPARE(result.reads.failed, std::size_t{0});
  QVERIFY(backend->trace().empty());
}

void ConsoleCommandExecutorTests::usageLazyFetchTerminatesWhenStateDoesNotAdvance() {
  class StaticUsageBackend final : public compat::Backend {
   public:
    mutable int factFetches = 0;
    bool advanceFacts = false;
    std::string name() const override { return "StaticUsage"; }
    compat::Capability probeImpl(const compat::Request&) const override { return {compat::Support::Supported, {}}; }
    compat::Response dispatch(const compat::Request& request, const compat::Context&) const override {
      if (std::holds_alternative<compat::GetBoolean>(request)) return compat::Response::success(true);
      if (std::holds_alternative<compat::GetOverlayUsage>(request)) return compat::Response::success(compat::OverlayUsage{0, 0});
      if (std::holds_alternative<compat::GetNumber>(request)) {
        ++factFetches;
        return advanceFacts ? compat::Response::success(std::uint32_t{1024})
                            : compat::Response::fail(compat::ErrorKind::Unsupported, "maximum size unavailable");
      }
      if (std::holds_alternative<compat::GetVolumes>(request)) {
        ++factFetches;
        return compat::Response::success(compat::VolumeInventory{{compat::Volume{"11111111-2222-3333-4444-555555555555", "C:", true, false, false}}, true});
      }
      return compat::Response::fail(compat::ErrorKind::Unsupported, "unexpected request");
    }
  };
  // When missing facts cannot be fetched, GetOverlayUsage terminates boundedly
  // at the shared PrecheckedUwf boundary instead of looping.
  {
    auto backend = std::make_shared<StaticUsageBackend>();
    app::PrecheckedUwf system(backend);
    Environment environment;
    const auto result = app::executeConsoleCommand(parsed({"overlay", "get-availablespace"}), system, environment);
    QVERIFY(!result.failure);
    // Fetches Current volumes (1) and Current maximum overlay size (2, Unsupported) then stops boundedly.
    QCOMPARE(backend->factFetches, 2);
    QVERIFY(fieldEquals(result, "Overlay - Current", "Available space (MB)", "0"));
  }
  // When missing facts ARE readable on demand, both bare GetOverlayUsage and
  // the console command adjudicate an impossible {0, 0} active-filter reading identically.
  {
    auto backend = std::make_shared<StaticUsageBackend>();
    backend->advanceFacts = true;
    app::PrecheckedUwf system(backend);
    const auto direct = system.execute(compat::GetOverlayUsage{});
    QVERIFY(direct.failure.has_value());
    QCOMPARE(direct.failure->kind, compat::ErrorKind::Unavailable);
    QCOMPARE(backend->factFetches, 2);

    Environment environment;
    const auto cli = app::executeConsoleCommand(parsed({"overlay", "get-availablespace"}), system, environment);
    QVERIFY(cli.failure.has_value());
    QCOMPARE(cli.failure->primary.kind, compat::ErrorKind::Unavailable);
  }
}

void ConsoleCommandExecutorTests::readOnlyReportsShareOneReadViewThroughPrecheckedUwf() {
  class CountingTransport final : public compat::UwfTransport {
   public:
    explicit CountingTransport(Fake::State state) : backend(std::move(state)) {}
    Fake backend;
    mutable int readViewCreations = 0;
    mutable int viewDispatches = 0;
    mutable int directDispatches = 0;

    compat::Capability probeImpl(const compat::Request& request) const override { return backend.probe(request); }

   private:
    class View final : public compat::UwfTransport {
     public:
      explicit View(const CountingTransport& owner) : m_owner(owner) {}
      compat::Capability probeImpl(const compat::Request& request) const override { return m_owner.backend.probe(request); }

     private:
      compat::Response dispatch(const compat::Request& request, const compat::Context& context) const override {
        ++m_owner.viewDispatches;
        return m_owner.backend.execute(request, context);
      }
      const CountingTransport& m_owner;
    };

    compat::Response dispatch(const compat::Request& request, const compat::Context& context) const override {
      ++directDispatches;
      return backend.execute(request, context);
    }
    std::unique_ptr<compat::UwfTransport> makeReadView() const override {
      ++readViewCreations;
      return std::make_unique<View>(*this);
    }
  };

  const auto transport = std::make_shared<CountingTransport>(initialState(5));
  app::PrecheckedUwf system(transport);
  Environment environment;
  for (const auto& args : {QStringList{"get-config"}, QStringList{"overlay", "get-config"}, QStringList{"file", "get-exclusions", "next"}}) {
    transport->readViewCreations = 0;
    transport->viewDispatches = 0;
    transport->directDispatches = 0;
    const auto result = app::executeConsoleCommand(parsed(args), system, environment);
    QCOMPARE(result.exitCode, 0);
    QCOMPARE(transport->readViewCreations, 1);
    QVERIFY(transport->viewDispatches > 0);
    QCOMPARE(transport->directDispatches, 0);
  }
}

void ConsoleCommandExecutorTests::optionalReportFieldsDegradeOnlyWhenCapabilityIsAbsentOnHost() {
  const auto backend = std::make_shared<Fake>(initialState(5));
  const auto system = simulation::makeSimulatedUwf(backend);
  Environment environment;

  // Host-unsupported optional fields degrade cleanly to "Not supported" with exit code 0.
  backend->inject({.request = compat::GetBoolean{compat::BooleanProperty::OverlayCommit}, .operation = {}, .kind = compat::ErrorKind::Unsupported, .message = "no full commit"});
  backend->inject({.request = compat::GetBoolean{compat::BooleanProperty::ServicingEnabled, compat::Session::Current}, .operation = {}, .kind = compat::ErrorKind::Unsupported, .message = "no servicing"});
  backend->inject({.request = compat::GetNumber{compat::NumberProperty::OverlayFlags, compat::Session::Current}, .operation = {}, .kind = compat::ErrorKind::Unsupported, .message = "no flags"});
  backend->inject({.request = compat::GetSwapfileSize{volumeId, compat::Session::Current}, .operation = {}, .kind = compat::ErrorKind::Unsupported, .message = "no swapfile"});
  const auto report = app::executeConsoleCommand(parsed({"get-config", "current"}), *system, environment);
  QVERIFY2(!report.failure, report.failure ? report.failure->primary.message.c_str() : "");
  QCOMPARE(report.exitCode, 0);
  QCOMPARE(report.reads.failed, std::size_t{0});
  QVERIFY(fieldEquals(report, "Runtime", "Full commit", "Not supported"));
  QVERIFY(fieldEquals(report, "Current session", "Servicing", "Not supported"));
  QVERIFY(fieldEquals(report, "Overlay", "Overlay options", "Not supported"));
  QVERIFY(fieldEquals(report, "C:", "Swapfile host", "Not supported"));

  // Explicit servicing get-config remains Required and fails with exit code 50 when unsupported.
  backend->inject({.request = compat::GetBoolean{compat::BooleanProperty::ServicingEnabled, compat::Session::Current}, .operation = {}, .kind = compat::ErrorKind::Unsupported, .message = "no servicing"});
  const auto servicing = app::executeConsoleCommand(parsed({"servicing", "get-config", "current"}), *system, environment);
  QVERIFY(servicing.failure.has_value());
  QCOMPARE(servicing.exitCode, 50);
  QCOMPARE(servicing.reads.failed, std::size_t{1});

  // Non-Unsupported runtime errors on optional fields still fail the report.
  backend->inject({.request = compat::GetNumber{compat::NumberProperty::OverlayFlags, compat::Session::Current}, .operation = {}, .kind = compat::ErrorKind::Unavailable, .message = "rpc unavailable"});
  const auto runtimeError = app::executeConsoleCommand(parsed({"overlay", "get-config", "current"}), *system, environment);
  QVERIFY(runtimeError.failure.has_value());
  QCOMPARE(runtimeError.exitCode, 1722);
  QCOMPARE(runtimeError.reads.failed, std::size_t{1});
  QVERIFY(fieldFails(runtimeError, "Current session", "Overlay options", compat::ErrorKind::Unavailable));

  // Optional ResetPersistentStateSavedMode degrades on Next persistent overlay without failing.
  {
    auto persistentState = initialState(3);
    const auto persistentBackend = std::make_shared<Fake>(persistentState);
    const auto persistentSystem = simulation::makeSimulatedUwf(persistentBackend);
    persistentBackend->inject({.request = compat::GetNumber{compat::NumberProperty::ResetPersistentStateSavedMode, compat::Session::Next},
                               .operation = {},
                               .kind = compat::ErrorKind::Unsupported,
                               .message = "no saved reset mode"});
    const auto nextOverlay = app::executeConsoleCommand(parsed({"overlay", "get-config", "next"}), *persistentSystem, environment);
    QVERIFY2(!nextOverlay.failure, nextOverlay.failure ? nextOverlay.failure->primary.message.c_str() : "");
    QCOMPARE(nextOverlay.exitCode, 0);
    QCOMPARE(nextOverlay.reads.failed, std::size_t{0});
    QVERIFY(fieldEquals(nextOverlay, "Next session", "Default reset policy", "Not supported"));
  }

  // When every required read fails and optional reads return Unsupported, reads.succeeded
  // must stay 0 so ConsoleRenderer reports "Read failed" instead of "Partially read".
  {
    class AllUnsupportedUwf final : public uwf::test::RequestOnlyUwf {
     public:
      compat::Capability probeImpl(const compat::Request&) const override { return {compat::Support::Unsupported, "absent"}; }
      compat::Response dispatch(const compat::Request&, const compat::Context&) const override {
        return compat::Response::fail(compat::ErrorKind::Unsupported, "UWF is not installed");
      }
    } absentSystem;
    const auto absent = app::executeConsoleCommand(parsed({"overlay", "get-config", "current"}), absentSystem, environment);
    QVERIFY(absent.failure.has_value());
    QCOMPARE(absent.exitCode, 50);
    QCOMPARE(absent.reads.succeeded, std::size_t{0});
    QVERIFY(absent.reads.failed > 0);
    QVERIFY(fieldEquals(absent, "Current session", "Overlay options", "Not supported"));
  }
}

void ConsoleCommandExecutorTests::partialVolumeInventoryReportsObservedCountAndPartialStatus() {
  class PartialInventoryUwf final : public uwf::test::RequestOnlyUwf {
   public:
    std::vector<compat::Volume> volumes;
    compat::Capability probeImpl(const compat::Request&) const override { return {compat::Support::Supported, {}}; }
    compat::Response dispatch(const compat::Request& request, const compat::Context&) const override {
      if (std::holds_alternative<compat::GetVolumes>(request)) return compat::Response::success(compat::VolumeInventory{volumes, false});
      if (std::holds_alternative<compat::GetFileExclusions>(request)) return compat::Response::success(std::vector<std::string>{});
      if (std::holds_alternative<compat::GetSwapfileSize>(request)) return compat::Response::fail(compat::ErrorKind::Unsupported, "no swapfile");
      return compat::Response::fail(compat::ErrorKind::Unsupported, "unused");
    }
  };
  Environment environment;
  for (const bool empty : {true, false}) {
    PartialInventoryUwf system;
    if (!empty) system.volumes.push_back({volumeId, "C:", true, false, std::nullopt});
    for (const auto& args : {QStringList{"volume", "get-config", "all"}, QStringList{"file", "get-exclusions", "all"}}) {
      const auto report = app::executeConsoleCommand(parsed(args), system, environment);
      QVERIFY2(!report.failure, report.failure ? report.failure->primary.message.c_str() : "");
      QCOMPARE(report.exitCode, 0);
      for (const char* sessionTitle : {"Current session", "Next session"}) {
        const auto* session = findSection(report.sections, sessionTitle);
        QVERIFY(session);
        const auto* volumes = findSection(session->children, "Volumes");
        QVERIFY(volumes);
        QVERIFY(!findField(*volumes, "Count"));
        QVERIFY(fieldEquals(*volumes, "Observed count", empty ? "0" : "1"));
        const auto* status = findField(*volumes, "Inventory");
        QVERIFY(status && status->value.find("Partial") != std::string::npos);
      }
    }
  }
}

void ConsoleCommandExecutorTests::targetedReportsIsolateUnrelatedVolumeErrorsAndNonAuthoritativeNotFound() {
  Environment environment;
  // 1. Failing GetVolumes (e.g. an unrelated volume has a corrupt/missing property)
  //    must not block single-volume reports that read GetVolume directly.
  {
    auto state = initialState();
    state.current.volumes.at(volumeId).fileExclusions = {"\\Isolated"};
    const auto backend = std::make_shared<Fake>(state);
    const auto system = simulation::makeSimulatedUwf(backend);
    backend->inject({.request = compat::GetVolumes{compat::Session::Current},
                     .operation = {},
                     .kind = compat::ErrorKind::Protocol,
                     .message = "Unrelated D: volume property missing"});
    backend->inject({.request = compat::GetVolumes{compat::Session::Next},
                     .operation = {},
                     .kind = compat::ErrorKind::Protocol,
                     .message = "Unrelated D: volume property missing"});
    backend->clearTrace();
    const auto files = app::executeConsoleCommand(parsed({"file", "get-exclusions", "C:", "current"}), *system, environment);
    QVERIFY2(!files.failure, files.failure ? files.failure->primary.message.c_str() : "");
    QCOMPARE(files.exitCode, 0);
    const auto* exclusions = findSection(files, "C:");
    QVERIFY(exclusions);
    QCOMPARE(exclusions->items, std::vector<std::string>{"\\Isolated"});
    const auto config = app::executeConsoleCommand(parsed({"volume", "get-config", "C:"}), *system, environment);
    QVERIFY2(!config.failure, config.failure ? config.failure->primary.message.c_str() : "");
    QCOMPARE(config.exitCode, 0);
    QVERIFY(std::ranges::none_of(backend->trace(), [](const auto& entry) { return std::holds_alternative<compat::GetVolumes>(entry.request); }));
  }

  // 2. Non-authoritative GetVolume NotFound (where a peer failed before an Unknown-probe
  //    backend returned NotFound) must fail as Unavailable (1722), never "Not configured" or 1168.
  {
    class MaskedPeerAbsenceUwf final : public uwf::test::RequestOnlyUwf {
     public:
      compat::Capability probeImpl(const compat::Request&) const override { return {compat::Support::Unknown, {}}; }
      compat::Response dispatch(const compat::Request& request, const compat::Context&) const override {
        if (std::holds_alternative<compat::GetVolume>(request)) {
          compat::Response response = compat::Response::fail(compat::ErrorKind::NotFound, "Peer error masked by unregistered fallback");
          response.attempts = {
              {"Native", {compat::Support::Supported, {}}, compat::Failure{compat::ErrorKind::Unavailable, compat::Effect::None, "Native failed", {}}},
              {"CSP", {compat::Support::Unknown, {}}, compat::Failure{compat::ErrorKind::NotFound, compat::Effect::None, "CSP unregistered", {}}},
          };
          return response;
        }
        return compat::Response::fail(compat::ErrorKind::Unsupported, "unused");
      }
    } maskedSystem;
    const auto masked = app::executeConsoleCommand(parsed({"file", "get-exclusions", "C:", "current"}), maskedSystem, environment);
    QVERIFY(masked.failure.has_value());
    QCOMPARE(masked.failure->primary.kind, compat::ErrorKind::Unavailable);
    QCOMPARE(masked.exitCode, 1722);
    QVERIFY(fieldFails(masked, compat::volumePath(volumeId), "Configuration", compat::ErrorKind::Unavailable));
    QVERIFY(!sessionStatus(masked, "Current", "Not configured"));
  }
}

}  // namespace
QTEST_APPLESS_MAIN(ConsoleCommandExecutorTests)
#include "ConsoleCommandExecutorTests.moc"
