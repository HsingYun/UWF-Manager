// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#include <QScopeGuard>
#include <QTest>
#include <algorithm>
#include <atomic>
#include <functional>
#include <future>
#include <memory>
#include <optional>
#include <utility>
#include <vector>

#include "application/uwf/UwfRequestPrecheck.h"
#include "application/uwf/UwfStateUpdates.h"
#include "application/uwf/UwfStateRefresh.h"
#include "domain/uwf/model/OverlayType.h"
#include "domain/uwf/policies/UwfConstraints.h"
#include "domain/uwf/solvers/UwfFailureSolver.h"
#include "infrastructure/uwf/routing/FallbackUwf.h"

namespace {
using namespace uwf;
using namespace uwf::compat;
using namespace std::chrono_literals;
constexpr auto volumeId = "11111111-2222-3333-4444-555555555555";

UwfStateFacts state() {
  UwfStateFacts facts;
  facts.administrator = true;
  facts.capturedSettingsAvailable = true;
  facts.systemVolumeId = volumeId;
  facts.current.filterEnabled = true;
  facts.next.filterEnabled = false;
  facts.current.servicingEnabled = facts.next.servicingEnabled = false;
  facts.current.overlayType = facts.next.overlayType = 1u;
  facts.current.maximumOverlaySize = facts.next.maximumOverlaySize = 2048u;
  facts.current.overlayFlags = facts.next.overlayFlags = ObservedBitFacts::known(0);
  facts.runtime.horm = false;
  facts.runtime.controlDevicePresent = true;
  facts.runtime.romDisposition = BitFacts::known(0);
  facts.runtime.warningThreshold = 512u;
  facts.runtime.criticalThreshold = 768u;
  facts.current.volumes.emplace();
  auto& current = facts.current.volumes.upsert(volumeId);
  current.protectedVolume = true;
  current.bindByDriveLetter = false;
  current.driveLetter = "C:";
  current.fileExclusions = std::vector<std::string>{};
  facts.targets[volumeId].physicalDriveLetters = std::vector<std::string>{"C:"};
  facts.next.volumes.emplace();
  auto& next = facts.next.volumes.upsert(volumeId);
  next = current;
  next.protectedVolume = false;
  facts.current.registryExclusions = facts.next.registryExclusions = std::vector<std::string>{};
  return facts;
}
struct Recording {
  std::vector<Request> calls;
  std::vector<UwfStateFacts> facts;
  std::function<Response(const Request&, const Context&)> action;
  Response execute(const Request& request, const Context& context) {
    calls.push_back(request);
    if (context.facts) facts.push_back(*context.facts);
    if (action) return action(request, context);
    if (!isWrite(request)) return Response::fail(ErrorKind::Failed, "Unexpected prerequisite or readback query");
    return Response::success(std::monostate{}, Effect::Confirmed);
  }
};
class RecordingUwf final : public UwfTransport {
 public:
  std::shared_ptr<Recording> recording = std::make_shared<Recording>();
  Capability probeImpl(const Request&) const override { return {Support::Supported, {}}; }
  Response dispatch(const Request& request, const Context& context) const override { return recording->execute(request, context); }
};
class RecordingBackend final : public Backend {
 public:
  RecordingBackend(std::string label, std::shared_ptr<Recording> recording, std::function<bool(const Request&)> accepts)
      : m_name(std::move(label)), m_recording(std::move(recording)), m_accepts(std::move(accepts)) {}
  std::string name() const override { return m_name; }
  Capability probeImpl(const Request& request) const override { return {m_accepts(request) ? Support::Supported : Support::Unsupported, {}}; }
  Response dispatch(const Request& request, const Context& context) const override { return m_recording->execute(request, context); }

 private:
  std::string m_name;
  std::shared_ptr<Recording> m_recording;
  std::function<bool(const Request&)> m_accepts;
};

class UwfStateExecutionTests final : public QObject {
  Q_OBJECT
 private slots:
  void completedWritesRetainCapabilityRefreshWarnings() {
    auto raw = std::make_shared<RecordingUwf>();
    app::PrecheckedUwf system(raw, nullptr, [](const UwfTransport&, UwfStateFacts&, const Context&) {
      auto response = Response::success();
      response.warnings.push_back("Captured settings: observation unavailable");
      return response;
    });
    auto facts = state();
    facts.current.filterEnabled = false;
    system.updateState(std::move(facts));
    const auto response = system.execute(ResetSettings{});
    QVERIFY(response.succeeded());
    QCOMPARE(response.effect, Effect::Confirmed);
    QCOMPARE(response.warnings, std::vector<std::string>{"Captured settings: observation unavailable"});
    QVERIFY(!system.state().refreshFailure);
  }
  void writesRequireTheirBranchDependenciesWithOrWithoutInference_data() {
    QTest::addColumn<int>("scenario");
    QTest::addColumn<int>("observation");
    QTest::addColumn<bool>("inference");
    const std::vector<const char*> scenarios{"servicing-enable-status", "servicing-disable-status", "servicing-started-restore", "servicing-failed-restore",
                                             "captured-defaults"};
    const std::vector<const char*> observations{"unknown", "unsatisfied", "satisfied"};
    for (std::size_t scenario = 0; scenario < scenarios.size(); ++scenario)
      for (std::size_t observation = 0; observation < observations.size(); ++observation)
        for (const bool inference : {false, true})
          QTest::newRow(qUtf8Printable(QStringLiteral("%1/%2/inference-%3").arg(scenarios[scenario]).arg(observations[observation]).arg(inference)))
              << static_cast<int>(scenario) << static_cast<int>(observation) << inference;
  }
  void writesRequireTheirBranchDependenciesWithOrWithoutInference() {
    QFETCH(int, scenario);
    QFETCH(int, observation);
    QFETCH(bool, inference);
    auto raw = std::make_shared<RecordingUwf>();
    int refreshes = 0;
    app::PrecheckedUwf system(raw, inference ? &compat::inferUwfRequestFailure : nullptr, [&](const UwfTransport&, UwfStateFacts&, const Context&) {
      ++refreshes;
      return Response::success();
    });
    auto facts = state();
    Request request = ResetSettings{};
    if (scenario <= 1) {
      facts.runtime.servicingStatus = observation == 0 ? std::nullopt : std::optional<std::uint32_t>{observation == 1 ? servicingStatus::completed : servicingStatus::notStarted};
      request = SetBoolean{BooleanProperty::ServicingEnabled, scenario == 0};
    } else if (scenario <= 3) {
      facts.runtime.servicingStatus = scenario == 2 ? servicingStatus::started : servicingStatus::failed;
      facts.runtime.savedServicingFilter =
          observation == 0 ? SavedFilterState::Unknown : observation == 1 ? SavedFilterState::Absent : SavedFilterState::Disabled;
      request = SetBoolean{BooleanProperty::ServicingEnabled, false};
    } else {
      facts.current.filterEnabled = false;
      facts.capturedSettingsAvailable = observation == 0 ? std::nullopt : std::optional{observation == 2};
    }
    system.updateState(facts);
    const auto response = system.execute(request);
    if (observation != 2) {
      QVERIFY(response.failure);
      QCOMPARE(response.failure->kind, observation == 0 ? ErrorKind::Unavailable : ErrorKind::Conflict);
      QCOMPARE(response.effect, Effect::None);
      QCOMPARE(response.failure->effect, Effect::None);
      QVERIFY(raw->recording->calls.empty());
      QCOMPARE(refreshes, 0);
    } else {
      QVERIFY2(response.succeeded(), response.failure ? response.failure->message.c_str() : "");
      QCOMPARE(response.effect, Effect::Confirmed);
      QCOMPARE(raw->recording->calls, std::vector<Request>{request});
      QCOMPARE(refreshes, 1);
    }
  }
  void hormDisableAndRepeatedSettingsIgnoreEnablePrerequisites_data() {
    QTest::addColumn<bool>("current");
    QTest::addColumn<bool>("target");
    QTest::addColumn<bool>("knownUnsatisfied");
    QTest::addColumn<bool>("inference");
    for (const bool current : {false, true})
      for (const bool target : {false, true}) {
        if (!current && target) continue;
        for (const bool knownUnsatisfied : {false, true})
          for (const bool inference : {false, true})
            QTest::newRow(qUtf8Printable(QStringLiteral("%1-to-%2/prerequisites-%3/inference-%4")
                                             .arg(current)
                                             .arg(target)
                                             .arg(knownUnsatisfied ? "unsatisfied" : "unknown")
                                             .arg(inference)))
                << current << target << knownUnsatisfied << inference;
      }
  }
  void hormDisableAndRepeatedSettingsIgnoreEnablePrerequisites() {
    QFETCH(bool, current);
    QFETCH(bool, target);
    QFETCH(bool, knownUnsatisfied);
    QFETCH(bool, inference);
    auto raw = std::make_shared<RecordingUwf>();
    app::PrecheckedUwf system(raw, inference ? &compat::inferUwfRequestFailure : nullptr);
    auto facts = state();
    facts.runtime.horm = current;
    if (current) facts.current.overlayFlags = ObservedBitFacts::known(flags::readOnlyMedia);
    facts.runtime.hiberFile = facts.runtime.hormVolumesProtected = knownUnsatisfied ? std::optional{false} : std::nullopt;
    system.updateState(facts);
    const Request request = SetBoolean{BooleanProperty::HormEnabled, target};
    const auto response = system.execute(request);
    QVERIFY2(response.succeeded(), response.failure ? response.failure->message.c_str() : "");
    QCOMPARE(response.effect, current == target ? Effect::None : Effect::Confirmed);
    QCOMPARE(raw->recording->calls, current == target ? std::vector<Request>{} : std::vector<Request>{request});
    QCOMPARE(system.state().runtime.horm, std::optional{target});
    QVERIFY(!system.state().refreshFailure);
  }
  void servicingOnlyRequiresSavedFilterWhenLeavingAnActiveTransition_data() {
    QTest::addColumn<quint32>("status");
    QTest::addColumn<bool>("enabled");
    QTest::addColumn<bool>("confirmedAbsent");
    QTest::addColumn<bool>("inference");
    for (const auto status : {servicingStatus::notStarted, servicingStatus::started, servicingStatus::failed})
      for (const bool enabled : {false, true}) {
        if (!enabled && status != servicingStatus::notStarted) continue;
        for (const bool confirmedAbsent : {false, true})
          for (const bool inference : {false, true})
            QTest::newRow(qUtf8Printable(QStringLiteral("status-%1/enabled-%2/saved-%3/inference-%4")
                                             .arg(status)
                                             .arg(enabled)
                                             .arg(confirmedAbsent ? "absent" : "unknown")
                                             .arg(inference)))
                << static_cast<quint32>(status) << enabled << confirmedAbsent << inference;
      }
  }
  void servicingOnlyRequiresSavedFilterWhenLeavingAnActiveTransition() {
    QFETCH(quint32, status);
    QFETCH(bool, enabled);
    QFETCH(bool, confirmedAbsent);
    QFETCH(bool, inference);
    auto raw = std::make_shared<RecordingUwf>();
    int refreshes = 0;
    app::PrecheckedUwf system(raw, inference ? &compat::inferUwfRequestFailure : nullptr, [&](const UwfTransport&, UwfStateFacts&, const Context&) {
      ++refreshes;
      return Response::success();
    });
    auto facts = state();
    facts.runtime.servicingStatus = status;
    facts.runtime.savedServicingFilter = confirmedAbsent ? SavedFilterState::Absent : SavedFilterState::Unknown;
    system.updateState(facts);
    const Request request = SetBoolean{BooleanProperty::ServicingEnabled, enabled};
    const auto response = system.execute(request);
    QVERIFY2(response.succeeded(), response.failure ? response.failure->message.c_str() : "");
    QCOMPARE(response.effect, Effect::Confirmed);
    QCOMPARE(raw->recording->calls, std::vector<Request>{request});
    QCOMPARE(refreshes, 1);
  }
  void individualFileDispatchRequiresThePublishedPhysicalMapping_data() {
    QTest::addColumn<int>("scenario");
    QTest::addColumn<bool>("deletion");
    QTest::addColumn<bool>("inference");
    const std::vector<const char*> scenarios{"matching",           "configured-unknown",  "configured-empty",      "physical-unknown",
                                             "physical-empty",     "mismatched",          "case-insensitive",      "not-a-drive-prefix",
                                             "excluded-mismatch",  "filter-off",          "target-unprotected",    "unobserved-volume",
                                             "guid-only-unmounted", "guid-only-unknown"};
    for (std::size_t index = 0; index < scenarios.size(); ++index)
      for (const bool deletion : {false, true})
        for (const bool inference : {false, true})
          QTest::newRow(qUtf8Printable(QStringLiteral("%1/delete-%2/inference-%3").arg(scenarios[index]).arg(deletion).arg(inference)))
              << static_cast<int>(index) << deletion << inference;
  }
  void individualFileDispatchRequiresThePublishedPhysicalMapping() {
    QFETCH(int, scenario);
    QFETCH(bool, deletion);
    QFETCH(bool, inference);
    auto raw = std::make_shared<RecordingUwf>();
    app::PrecheckedUwf system(raw, inference ? &compat::inferUwfRequestFailure : nullptr);
    auto facts = state();
    auto& current = facts.current.volumes.upsert(volumeId);
    std::optional<ErrorKind> expected;
    switch (scenario) {
      case 1:
        current.driveLetter.reset();
        expected = ErrorKind::Unavailable;
        break;
      case 2:
        current.driveLetter = std::string{};
        expected = deletion ? std::nullopt : std::optional{ErrorKind::Unsupported};
        break;
      case 3:
        facts.targets[volumeId].physicalDriveLetters.reset();
        expected = ErrorKind::Unavailable;
        break;
      case 4:
        facts.targets[volumeId].physicalDriveLetters = std::vector<std::string>{};
        expected = ErrorKind::Unsupported;
        break;
      case 5:
      case 8:
        facts.targets[volumeId].physicalDriveLetters = std::vector<std::string>{"D:"};
        if (scenario == 8) current.fileExclusions = std::vector<std::string>{"\\Data"};
        expected = ErrorKind::Conflict;
        break;
      case 6:
        current.driveLetter = "c:";
        break;
      case 7:
        current.driveLetter = "C:\\Other";
        expected = ErrorKind::Protocol;
        break;
      case 9:
      case 10:
        if (scenario == 9)
          facts.current.filterEnabled = false;
        else
          current.protectedVolume = false;
        current.driveLetter.reset();
        facts.targets[volumeId].physicalDriveLetters.reset();
        expected = deletion ? ErrorKind::Conflict : ErrorKind::Unavailable;
        break;
      case 11:
        facts.current.volumes.reset();
        expected = ErrorKind::Unavailable;
        break;
      case 12:
        current.driveLetter = std::string{};
        facts.targets[volumeId].physicalDriveLetters = std::vector<std::string>{};
        expected = deletion ? std::nullopt : std::optional{ErrorKind::Unsupported};
        break;
      case 13:
        current.driveLetter = std::string{};
        facts.targets[volumeId].physicalDriveLetters.reset();
        expected = deletion ? std::nullopt : std::optional{ErrorKind::Unsupported};
        break;
      default:
        break;
    }
    QVERIFY(!facts.fileObservation);
    system.updateState(std::move(facts));
    const Request request = deletion ? Request{CommitFileDeletion{volumeId, "\\Data\\same.bin"}} : Request{CommitFile{volumeId, "\\Data\\same.bin"}};
    const auto response = system.execute(request);
    QCOMPARE(response.failure.has_value(), expected.has_value());
    if (expected) {
      QCOMPARE(response.failure->kind, *expected);
      QCOMPARE(response.effect, Effect::None);
      QVERIFY(raw->recording->calls.empty());
    } else {
      QCOMPARE(raw->recording->calls, std::vector<Request>{request});
    }
  }
  void batchCommitsReuseThePublishedStateWithoutGetters_data() {
    QTest::addColumn<bool>("inference");
    QTest::newRow("inference-on") << true;
    QTest::newRow("inference-off") << false;
  }
  void batchCommitsReuseThePublishedStateWithoutGetters() {
    QFETCH(bool, inference);
    auto raw = std::make_shared<RecordingUwf>();
    app::PrecheckedUwf system(raw, inference ? &compat::inferUwfRequestFailure : nullptr);
    system.updateState(state());
    constexpr int total = 100;
    for (int index = 0; index < total; ++index) {
      const auto response = system.execute(CommitFile{volumeId, "\\file-" + std::to_string(index) + ".txt"});
      QVERIFY2(response.succeeded(), response.failure ? response.failure->message.c_str() : "");
    }
    QCOMPARE(raw->recording->calls.size(), std::size_t{total});
    QCOMPARE(raw->recording->facts.size(), std::size_t{total});
    for (const auto& request : raw->recording->calls) QVERIFY(std::holds_alternative<CommitFile>(request));
    for (const auto& facts : raw->recording->facts) {
      QCOMPARE(facts.current.filterEnabled, std::optional{true});
      QCOMPARE(facts.runtime.horm, std::optional{false});
      QCOMPARE(facts.current.volumes.find(volumeId)->protectedVolume, std::optional{true});
    }
  }
  void readersRetainImmutablePublicationsAcrossWritesAndNestedUpdates() {
    auto raw = std::make_shared<RecordingUwf>();
    app::PrecheckedUwf system(raw);
    system.updateState(state());
    const auto original = system.stateSnapshot();
    QCOMPARE(original.get(), system.stateSnapshot().get());
    QVERIFY(system.execute(CommitFile{volumeId, "\\same.bin"}).succeeded());
    QCOMPARE(original.get(), system.stateSnapshot().get());
    QVERIFY(system.execute(SetNumber{NumberProperty::WarningThreshold, 600}).succeeded());
    const auto changed = system.stateSnapshot();
    QVERIFY(changed != original);
    QCOMPARE(original->runtime.warningThreshold, std::optional<std::uint32_t>{512});
    QCOMPARE(changed->runtime.warningThreshold, std::optional<std::uint32_t>{600});
    UwfStateSnapshot privateBefore;
    system.synchronize([&] {
      privateBefore = system.stateSnapshot();
      auto updated = system.state();
      updated.runtime.warningThreshold = 700u;
      system.updateState(std::move(updated));
      QCOMPARE(privateBefore->runtime.warningThreshold, std::optional<std::uint32_t>{600});
      QCOMPARE(system.stateSnapshot()->runtime.warningThreshold, std::optional<std::uint32_t>{700});
    });
    QCOMPARE(privateBefore->runtime.warningThreshold, std::optional<std::uint32_t>{600});
    QCOMPARE(changed->runtime.warningThreshold, std::optional<std::uint32_t>{600});
    QCOMPARE(system.stateSnapshot()->runtime.warningThreshold, std::optional<std::uint32_t>{700});
    QCOMPARE(raw->recording->calls.size(), std::size_t{2});
  }
  void overlayUsageReadsRemainIndependentSamples() {
    auto raw = std::make_shared<RecordingUwf>();
    app::PrecheckedUwf system(raw);
    system.updateState(state());
    const auto published = system.stateSnapshot();
    std::uint32_t samples = 0;
    raw->recording->action = [&](const Request& request, const Context&) {
      if (!std::holds_alternative<GetOverlayUsage>(request)) return Response::fail(ErrorKind::Unsupported, "Unexpected capability");
      ++samples;
      return Response::success(OverlayUsage{samples, 2048 - samples});
    };
    const auto first = system.execute(GetOverlayUsage{});
    const auto second = system.execute(GetOverlayUsage{});
    QVERIFY(first.succeeded() && second.succeeded());
    QCOMPARE(std::get<OverlayUsage>(first.value), (OverlayUsage{1, 2047}));
    QCOMPARE(std::get<OverlayUsage>(second.value), (OverlayUsage{2, 2046}));
    QCOMPARE(system.stateSnapshot().get(), published.get());
    system.synchronize([&] {
      auto working = system.state();
      working.current.filterEnabled = false;
      system.updateState(std::move(working));
      QCOMPARE(call(system, GetOverlayUsage{}), OverlayUsage{});
    });
    QCOMPARE(raw->recording->calls, (std::vector<Request>{GetOverlayUsage{}, GetOverlayUsage{}}));
  }
  void overlayUsageValidatesEmptySamplesWithCurrentFacts_data() {
    QTest::addColumn<int>("scenario");
    QTest::addColumn<quint32>("consumption");
    QTest::addColumn<quint32>("available");
    QTest::addColumn<bool>("rejected");
    QTest::addColumn<bool>("dispatched");
    QTest::addColumn<bool>("inference");
    struct Case {
      const char* name;
      int scenario;
      quint32 consumption, available;
      bool rejected, dispatched = true;
    };
    const Case cases[]{
        {"active-disk-empty", 0, 0, 0, true},
        {"active-ram-empty", 1, 0, 0, true},
        {"current-filter-off", 2, 0, 0, false, false},
        {"current-filter-unknown", 3, 0, 0, false},
        {"current-capacity-unknown-next-known", 4, 0, 0, false},
        {"current-capacity-zero-next-positive", 5, 0, 0, false},
        {"only-next-volume-protected", 6, 0, 0, false},
        {"current-volume-absent", 7, 0, 0, false},
        {"current-membership-unknown", 8, 0, 0, false},
        {"current-volume-unprotected", 9, 0, 0, false},
        {"current-protection-unknown", 10, 0, 0, false},
        {"another-current-volume-protected", 11, 0, 0, true},
        {"no-published-facts", 12, 0, 0, false},
        {"unused-ram-limited-by-physical-memory", 1, 0, 1024, false},
        {"pool-full", 0, 2048, 0, false},
        {"consumption-above-configured-limit", 0, 3072, 0, false},
        {"independent-scalar-samples", 0, 1800, 500, false},
        {"active-unknown-overlay-type-zero-available", 13, 128, 0, true},
        {"active-unknown-overlay-type-nonzero-available", 13, 128, 512, false},
    };
    for (const auto& value : cases)
      for (const bool inference : {false, true})
        QTest::newRow(qUtf8Printable(QStringLiteral("%1/inference-%2").arg(QString::fromLatin1(value.name)).arg(inference)))
            << value.scenario << value.consumption << value.available << value.rejected << value.dispatched << inference;
  }
  void overlayUsageValidatesEmptySamplesWithCurrentFacts() {
    QFETCH(int, scenario);
    QFETCH(quint32, consumption);
    QFETCH(quint32, available);
    QFETCH(bool, rejected);
    QFETCH(bool, dispatched);
    QFETCH(bool, inference);
    auto raw = std::make_shared<RecordingUwf>();
    app::PrecheckedUwf system(raw, inference ? &compat::inferUwfRequestFailure : nullptr);
    auto facts = state();
    switch (scenario) {
      case 1:
        facts.current.overlayType = 0u;
        break;
      case 2:
        facts.current.filterEnabled = false;
        break;
      case 3:
        facts.current.filterEnabled.reset();
        break;
      case 4:
        facts.current.maximumOverlaySize.reset();
        break;
      case 5:
        facts.current.maximumOverlaySize = 0u;
        break;
      case 6:
        facts.current.volumes.emplace();
        facts.next.volumes.upsert(volumeId).protectedVolume = true;
        break;
      case 7:
        facts.current.volumes.markAbsent(volumeId);
        break;
      case 8:
        facts.current.volumes.reset();
        break;
      case 9:
        facts.current.volumes.upsert(volumeId).protectedVolume = false;
        break;
      case 10:
        facts.current.volumes.upsert(volumeId).protectedVolume.reset();
        break;
      case 11: {
        auto protectedVolume = *facts.current.volumes.find(volumeId);
        facts.current.volumes.upsert(volumeId).protectedVolume = false;
        facts.current.volumes.upsert("22222222-3333-4444-5555-666666666666") = std::move(protectedVolume);
        break;
      }
      case 12:
        facts = {};
        break;
      case 13:
        facts.current.overlayType = 99u;
        break;
    }
    system.updateState(std::move(facts));
    raw->recording->action = [=](const Request& request, const Context&) {
      if (std::holds_alternative<GetOverlayUsage>(request)) return Response::success(OverlayUsage{consumption, available});
      return Response::fail(ErrorKind::Unavailable, "Supplementary fact unavailable");
    };
    const auto response = system.execute(GetOverlayUsage{});
    QCOMPARE(response.succeeded(), !rejected);
    QCOMPARE(response.effect, Effect::None);
    std::vector<Request> expectedCalls;
    if (dispatched) {
      expectedCalls.emplace_back(GetOverlayUsage{});
      if (available == 0) {
        if (scenario == 3 || scenario == 12)
          expectedCalls.emplace_back(GetBoolean{BooleanProperty::FilterEnabled, Session::Current});
        else if (scenario == 4)
          expectedCalls.emplace_back(GetNumber{NumberProperty::MaximumOverlaySize, Session::Current});
        else if (scenario == 8)
          expectedCalls.emplace_back(GetVolumes{Session::Current});
      }
    }
    QCOMPARE(raw->recording->calls, expectedCalls);
    if (rejected) {
      QVERIFY(response.failure);
      QCOMPARE(response.failure->kind, ErrorKind::Unavailable);
      QVERIFY(!system.state().refreshFailure);
      raw->recording->action = [](const Request&, const Context&) { return Response::success(OverlayUsage{0, 2048}); };
      const auto recovered = system.execute(GetOverlayUsage{});
      QVERIFY(recovered.succeeded());
      QCOMPARE(std::get<OverlayUsage>(recovered.value), (OverlayUsage{0, 2048}));
      QCOMPARE(raw->recording->calls, (std::vector<Request>{GetOverlayUsage{}, GetOverlayUsage{}}));
    } else {
      QCOMPARE(std::get<OverlayUsage>(response.value), (OverlayUsage{consumption, available}));
    }
  }
  void configurationRefreshDoesNotSampleOverlayUsage() {
    auto raw = std::make_shared<RecordingUwf>();
    raw->recording->action = [](const Request& request, const Context&) {
      if (std::holds_alternative<GetBoolean>(request)) return Response::success(false);
      if (std::holds_alternative<GetNumber>(request)) return Response::success(std::uint32_t{0});
      if (std::holds_alternative<GetVolumes>(request)) return Response::success(VolumeInventory{});
      if (std::holds_alternative<GetRegistryExclusions>(request)) return Response::success(std::vector<std::string>{});
      return Response::fail(ErrorKind::Unsupported, "Unexpected refresh capability");
    };
    UwfStateFacts working;
    const auto refreshed = app::readUwfState(*raw, working, {});
    QVERIFY2(refreshed.succeeded(), refreshed.failure ? refreshed.failure->message.c_str() : "");
    QVERIFY(std::ranges::none_of(raw->recording->calls, [](const auto& request) { return std::holds_alternative<GetOverlayUsage>(request); }));
  }
  void fullCommitReadAndCapabilityFollowTheCurrentFilter() {
    const Request query = GetBoolean{BooleanProperty::OverlayCommit};
    auto recording = std::make_shared<Recording>();
    recording->action = [&](const Request& request, const Context&) {
      return request == query ? Response::success(true) : Response::fail(ErrorKind::Failed, "Unexpected read");
    };
    int probes = 0;
    bool available = false;
    auto raw = std::make_shared<RecordingBackend>("raw", recording, [&](const Request&) {
      ++probes;
      return available;
    });
    app::PrecheckedUwf system(raw);
    QCOMPARE(system.probe(query).support, Support::Unavailable);
    const auto unknown = system.execute(query);
    QVERIFY(unknown.failure);
    QCOMPARE(unknown.failure->kind, ErrorKind::Unavailable);
    QCOMPARE(unknown.effect, Effect::None);

    UwfStateFacts facts;
    facts.current.filterEnabled = false;
    system.updateState(facts);
    QCOMPARE(system.probe(query).support, Support::Supported);
    QCOMPARE(call(system, GetBoolean{BooleanProperty::OverlayCommit}), false);
    QCOMPARE(system.stateSnapshot()->runtime.fullCommit, std::optional{false});
    QCOMPARE(probes, 0);
    QVERIFY(recording->calls.empty());

    facts.current.filterEnabled = true;
    system.updateState(facts);
    QCOMPARE(system.probe(query).support, Support::Unsupported);
    available = true;
    QCOMPARE(system.probe(query).support, Support::Supported);
    QCOMPARE(call(system, GetBoolean{BooleanProperty::OverlayCommit}), true);
    QCOMPARE(system.stateSnapshot()->runtime.fullCommit, std::optional{true});
    QCOMPARE(recording->calls, std::vector<Request>{query});
  }
  void fullCommitRefreshUsesTheCurrentFilterReadInTheSameRefresh_data() {
    QTest::addColumn<bool>("filterReadable");
    QTest::addColumn<bool>("previousFilter");
    QTest::newRow("filter-turned-off") << true << true;
    QTest::newRow("filter-unreadable/previously-off") << false << false;
    QTest::newRow("filter-unreadable/previously-on") << false << true;
  }
  void fullCommitRefreshUsesTheCurrentFilterReadInTheSameRefresh() {
    QFETCH(bool, filterReadable);
    QFETCH(bool, previousFilter);
    auto raw = std::make_shared<RecordingUwf>();
    raw->recording->action = [filterReadable](const Request& request, const Context&) {
      if (const auto* boolean = std::get_if<GetBoolean>(&request)) {
        if (boolean->property == BooleanProperty::FilterEnabled && boolean->session == Session::Current && !filterReadable)
          return Response::fail(ErrorKind::AccessDenied, "Current filter state is unreadable");
        if (boolean->property == BooleanProperty::OverlayCommit) return Response::fail(ErrorKind::Unavailable, "The native control handle is unavailable");
        return Response::success(false);
      }
      if (std::holds_alternative<GetNumber>(request)) return Response::success(std::uint32_t{0});
      if (std::holds_alternative<GetVolumes>(request)) return Response::success(VolumeInventory{});
      if (std::holds_alternative<GetRegistryExclusions>(request)) return Response::success(std::vector<std::string>{});
      return Response::fail(ErrorKind::Unsupported, "Unexpected refresh capability");
    };
    UwfStateFacts working;
    QCOMPARE(app::readUwfState(*raw, working, {}).succeeded(), filterReadable);
    QCOMPARE(working.runtime.fullCommit, filterReadable ? std::optional{false} : std::nullopt);
    app::PrecheckedUwf system(raw);
    auto facts = state();
    facts.current.filterEnabled = previousFilter;
    facts.runtime.fullCommit = true;
    facts.runtime.controlDevicePresent = false;
    system.updateState(std::move(facts));
    const auto refreshed = system.refreshState();
    QCOMPARE(refreshed.succeeded(), filterReadable);
    if (refreshed.failure) QCOMPARE(refreshed.failure->kind, ErrorKind::AccessDenied);
    QCOMPARE(system.state().runtime.fullCommit, std::optional{!filterReadable});
    QCOMPARE(system.state().runtime.controlDevicePresent, std::optional{false});
    QCOMPARE(std::ranges::count(raw->recording->calls, Request{GetBoolean{BooleanProperty::OverlayCommit}}), std::ptrdiff_t{0});
  }
  void publishedStateDoesNotWaitForNativeIo() {
    auto raw = std::make_shared<RecordingUwf>();
    app::PrecheckedUwf system(raw);
    system.updateState(state());
    std::promise<void> entered;
    std::promise<void> release;
    auto enteredFuture = entered.get_future();
    const auto released = release.get_future().share();
    raw->recording->action = [&](const Request&, const Context&) {
      entered.set_value();
      released.wait();
      return Response::success(std::monostate{}, Effect::Confirmed);
    };
    std::future<Response> writer;
    std::future<UwfStateSnapshot> reader;
    bool finished = false;
    const auto cleanup = qScopeGuard([&] {
      if (!finished) release.set_value();
      if (writer.valid()) writer.wait();
      if (reader.valid()) reader.wait();
    });
    writer = std::async(std::launch::async, [&] { return system.execute(SetNumber{NumberProperty::WarningThreshold, 600}); });
    QVERIFY(enteredFuture.wait_for(5s) == std::future_status::ready);
    reader = std::async(std::launch::async, [&] { return system.stateSnapshot(); });
    QVERIFY2(reader.wait_for(1s) == std::future_status::ready, "Published state must remain readable while native I/O is blocked");
    QCOMPARE(reader.get()->runtime.warningThreshold, std::optional<std::uint32_t>{512});
    release.set_value();
    finished = true;
    QVERIFY(writer.wait_for(5s) == std::future_status::ready);
    QVERIFY(writer.get().succeeded());
    QCOMPARE(system.state().runtime.warningThreshold, std::optional<std::uint32_t>{600});
  }
  void blockedOverlayDiagnosticAllowsIndependentRequests_data() {
    QTest::addColumn<bool>("blockEnumeration");
    QTest::newRow("blocked-file-enumeration") << true;
    QTest::newRow("blocked-usage-sample") << false;
  }
  void blockedOverlayDiagnosticAllowsIndependentRequests() {
    QFETCH(bool, blockEnumeration);
    auto raw = std::make_shared<RecordingUwf>();
    app::PrecheckedUwf system(raw, nullptr, [](const UwfTransport&, UwfStateFacts& working, const Context&) {
      working.runtime.criticalThreshold = 900u;
      return Response::success();
    });
    system.updateState(state());
    const Request files = GetOverlayFiles{volumeId};
    const Request usage = GetOverlayUsage{};
    const auto& blocked = blockEnumeration ? files : usage;
    const auto& other = blockEnumeration ? usage : files;
    std::promise<void> entered, release;
    auto started = entered.get_future();
    auto released = release.get_future();
    std::optional<std::uint32_t> observedThreshold;
    raw->recording->action = [&](const Request& request, const Context& context) {
      if (request == blocked) {
        entered.set_value();
        released.wait();
        observedThreshold = context.facts->runtime.warningThreshold;
      }
      if (request == files) return Response::success(GetOverlayFiles::Result{});
      if (request == usage) return Response::success(OverlayUsage{1, 2047});
      return Response::success(std::monostate{}, Effect::Confirmed);
    };
    auto diagnostic = std::async(std::launch::async, [&] { return system.execute(blocked); });
    std::future<Response> independent;
    UwfStateSnapshot published;
    {
      const auto resume = qScopeGuard([&] { release.set_value(); });
      QVERIFY(started.wait_for(5s) == std::future_status::ready);
      independent = std::async(std::launch::async, [&] {
        const auto read = system.execute(other);
        if (read.failure) return read;
        const auto commit = system.execute(CommitFile{volumeId, "\\pending.bin"});
        if (commit.failure) return commit;
        const auto write = system.execute(SetNumber{NumberProperty::WarningThreshold, 600});
        if (write.failure) return write;
        return system.refreshState();
      });
      QVERIFY2(independent.wait_for(5s) == std::future_status::ready, "An in-flight overlay diagnostic blocked an independent UWF request");
      QVERIFY(independent.get().succeeded());
      published = system.stateSnapshot();
      QCOMPARE(published->runtime.warningThreshold, std::optional<std::uint32_t>{600});
      QCOMPARE(published->runtime.criticalThreshold, std::optional<std::uint32_t>{900});
    }
    QVERIFY(diagnostic.get().succeeded());
    QCOMPARE(observedThreshold, std::optional<std::uint32_t>{512});
    QCOMPARE(system.stateSnapshot().get(), published.get());
  }
  void refreshPublishesOneCompleteSnapshotAndNestedSessionsSeeWorkingState() {
    auto raw = std::make_shared<RecordingUwf>();
    app::PrecheckedUwf other(raw);
    std::promise<void> updated;
    std::promise<void> release;
    auto updatedFuture = updated.get_future();
    const auto released = release.get_future().share();
    std::atomic<bool> internalLatest = false;
    raw->recording->action = [](const Request& request, const Context&) {
      const auto* number = std::get_if<GetNumber>(&request);
      if (!number) return Response::fail(ErrorKind::Unsupported, "Unexpected native operation");
      return Response::success(number->property == NumberProperty::WarningThreshold ? std::uint32_t{600} : std::uint32_t{900});
    };
    app::PrecheckedUwf system(raw, &compat::inferUwfRequestFailure, [&](const UwfTransport& transport, UwfStateFacts& working, const Context& context) {
      const auto warning = transport.execute(GetNumber{NumberProperty::WarningThreshold}, context);
      if (warning.failure) return warning;
      (void)app::recordUwfState(working, GetNumber{NumberProperty::WarningThreshold}, warning);
      other.synchronize([&] {
        const auto critical = transport.execute(GetNumber{NumberProperty::CriticalThreshold}, context);
        if (critical.failure) return;
        (void)app::recordUwfState(working, GetNumber{NumberProperty::CriticalThreshold}, critical);
        internalLatest = working.runtime.warningThreshold == 600u && working.runtime.criticalThreshold == 900u;
        working.runtime.shutdownPending = true;
      });
      updated.set_value();
      released.wait();
      return Response::success();
    });
    system.updateState(state());
    std::future<Response> refresh;
    std::future<UwfStateFacts> reader;
    bool finished = false;
    const auto cleanup = qScopeGuard([&] {
      if (!finished) release.set_value();
      if (refresh.valid()) refresh.wait();
      if (reader.valid()) reader.wait();
    });
    refresh = std::async(std::launch::async, [&] { return system.refreshState(); });
    QVERIFY(updatedFuture.wait_for(5s) == std::future_status::ready);
    reader = std::async(std::launch::async, [&] { return system.state(); });
    QVERIFY(reader.wait_for(1s) == std::future_status::ready);
    const auto before = reader.get();
    QCOMPARE(before.runtime.warningThreshold, std::optional<std::uint32_t>{512});
    QCOMPARE(before.runtime.criticalThreshold, std::optional<std::uint32_t>{768});
    QVERIFY(!before.runtime.shutdownPending);
    QVERIFY(internalLatest.load());
    release.set_value();
    finished = true;
    QVERIFY(refresh.wait_for(5s) == std::future_status::ready);
    QVERIFY(refresh.get().succeeded());
    const auto after = system.state();
    QCOMPARE(after.runtime.warningThreshold, std::optional<std::uint32_t>{600});
    QCOMPARE(after.runtime.criticalThreshold, std::optional<std::uint32_t>{900});
    QCOMPARE(after.runtime.shutdownPending, std::optional{true});
  }
  void failedRefreshPreservesTheWriteEffectAndBlocksWritesUntilRecovery_data() {
    QTest::addColumn<int>("failureMode");
    QTest::newRow("returned-failure") << 0;
    QTest::newRow("standard-exception") << 1;
    QTest::newRow("unknown-exception") << 2;
  }
  void failedRefreshPreservesTheWriteEffectAndBlocksWritesUntilRecovery() {
    QFETCH(int, failureMode);
    auto raw = std::make_shared<RecordingUwf>();
    auto healthy = state();
    healthy.current.filterEnabled = false;
    bool failing = true;
    int refreshes = 0;
    raw->recording->action = [](const Request& request, const Context&) {
      if (isWrite(request)) return Response::success(std::monostate{}, Effect::Confirmed);
      return Response::success(std::uint32_t{600});
    };
    app::PrecheckedUwf system(
        raw, &compat::inferUwfRequestFailure,
        [&](const UwfTransport& transport, UwfStateFacts& working, const Context& context) {
          ++refreshes;
          const auto read = transport.execute(GetNumber{NumberProperty::WarningThreshold}, context);
          if (read.failure) return read;
          (void)app::recordUwfState(working, GetNumber{NumberProperty::WarningThreshold}, read);
          if (failing) {
            if (failureMode == 1) throw std::logic_error("State observation failed");
            if (failureMode == 2) throw 42;
            return Response::fail(ErrorKind::AccessDenied, "State observation failed", Effect::None, {{"fixture", "RefreshState", 5, "original error"}});
          }
          return Response::success();
        });
    system.updateState(healthy);
    const auto response = system.execute(ResetSettings{});
    QVERIFY(response.failure);
    QCOMPARE(response.effect, Effect::Confirmed);
    QCOMPARE(response.failure->effect, Effect::Confirmed);
    QVERIFY(response.failure->message.find("write completed") != std::string::npos);
    QVERIFY(system.state().refreshFailure);
    // An incomplete refresh must discard its partial candidate and preserve the last complete baseline.
    QCOMPARE(system.state().runtime.warningThreshold, healthy.runtime.warningThreshold);
    auto replacement = system.state();
    replacement.refreshFailure.reset();
    system.updateState(std::move(replacement));
    QVERIFY(system.state().refreshFailure);
    const auto calls = raw->recording->calls.size();
    const auto blocked = system.execute(SetNumber{NumberProperty::CriticalThreshold, 900}, {{}, &healthy});
    QVERIFY(blocked.failure);
    QCOMPARE(blocked.effect, Effect::None);
    QCOMPARE(raw->recording->calls.size(), calls);
    QVERIFY(system.execute(GetNumber{NumberProperty::WarningThreshold}).succeeded());
    QVERIFY(system.state().refreshFailure);
    failing = false;
    QVERIFY(system.refreshState().succeeded());
    QVERIFY(!system.state().refreshFailure);
    QCOMPARE(system.state().runtime.warningThreshold, std::optional<std::uint32_t>{600});
    QVERIFY(system.execute(SetNumber{NumberProperty::CriticalThreshold, 900}).succeeded());
    QCOMPARE(refreshes, 2);
    std::vector<Request> writes;
    for (const auto& request : raw->recording->calls)
      if (isWrite(request)) writes.push_back(request);
    QCOMPARE(writes, (std::vector<Request>{ResetSettings{}, SetNumber{NumberProperty::CriticalThreshold, 900}}));
  }
  void thresholdWriteUsesOnlyItsOwnPrimitiveAndUpdatesMemory() {
    auto raw = std::make_shared<RecordingUwf>();
    app::PrecheckedUwf system(raw);
    system.updateState(state());
    const Request request = SetNumber{NumberProperty::WarningThreshold, 600};
    QVERIFY(system.execute(request).succeeded());
    QCOMPARE(raw->recording->calls, std::vector<Request>{request});
    QCOMPARE(system.state().runtime.warningThreshold, std::optional<std::uint32_t>{600});
    QCOMPARE(system.state().runtime.criticalThreshold, std::optional<std::uint32_t>{768});
  }
  void resetGetterDoesNotInventAControlDevice() {
    auto raw = std::make_shared<RecordingUwf>();
    app::PrecheckedUwf system(raw);
    auto facts = state();
    facts.runtime.controlDevicePresent = false;
    facts.runtime.resetState.set(1u);
    system.updateState(facts);
    raw->recording->action = [](const Request&, const Context&) { return Response::success(std::uint32_t{0}); };
    QVERIFY(system.execute(GetNumber{NumberProperty::ResetPersistentState}).succeeded());
    QCOMPARE(system.state().runtime.resetState.observedValue(), std::optional<std::uint32_t>{0});
    QCOMPARE(system.state().runtime.controlDevicePresent, std::optional{false});
    QCOMPARE(raw->recording->calls.size(), std::size_t{1});
  }
  void filterWritesPublishKnownEffectsAndObserveTheOpaqueReset_data() {
    QTest::addColumn<int>("scenario");
    QTest::newRow("loaded-rom-disposition") << 0;
    QTest::newRow("persistent-runtime-reset") << 1;
    QTest::newRow("no-device-disk-passthrough") << 2;
  }
  void filterWritesPublishKnownEffectsAndObserveTheOpaqueReset() {
    QFETCH(int, scenario);
    auto raw = std::make_shared<RecordingUwf>();
    app::PrecheckedUwf system(raw);
    auto facts = state();
    facts.current.servicingEnabled = facts.next.servicingEnabled = false;
    facts.next.filterEnabled = true;
    facts.runtime.resetState.set(0u);
    if (scenario == 0) facts.current.overlayFlags = ObservedBitFacts::known(flags::readOnlyMedia);
    if (scenario == 1) facts.current.overlayFlags = ObservedBitFacts::known(flags::persistent);
    if (scenario == 2) {
      facts.current.filterEnabled = facts.next.filterEnabled = false;
      facts.runtime.controlDevicePresent = false;
    }
    system.updateState(facts);
    const Request request = SetBoolean{BooleanProperty::FilterEnabled, scenario == 2};
    const auto response = system.execute(request);
    QCOMPARE(response.succeeded(), scenario == 2);
    QCOMPARE(response.effect, Effect::Confirmed);
    const auto published = system.state();
    QCOMPARE(std::ranges::count(raw->recording->calls, request), std::ptrdiff_t{1});
    QCOMPARE(std::ranges::count(raw->recording->calls, Request{GetNumber{NumberProperty::ResetPersistentState}}),
             scenario == 2 ? std::ptrdiff_t{0} : std::ptrdiff_t{1});
    QCOMPARE(published.refreshFailure.has_value(), scenario != 2);
    QCOMPARE(published.next.filterEnabled, std::optional{scenario == 2});
    QCOMPARE(published.current.filterEnabled, facts.current.filterEnabled);
    QCOMPARE(published.runtime.romDisposition.valueBits, scenario == 0 ? disposition::filterChange : 0u);
    // A successful setter cannot supply the driver's reset-cache value. Failed
    // observation retains the previous value and marks the snapshot unhealthy.
    QCOMPARE(published.runtime.resetState.observedValue(), std::optional<std::uint32_t>{0});
    QCOMPARE(published.next.overlayFlags.completeValue(), std::optional<std::uint32_t>{scenario == 2 ? flags::passthrough : 0u});
  }
  void confirmedFullCommitNeedsNoSetterOrLoadedFlags() {
    const Request request = SetBoolean{BooleanProperty::OverlayCommit, true};
    for (const bool solver : {false, true}) {
      auto recording = std::make_shared<Recording>();
      int probes = 0;
      auto raw = std::make_shared<RecordingBackend>("missing-setter", recording, [&](const Request&) {
        ++probes;
        return false;
      });
      app::PrecheckedUwf system(raw, solver ? &compat::inferUwfRequestFailure : nullptr);
      auto facts = state();
      facts.current.overlayFlags = {};
      facts.runtime.controlDevicePresent = false;
      facts.runtime.romDisposition = {disposition::fullCommit, disposition::fullCommit};
      system.updateState(facts);
      QCOMPARE(system.probe(request).support, Support::Supported);
      const auto alreadySet = system.execute(request);
      QVERIFY(alreadySet.succeeded());
      QCOMPARE(alreadySet.effect, Effect::None);
      facts.runtime.romDisposition = {};
      facts.runtime.fullCommit = true;
      system.updateState(facts);
      QCOMPARE(system.probe(request).support, Support::Supported);
      const auto observed = system.execute(request);
      QVERIFY(observed.succeeded());
      QCOMPARE(observed.effect, Effect::None);
      QCOMPARE(probes, 0);
      facts.current.filterEnabled = false;
      system.updateState(facts);
      const auto inactive = system.execute(request);
      QVERIFY(inactive.failure);
      QCOMPARE(inactive.failure->kind, ErrorKind::Conflict);
      facts.current.filterEnabled = true;
      facts.current.overlayFlags = ObservedBitFacts::known(flags::readOnlyMedia);
      facts.runtime.controlDevicePresent = true;
      facts.runtime.fullCommit = false;
      system.updateState(facts);
      QCOMPARE(system.probe(request).support, Support::Unsupported);
      QCOMPARE(probes, 1);
      const auto unknownDisposition = system.execute(request);
      QVERIFY(unknownDisposition.failure);
      QCOMPARE(unknownDisposition.failure->kind, ErrorKind::Unavailable);
      QVERIFY(recording->calls.empty());
    }
  }
  void hormTransitionsPublishTheirDispositionBeforeAnotherCommand() {
    auto raw = std::make_shared<RecordingUwf>();
    app::PrecheckedUwf system(raw);
    auto facts = state();
    facts.current.overlayType = static_cast<std::uint32_t>(core::OverlayType::RAM);
    facts.current.overlayFlags = ObservedBitFacts::known(flags::readOnlyMedia);
    facts.runtime.hiberFile = facts.runtime.hormVolumesProtected = true;
    system.updateState(facts);
    QVERIFY(system.execute(SetBoolean{BooleanProperty::HormEnabled, true}).succeeded());
    QCOMPARE(system.state().runtime.horm, std::optional{true});
    QCOMPARE(system.state().runtime.romDisposition.valueBits, disposition::horm);
    QVERIFY(system.execute(SetBoolean{BooleanProperty::HormEnabled, false}).succeeded());
    QCOMPARE(system.state().runtime.horm, std::optional{false});
    QCOMPARE(system.state().runtime.romDisposition.valueBits, disposition::horm | disposition::filterChange);
    const auto commit = system.execute(SetBoolean{BooleanProperty::OverlayCommit, true});
    QVERIFY(commit.failure);
    QCOMPARE(commit.failure->kind, ErrorKind::Conflict);
    QCOMPARE(commit.effect, Effect::None);
    QCOMPARE(raw->recording->calls.size(), std::size_t{2});
  }
  void lostHormWriteReceiptInvalidatesTheOldPersistentView() {
    auto raw = std::make_shared<RecordingUwf>();
    raw->recording->action = [](const Request&, const Context&) -> Response { throw std::runtime_error("Lost HORM receipt"); };
    app::PrecheckedUwf system(raw, &compat::inferUwfRequestFailure, [](const UwfTransport&, UwfStateFacts&, const Context&) { return Response::success(); });
    auto facts = state();
    facts.runtime.horm = true;
    facts.current.overlayFlags = ObservedBitFacts::known(flags::readOnlyMedia);
    facts.targets[volumeId].persistentFileViewReady = false;
    system.updateState(std::move(facts));
    const auto response = system.execute(SetBoolean{BooleanProperty::HormEnabled, false});
    QVERIFY(response.failure);
    QCOMPARE(response.effect, Effect::Uncertain);
    QVERIFY(!system.state().targets.at(volumeId).persistentFileViewReady.has_value());
  }
  void resettingDefaultsRefreshesLiveValuesWithoutLosingTheWriteReceipt_data() {
    QTest::addColumn<bool>("failCritical");
    QTest::newRow("complete-refresh") << false;
    QTest::newRow("failed-read-preserves-published-value") << true;
  }
  void resettingDefaultsRefreshesLiveValuesWithoutLosingTheWriteReceipt() {
    QFETCH(bool, failCritical);
    auto raw = std::make_shared<RecordingUwf>();
    app::PrecheckedUwf system(raw);
    auto facts = state();
    facts.current.filterEnabled = false;
    facts.runtime.warningThreshold = 600u;
    facts.runtime.criticalThreshold = 900u;
    facts.runtime.controlDevicePresent = false;
    system.updateState(facts);
    raw->recording->action = [failCritical](const Request& request, const Context&) {
      if (std::holds_alternative<ResetSettings>(request)) return Response::success(std::monostate{}, Effect::Confirmed);
      if (std::holds_alternative<GetBoolean>(request)) return Response::success(false);
      if (const auto* number = std::get_if<GetNumber>(&request)) {
        if (number->property == NumberProperty::CriticalThreshold && failCritical)
          return Response::fail(ErrorKind::AccessDenied, "Critical threshold refresh denied", Effect::None,
                                {{"fixture", "GetCriticalThreshold", 5, "original read error"}});
        const auto value = number->property == NumberProperty::MaximumOverlaySize  ? 1024u
                           : number->property == NumberProperty::WarningThreshold  ? 256u
                           : number->property == NumberProperty::CriticalThreshold ? 512u
                                                                                   : 0u;
        return Response::success(value);
      }
      if (const auto* inventory = std::get_if<GetVolumes>(&request)) {
        if (inventory->session == Session::Current) return Response::success(VolumeInventory{{{volumeId, "C:", true, false, {}}}, true});
        return Response::success(VolumeInventory{});
      }
      if (std::holds_alternative<GetFileExclusions>(request) || std::holds_alternative<GetRegistryExclusions>(request))
        return Response::success(std::vector<std::string>{});
      if (std::holds_alternative<GetSwapfileSize>(request)) return Response::success(std::uint32_t{0});
      return Response::fail(ErrorKind::Unsupported, "Unexpected refresh capability");
    };
    const auto response = system.execute(ResetSettings{});
    QCOMPARE(response.succeeded(), !failCritical);
    QCOMPARE(response.effect, Effect::Confirmed);
    QCOMPARE(response.warnings.empty(), !failCritical);
    const auto published = system.state();
    QCOMPARE(published.refreshFailure.has_value(), failCritical);
    QCOMPARE(published.runtime.warningThreshold, std::optional<std::uint32_t>{failCritical ? 600u : 256u});
    QCOMPARE(published.runtime.criticalThreshold, std::optional<std::uint32_t>{failCritical ? 900u : 512u});
    QCOMPARE(published.runtime.controlDevicePresent, std::optional{false});
    QCOMPARE(volumePresence(published.current, volumeId), std::optional{true});
    QCOMPARE(volumePresence(published.next, volumeId), std::optional{failCritical});
    QCOMPARE(raw->recording->calls.front(), Request{ResetSettings{}});
    QCOMPARE(std::ranges::count_if(raw->recording->calls, [](const auto& request) { return isWrite(request); }), std::ptrdiff_t{1});
  }
  void sameTypeWritePreservesFlagsForTheNextBitEdit() {
    auto raw = std::make_shared<RecordingUwf>();
    app::PrecheckedUwf system(raw);
    auto facts = state();
    facts.current.filterEnabled = false;
    facts.next.overlayType = static_cast<std::uint32_t>(core::OverlayType::Disk);
    facts.next.overlayFlags = ObservedBitFacts::known(0x80000000u);
    system.updateState(facts);
    QVERIFY(system.execute(SetNumber{NumberProperty::OverlayType, static_cast<std::uint32_t>(core::OverlayType::Disk)}).succeeded());
    QCOMPARE(system.state().next.overlayFlags.completeValue(), std::optional<std::uint32_t>{0x80000000u});
    QVERIFY(system.execute(SetOverlayOption{OverlayOption::Persistent, true}).succeeded());
    QCOMPARE(raw->recording->calls, (std::vector<Request>{SetNumber{NumberProperty::OverlayType, static_cast<std::uint32_t>(core::OverlayType::Disk)},
                                                          SetNumber{NumberProperty::OverlayFlags, 0x80000002u}}));
  }
  void swapfileCapacityObservationsPreservePrimitiveReceipts_data() {
    QTest::addColumn<bool>("capacityKnown");
    QTest::addColumn<quint32>("capacity");
    QTest::addColumn<bool>("inference");
    QTest::addColumn<int>("receipt");
    struct Case {
      const char* name;
      bool known;
      quint32 capacity;
    };
    const Case cases[]{
        {"ram-512", true, 512}, {"unknown", false, 0}, {"zero", true, 0}, {"signed-high-bit", true, 0x80000000u}, {"dword-max", true, 0xffffffffu}};
    constexpr const char* receipts[]{"success", "failed-before-effect", "failed-after-effect"};
    for (const auto& value : cases)
      for (const bool inference : {false, true})
        for (int receipt = 0; receipt < 3; ++receipt)
          QTest::newRow(qUtf8Printable(
              QStringLiteral("%1/inference-%2/%3").arg(QString::fromLatin1(value.name)).arg(inference).arg(QString::fromLatin1(receipts[receipt]))))
              << value.known << value.capacity << inference << receipt;
  }
  void swapfileCapacityObservationsPreservePrimitiveReceipts() {
    QFETCH(bool, capacityKnown);
    QFETCH(quint32, capacity);
    QFETCH(bool, inference);
    QFETCH(int, receipt);
    auto raw = std::make_shared<RecordingUwf>();
    int refreshes = 0;
    app::PrecheckedUwf system(raw, inference ? &compat::inferUwfRequestFailure : nullptr, [&](const UwfTransport&, UwfStateFacts&, const Context&) {
      ++refreshes;
      return Response::success();
    });
    auto facts = state();
    facts.current.filterEnabled = false;
    facts.next.overlayType = static_cast<std::uint32_t>(core::OverlayType::RAM);
    facts.next.maximumOverlaySize = capacityKnown ? std::optional<std::uint32_t>{capacity} : std::nullopt;
    system.updateState(std::move(facts));
    Response primitive = Response::success(std::monostate{}, Effect::Confirmed);
    if (receipt != 0) {
      primitive = Response::fail(ErrorKind::InvalidArgument, "Native swapfile file operation failed", receipt == 1 ? Effect::None : Effect::Uncertain,
                                 {{"Native", "UwfCfgSetVolumeSwapfileSize", static_cast<std::int32_t>(0x80070057u), "Native file operation result"}});
    }
    raw->recording->action = [primitive](const Request&, const Context&) { return primitive; };
    const auto response = system.execute(CreateSwapfile{volumeId});
    const bool rejectedByCapacity = capacityKnown && (capacity == 0 || capacity > core::kDiskOverlayMaxSizeMb);
    if (rejectedByCapacity) {
      QVERIFY(raw->recording->calls.empty());
      QVERIFY(response.failure);
      QCOMPARE(response.failure->kind, ErrorKind::InvalidArgument);
      QCOMPARE(response.effect, Effect::None);
      QCOMPARE(refreshes, 0);
      QVERIFY(!system.state().refreshFailure);
      return;
    }
    QCOMPARE(raw->recording->calls, (std::vector<Request>{CreateSwapfile{volumeId}}));
    QCOMPARE(response.succeeded(), primitive.succeeded());
    QCOMPARE(response.effect, primitive.effect);
    QCOMPARE(refreshes, receipt == 1 ? 0 : 1);
    QVERIFY(!system.state().refreshFailure);
    if (primitive.failure) {
      QVERIFY(response.failure);
      QCOMPARE(response.failure->kind, primitive.failure->kind);
      QCOMPARE(response.failure->effect, primitive.failure->effect);
      QCOMPARE(response.failure->message, primitive.failure->message);
      QCOMPARE(response.failure->diagnostics.size(), std::size_t{1});
      const auto& diagnostic = response.failure->diagnostics.front();
      const auto& expected = primitive.failure->diagnostics.front();
      QCOMPARE(diagnostic.backend, expected.backend);
      QCOMPARE(diagnostic.operation, expected.operation);
      QCOMPARE(diagnostic.code, expected.code);
      QCOMPARE(diagnostic.detail, expected.detail);
    } else {
      QCOMPARE(system.state().next.overlayType, std::optional<std::uint32_t>{static_cast<std::uint32_t>(core::OverlayType::Disk)});
      QCOMPARE(system.state().next.volumes.find(volumeId)->swapfileMarker, std::optional<std::uint32_t>{1});
    }
  }
  void selectingSwapfileKeepsItsReceiptWhenConfigurationRefreshFails_data() {
    QTest::addColumn<bool>("wasDisk");
    QTest::newRow("ram-to-disk") << false;
    QTest::newRow("disk-via-ram-to-disk") << true;
  }
  void selectingSwapfileKeepsItsReceiptWhenConfigurationRefreshFails() {
    QFETCH(bool, wasDisk);
    auto raw = std::make_shared<RecordingUwf>();
    app::PrecheckedUwf system(raw);
    auto facts = state();
    facts.current.filterEnabled = false;
    facts.next.overlayType = static_cast<std::uint32_t>(wasDisk ? core::OverlayType::Disk : core::OverlayType::RAM);
    facts.next.overlayFlags = ObservedBitFacts::known(0x80000002u);
    system.updateState(facts);
    raw->recording->action = [](const Request& request, const Context&) {
      return isWrite(request) ? Response::success(std::monostate{}, Effect::Confirmed)
                              : Response::fail(ErrorKind::Unavailable, "Configuration observation unavailable");
    };
    const auto response = system.execute(CreateSwapfile{volumeId});
    QVERIFY(response.failure);
    QVERIFY(response.failure->message.find("write completed") != std::string::npos);
    QCOMPARE(response.effect, Effect::Confirmed);
    QVERIFY(!response.warnings.empty());
    std::vector<Request> writes;
    for (const auto& request : raw->recording->calls)
      if (isWrite(request)) writes.push_back(request);
    QCOMPARE(writes, (std::vector<Request>{CreateSwapfile{volumeId}}));
    for (const auto session : {Session::Current, Session::Next}) {
      QCOMPARE(std::ranges::count(raw->recording->calls, Request{GetBoolean{BooleanProperty::FilterEnabled, session}}), std::ptrdiff_t{1});
      QCOMPARE(std::ranges::count(raw->recording->calls, Request{GetNumber{NumberProperty::OverlayFlags, session}}), std::ptrdiff_t{1});
    }
    const auto published = system.state();
    QVERIFY(published.refreshFailure);
    QCOMPARE(published.next.overlayType, std::optional<std::uint32_t>{static_cast<std::uint32_t>(core::OverlayType::Disk)});
    QCOMPARE(published.next.overlayFlags.bits()->knownMask, facts.next.overlayFlags.bits()->knownMask);
    QCOMPARE(published.next.overlayFlags.completeValue(), std::optional<std::uint32_t>{wasDisk ? 0x80000001u : 0x80000003u});
    QCOMPARE(published.next.volumes.find(volumeId)->swapfileMarker, std::optional<std::uint32_t>{1});
  }
  void individualVolumeReceiptsConfirmMembershipOnlyInTheirSession() {
    struct Case {
      Request request;
      Value value;
      Session session;
      bool insertsMissing = false;
    };
    const Case cases[]{
        {SetVolume{volumeId, VolumeProperty::BindByDriveLetter, true}, std::monostate{}, Session::Next, true},
        {GetVolume{volumeId, Session::Current}, Volume{volumeId, "C:", true, false, {}}, Session::Current, true},
        {GetFileExclusions{volumeId, Session::Current}, std::vector<std::string>{}, Session::Current, false},
        {EditFileExclusion{volumeId, "\\Logs", ExclusionAction::Add}, std::monostate{}, Session::Next, true},
        {GetSwapfileSize{volumeId, Session::Current}, std::uint32_t{0}, Session::Current, false},
        {CreateSwapfile{volumeId}, std::monostate{}, Session::Next, true},
    };
    for (const auto& item : cases) {
      // Without a confirmed session inventory, single-volume receipts never fabricate one.
      UwfStateFacts unobserved;
      const auto unobservedUpdate =
          app::recordUwfState(unobserved, item.request, Response::success(item.value, isWrite(item.request) ? Effect::Confirmed : Effect::None));
      const auto& unobservedSession = item.session == Session::Current ? unobserved.current : unobserved.next;
      const auto& unobservedOther = item.session == Session::Current ? unobserved.next : unobserved.current;
      QVERIFY(!static_cast<bool>(unobservedSession.volumes));
      QVERIFY(!static_cast<bool>(unobservedOther.volumes));
      QCOMPARE(volumePresence(unobservedSession, volumeId), std::nullopt);
      if (isWrite(item.request)) QCOMPARE(unobservedUpdate, app::UwfStateUpdate::RefreshRequired);

      // With an observed session inventory, writes and GetVolume record membership in
      // their own session; read-only sub-property queries never fabricate a torn entry.
      UwfStateFacts facts;
      (item.session == Session::Current ? facts.current : facts.next).volumes.emplace();
      (void)app::recordUwfState(facts, item.request, Response::success(item.value, isWrite(item.request) ? Effect::Confirmed : Effect::None));
      const auto& observed = item.session == Session::Current ? facts.current : facts.next;
      const auto& other = item.session == Session::Current ? facts.next : facts.current;
      QCOMPARE(volumePresence(observed, volumeId), std::optional{item.insertsMissing});
      if (item.insertsMissing && !std::holds_alternative<GetVolume>(item.request))
        QVERIFY(!observed.volumes.find(volumeId)->protectedVolume.has_value());
      QVERIFY(!static_cast<bool>(other.volumes));
    }
  }
  void aNewlyObservedNextVolumeParticipatesInAllVolumeOperationsWithoutReenumeration() {
    auto raw = std::make_shared<RecordingUwf>();
    app::PrecheckedUwf system(raw);
    const auto observed = state();
    auto published = observed;
    published.next.volumes.emplace();
    system.updateState(std::move(published));
    const Request read = GetVolume{volumeId, Session::Next};
    const Request protect = SetVolume{volumeId, VolumeProperty::Protected, true};
    const Request unprotect = SetVolume{volumeId, VolumeProperty::Protected, false};
    raw->recording->action = [](const Request& request, const Context&) {
      return isWrite(request) ? Response::success(std::monostate{}, Effect::Confirmed) : Response::success(Volume{volumeId, "C:", false, false, {}});
    };
    QVERIFY(system.execute(read, {{}, &observed}).succeeded());
    QVERIFY(system.execute(protect).succeeded());
    QCOMPARE(call(system, GetAllUnprotected{}).value, std::optional{false});
    const auto result = call(system, UnprotectAll{});
    QVERIFY(!result.batchFailure);
    QCOMPARE(result.items.size(), std::size_t{1});
    QCOMPARE(result.items.front().confirmedProtection, std::optional{false});
    QCOMPARE(call(system, GetAllUnprotected{}).value, std::optional{true});
    QCOMPARE(raw->recording->calls, (std::vector<Request>{read, protect, unprotect}));
  }
  void completeVolumeEnumerationWithdrawsOnlyMissingConfiguration() {
    auto facts = state();
    auto& removed = *facts.next.volumes.findMutable(volumeId);
    removed.swapfileMarker = 1u;
    const auto retainedId = "aaaaaaaa-2222-3333-4444-555555555555";
    facts.next.volumes.upsert(retainedId) = removed;
    const auto reply = Response::success(VolumeInventory{{{retainedId, "D:", true, false, {}}}, true});
    QCOMPARE(app::recordUwfState(facts, GetVolumes{Session::Next}, reply), app::UwfStateUpdate::Complete);
    QCOMPARE(volumePresence(facts.next, volumeId), std::optional{false});
    QVERIFY(facts.next.volumes.find(volumeId) == nullptr);
    QCOMPARE(resolvedPhysicalDriveLetter(facts, volumeId), std::optional<std::string>{"C:"});
    const auto& retained = *facts.next.volumes.find(retainedId);
    QCOMPARE(volumePresence(facts.next, retainedId), std::optional{true});
    QCOMPARE(retained.driveLetter, std::optional<std::string>{"D:"});
    QVERIFY(retained.fileExclusions.has_value());
    QCOMPARE(retained.swapfileMarker, std::optional<std::uint32_t>{1});
  }
  void onlineSwapfileRequestDoesNotRegisterAnAbsentVolume() {
    auto raw = std::make_shared<RecordingUwf>();
    app::PrecheckedUwf system(raw, nullptr);
    auto facts = state();
    facts.next.volumes.emplace();
    facts.targets[volumeId].volumeEligibility = VolumeAdmission{true, true};
    system.updateState(facts);
    const auto result = system.execute(CreateSwapfile{volumeId});
    QVERIFY(result.failure);
    QCOMPARE(result.failure->kind, ErrorKind::AccessDenied);
    QCOMPARE(result.effect, Effect::None);
    QVERIFY(raw->recording->calls.empty());
  }
  void partialSwapfileCreationKeepsEachAcknowledgedPrimitive() {
    auto raw = std::make_shared<RecordingUwf>();
    app::PrecheckedUwf system(raw);
    auto facts = state();
    facts.current.filterEnabled = false;
    facts.next.volumes.emplace();
    facts.targets[volumeId].volumeEligibility = VolumeAdmission{true, true};
    system.updateState(facts);
    raw->recording->action = [](const Request& request, const Context&) {
      if (!isWrite(request)) return Response::fail(ErrorKind::Unavailable, "Refresh data unavailable");
      if (std::holds_alternative<CreateSwapfile>(request)) return Response::fail(ErrorKind::Failed, "Marker write failed", Effect::None);
      return Response::success(std::monostate{}, Effect::Confirmed);
    };
    const auto response = system.execute(CreateSwapfile{volumeId});
    QVERIFY(response.failure);
    QCOMPARE(response.effect, Effect::Confirmed);
    QCOMPARE(std::ranges::count_if(raw->recording->calls, [](const auto& request) { return isWrite(request); }), std::ptrdiff_t{2});
    QCOMPARE(std::ranges::count(raw->recording->calls, Request{CreateSwapfile{volumeId}}), std::ptrdiff_t{1});
    const auto published = system.state();
    QCOMPARE(volumePresence(published.next, volumeId), std::optional{true});
    QCOMPARE(published.next.volumes.find(volumeId)->protectedVolume, std::optional{false});
    QCOMPARE(published.next.volumes.find(volumeId)->bindByDriveLetter, std::optional{false});
    QCOMPARE(published.next.volumes.find(volumeId)->swapfileMarker, std::optional<std::uint32_t>{0});
    QCOMPARE(published.next.overlayType, facts.next.overlayType);
    QCOMPARE(published.next.overlayFlags.completeValue(), facts.next.overlayFlags.completeValue());
  }
  void leavingServicingDoesNotSkipASubsequentFilterWrite() {
    auto raw = std::make_shared<RecordingUwf>();
    int refreshes = 0;
    app::PrecheckedUwf system(raw, &compat::inferUwfRequestFailure, [&](const UwfTransport& transport, UwfStateFacts& working, const Context& context) {
      ++refreshes;
      const auto filter = transport.execute(GetBoolean{BooleanProperty::FilterEnabled, Session::Next}, context);
      if (filter.failure) return filter;
      const auto reset = transport.execute(GetNumber{NumberProperty::ResetPersistentState}, context);
      if (reset.failure) return reset;
      (void)app::recordUwfState(working, GetBoolean{BooleanProperty::FilterEnabled, Session::Next}, filter);
      (void)app::recordUwfState(working, GetNumber{NumberProperty::ResetPersistentState}, reset);
      working.runtime.servicingStatus = servicingStatus::completed;
      return Response::success();
    });
    auto facts = state();
    facts.runtime.servicingStatus = servicingStatus::started;
    facts.runtime.savedServicingFilter = SavedFilterState::Enabled;
    system.updateState(facts);
    bool nativeNextFilter = false;
    raw->recording->action = [&](const Request& request, const Context&) {
      if (const auto* value = std::get_if<SetBoolean>(&request)) {
        nativeNextFilter = value->property == BooleanProperty::FilterEnabled ? value->value : true;
        return Response::success(std::monostate{}, Effect::Confirmed);
      }
      const auto* value = std::get_if<GetBoolean>(&request);
      if (value && value->property == BooleanProperty::FilterEnabled) return Response::success(nativeNextFilter);
      if (std::holds_alternative<GetNumber>(request)) return Response::success(std::uint32_t{0});
      return Response::fail(ErrorKind::Unavailable, "This fixture publishes only the restored filter");
    };
    QVERIFY(system.execute(SetBoolean{BooleanProperty::ServicingEnabled, false}).succeeded());
    QCOMPARE(system.state().next.filterEnabled, std::optional{true});
    QCOMPARE(system.state().runtime.servicingStatus, std::optional<std::uint32_t>{servicingStatus::completed});
    QVERIFY(system.execute(SetBoolean{BooleanProperty::FilterEnabled, false}).succeeded());
    std::vector<Request> writes;
    for (const auto& request : raw->recording->calls)
      if (isWrite(request)) writes.push_back(request);
    QCOMPARE(writes, (std::vector<Request>{SetBoolean{BooleanProperty::ServicingEnabled, false}, SetBoolean{BooleanProperty::FilterEnabled, false}}));
    QCOMPARE(refreshes, 2);
    QVERIFY(std::ranges::find(raw->recording->calls, Request{GetBoolean{BooleanProperty::FilterEnabled, Session::Next}}) != raw->recording->calls.end());
  }
  void optionIntentComposesOneRawWriteFromThePublishedOpaqueFlags() {
    auto raw = std::make_shared<RecordingUwf>();
    app::PrecheckedUwf system(raw);
    auto facts = state();
    facts.current.filterEnabled = false;
    facts.next.overlayFlags = ObservedBitFacts::known(0x80000001u);
    system.updateState(facts);
    QVERIFY(system.execute(SetOverlayOption{OverlayOption::Persistent, true}).succeeded());
    QCOMPARE(raw->recording->calls, (std::vector<Request>{SetNumber{NumberProperty::OverlayFlags, 0x80000003u}}));
    QCOMPARE(system.state().next.overlayFlags.completeValue(), std::optional<std::uint32_t>{0x80000003u});
  }
  void clearUsesOnlyOneRemovalPerPublishedEntryAndKeepsPartialEffects_data() {
    QTest::addColumn<bool>("failSecond");
    QTest::newRow("all-removed") << false;
    QTest::newRow("second-fails") << true;
  }
  void clearUsesOnlyOneRemovalPerPublishedEntryAndKeepsPartialEffects() {
    QFETCH(bool, failSecond);
    auto raw = std::make_shared<RecordingUwf>();
    app::PrecheckedUwf system(raw);
    auto facts = state();
    facts.next.registryExclusions = std::vector<std::string>{"HKEY_LOCAL_MACHINE\\SOFTWARE\\One", "HKEY_LOCAL_MACHINE\\SOFTWARE\\Two",
                                                             "HKEY_LOCAL_MACHINE\\SOFTWARE\\Three"};
    system.updateState(facts);
    raw->recording->action = [raw, failSecond](const Request& request, const Context&) {
      if (!isWrite(request)) return Response::fail(ErrorKind::Unavailable, "Refresh data unavailable");
      if (failSecond && raw->recording->calls.size() == 2)
        return Response::fail(ErrorKind::Failed, "Second removal failed", Effect::None, {{"fixture", "Remove", 42, "Original failure"}});
      return Response::success(std::monostate{}, Effect::Confirmed);
    };
    const auto response = system.execute(EditRegistryExclusion{{}, ExclusionAction::Clear});
    QCOMPARE(response.succeeded(), !failSecond);
    QCOMPARE(response.effect, Effect::Confirmed);
    QCOMPARE(std::ranges::count_if(raw->recording->calls, [](const auto& request) { return isWrite(request); }),
             failSecond ? std::ptrdiff_t{2} : std::ptrdiff_t{3});
    for (const auto& request : raw->recording->calls)
      if (isWrite(request)) QCOMPARE(std::get<EditRegistryExclusion>(request).action, ExclusionAction::Remove);
    if (failSecond) {
      QCOMPARE(response.failure->diagnostics.back().code, std::int64_t{42});
      QCOMPARE(system.state().next.registryExclusions,
               (std::optional<std::vector<std::string>>{std::vector<std::string>{"HKEY_LOCAL_MACHINE\\SOFTWARE\\Two", "HKEY_LOCAL_MACHINE\\SOFTWARE\\Three"}}));
    } else {
      QVERIFY(system.state().next.registryExclusions->empty());
    }
    raw->recording->action = {};
  }
  void bindingWithoutAKnownChangeRetainsTheProviderResult_data() {
    QTest::addColumn<bool>("inference");
    QTest::addColumn<bool>("bindingKnown");
    QTest::addColumn<bool>("requested");
    QTest::newRow("matching/inference-on") << true << true << false;
    QTest::newRow("matching/inference-off") << false << true << true;
    QTest::newRow("unknown/inference-on") << true << false << true;
    QTest::newRow("unknown/inference-off") << false << false << false;
  }
  void bindingWithoutAKnownChangeRetainsTheProviderResult() {
    QFETCH(bool, inference);
    QFETCH(bool, bindingKnown);
    QFETCH(bool, requested);
    auto raw = std::make_shared<RecordingUwf>();
    app::PrecheckedUwf system(raw, inference ? &compat::inferUwfRequestFailure : nullptr);
    auto facts = state();
    facts.next.volumes.findMutable(volumeId)->bindByDriveLetter = bindingKnown ? std::optional{requested} : std::nullopt;
    const Request binding = SetVolume{volumeId, VolumeProperty::BindByDriveLetter, requested};
    system.updateState(facts);
    QVERIFY(system.execute(binding).succeeded());
    QCOMPARE(raw->recording->calls, std::vector<Request>{binding});

    facts.targets[volumeId].volumeEligibility = VolumeAdmission{false, false};
    system.updateState(facts);
    raw->recording->calls.clear();
    raw->recording->action = [](const Request&, const Context&) { return Response::fail(ErrorKind::AccessDenied, "Provider denied write access"); };
    const auto denied = system.execute(binding);
    QVERIFY(denied.failure);
    QCOMPARE(denied.failure->kind, ErrorKind::AccessDenied);
    QCOMPARE(raw->recording->calls, std::vector<Request>{binding});

    facts.administrator = false;
    system.updateState(facts);
    raw->recording->calls.clear();
    const auto nonAdmin = system.execute(binding);
    QVERIFY(nonAdmin.failure);
    QCOMPARE(nonAdmin.failure->kind, ErrorKind::AccessDenied);
    QVERIFY(raw->recording->calls.empty());
  }
  void changingBindingRejectsOnlyKnownNonfixedMedia() {
    const Request binding = SetVolume{volumeId, VolumeProperty::BindByDriveLetter, true};
    for (const bool inference : {false, true}) {
      auto raw = std::make_shared<RecordingUwf>();
      app::PrecheckedUwf system(raw, inference ? &compat::inferUwfRequestFailure : nullptr);
      auto facts = state();
      system.updateState(facts);
      QVERIFY(system.execute(binding).succeeded());
      QCOMPARE(raw->recording->calls, std::vector<Request>{binding});

      facts.targets[volumeId].volumeEligibility = VolumeAdmission{false, false};
      system.updateState(facts);
      raw->recording->calls.clear();
      const auto rejected = system.execute(binding);
      QVERIFY(rejected.failure);
      QCOMPARE(rejected.failure->kind, ErrorKind::Conflict);
      QVERIFY(raw->recording->calls.empty());
    }
  }
  void missingVolumeCompositionCanRouteEachPrimitiveToADifferentBackend() {
    auto registration = std::make_shared<Recording>();
    auto protection = std::make_shared<Recording>();
    auto binding = std::make_shared<Recording>();
    auto first =
        std::make_shared<RecordingBackend>("registration", registration, [](const Request& request) { return std::holds_alternative<AddVolume>(request); });
    auto second = std::make_shared<RecordingBackend>("protection", protection, [](const Request& request) {
      const auto* value = std::get_if<SetVolume>(&request);
      return value && value->property == VolumeProperty::Protected;
    });
    auto third = std::make_shared<RecordingBackend>("binding", binding, [](const Request& request) {
      const auto* value = std::get_if<SetVolume>(&request);
      return value && value->property == VolumeProperty::BindByDriveLetter;
    });
    auto router = std::make_shared<FallbackUwf>(std::vector<std::shared_ptr<Backend>>{first, second, third});
    app::PrecheckedUwf system(router);
    auto facts = state();
    facts.current.filterEnabled = false;
    facts.next.volumes.emplace();
    facts.targets[volumeId].volumeEligibility = VolumeAdmission{true, true};
    system.updateState(facts);
    const auto response = system.execute(SetVolume{volumeId, VolumeProperty::Protected, true, "C:", true});
    QVERIFY(response.failure);
    QVERIFY(system.state().refreshFailure);
    QCOMPARE(response.effect, Effect::Confirmed);
    QCOMPARE(registration->calls, (std::vector<Request>{AddVolume{volumeId, "C:"}}));
    QCOMPARE(protection->calls, (std::vector<Request>{SetVolume{volumeId, VolumeProperty::Protected, true}}));
    QCOMPARE(binding->calls, (std::vector<Request>{SetVolume{volumeId, VolumeProperty::BindByDriveLetter, true}}));
    QCOMPARE(volumePresence(system.state().next, volumeId), std::optional{true});
    QCOMPARE(system.state().next.volumes.find(volumeId)->bindByDriveLetter, std::optional{true});
  }
  void derivedFindAndRegistryPersistenceArePureStateOperations() {
    auto raw = std::make_shared<RecordingUwf>();
    app::PrecheckedUwf system(raw);
    auto facts = state();
    facts.current.volumes.findMutable(volumeId)->fileExclusions = std::vector<std::string>{"\\Data"};
    facts.current.registryExclusions = std::vector<std::string>{"HKEY_LOCAL_MACHINE\\SOFTWARE\\Example"};
    system.updateState(facts);
    const auto file = system.execute(FindFileExclusion{volumeId, "\\DATA"});
    const auto registry = system.execute(FindRegistryExclusion{"hkey_local_machine\\software\\example"});
    const auto durability = system.execute(GetBoolean{BooleanProperty::RegistryChangesAlwaysPersisted});
    QVERIFY(file.succeeded() && std::get<bool>(file.value));
    QVERIFY(registry.succeeded() && std::get<bool>(registry.value));
    QVERIFY(durability.succeeded() && !std::get<bool>(durability.value));
    facts.current.filterEnabled = false;
    system.updateState(facts);
    const auto persistent = system.execute(GetBoolean{BooleanProperty::RegistryChangesAlwaysPersisted});
    QVERIFY(persistent.succeeded() && std::get<bool>(persistent.value));
    QVERIFY(raw->recording->calls.empty());
  }
  void unknownCompositionInputsFailWithoutProbingForTheirValues() {
    auto raw = std::make_shared<RecordingUwf>();
    app::PrecheckedUwf system(raw);
    system.updateState({});
    const std::vector<Request> requests{SetOverlayOption{OverlayOption::Persistent, true},
                                        EditRegistryExclusion{{}, ExclusionAction::Clear},
                                        CreateSwapfile{volumeId},
                                        SetVolume{volumeId, VolumeProperty::Protected, true},
                                        FindRegistryExclusion{"HKEY_LOCAL_MACHINE\\SOFTWARE\\Example"},
                                        GetBoolean{BooleanProperty::RegistryChangesAlwaysPersisted}};
    for (const auto& request : requests) {
      const auto response = system.execute(request);
      QVERIFY(response.failure.has_value());
      QCOMPARE(response.effect, Effect::None);
    }
    QVERIFY(raw->recording->calls.empty());
  }
  void explicitReadsPublishTheirValuesAndFailedReadsPreserveTheKnownField() {
    auto raw = std::make_shared<RecordingUwf>();
    app::PrecheckedUwf system(raw);
    system.updateState(state());
    bool fail = false;
    raw->recording->action = [&](const Request& request, const Context&) {
      if (fail) return Response::fail(ErrorKind::Failed, "Explicit read failed");
      if (std::holds_alternative<GetBoolean>(request)) return Response::success(false);
      return Response::success(std::uint32_t{123});
    };
    const Request number = GetNumber{NumberProperty::WarningThreshold};
    QVERIFY(system.execute(number).succeeded());
    QCOMPARE(system.state().runtime.warningThreshold, std::optional<std::uint32_t>{123});
    fail = true;
    QVERIFY(system.execute(number).failure.has_value());
    QCOMPARE(system.state().runtime.warningThreshold, std::optional<std::uint32_t>{123});
    QCOMPARE(system.state().runtime.criticalThreshold, std::optional<std::uint32_t>{768});
    fail = false;
    const Request boolean = GetBoolean{BooleanProperty::FilterEnabled};
    QVERIFY(system.execute(boolean).succeeded());
    QCOMPARE(system.state().current.filterEnabled, std::optional{false});
    fail = true;
    QVERIFY(system.execute(boolean).failure.has_value());
    QCOMPARE(system.state().current.filterEnabled, std::optional{false});
    QCOMPARE(raw->recording->calls, (std::vector<Request>{number, number, boolean, boolean}));
  }
  void fileExclusionRemovalDistinguishesMissingVolumeFromMissingEntry() {
    auto raw = std::make_shared<RecordingUwf>();
    raw->recording->action = [](const Request&, const Context&) { return Response::fail(ErrorKind::NotFound, "The target volume is missing"); };
    const Request remove = EditFileExclusion{volumeId, "\\missing", ExclusionAction::Remove};
    for (const bool solver : {false, true}) {
      app::PrecheckedUwf system(raw, solver ? &compat::inferUwfRequestFailure : nullptr);
      auto facts = state();
      system.updateState(facts);
      raw->recording->calls.clear();
      const auto absentEntry = system.execute(remove);
      QVERIFY(absentEntry.succeeded());
      QCOMPARE(absentEntry.effect, Effect::None);
      facts.next.volumes.emplace();
      system.updateState(facts);
      for (const auto& request : {remove, Request{EditFileExclusion{volumeId, {}, ExclusionAction::Clear}},
                                  Request{SetVolume{volumeId, VolumeProperty::Protected, false}}}) {
        const auto missingVolume = system.execute(request);
        QVERIFY(missingVolume.failure);
        QCOMPARE(missingVolume.failure->kind, ErrorKind::NotFound);
        QCOMPARE(missingVolume.effect, Effect::None);
      }
      QVERIFY(raw->recording->calls.empty());
      facts.next.volumes.reset();
      system.updateState(facts);
      const auto lookup = system.execute(remove);
      QVERIFY(lookup.failure);
      QCOMPARE(lookup.failure->kind, ErrorKind::NotFound);
      QCOMPARE(raw->recording->calls, std::vector<Request>{remove});
    }
  }
  void uncertainWriteRefreshesStateWithoutReplayingOnAnotherBackend() {
    auto failed = std::make_shared<Recording>();
    auto other = std::make_shared<Recording>();
    failed->action = [](const Request& request, const Context&) {
      return isWrite(request) ? Response::fail(ErrorKind::Failed, "Lost write receipt", Effect::Uncertain)
                              : Response::fail(ErrorKind::Unavailable, "Refresh data unavailable");
    };
    const auto accepts = [](const Request&) { return true; };
    auto first = std::make_shared<RecordingBackend>("failed", failed, accepts);
    auto second = std::make_shared<RecordingBackend>("other", other, accepts);
    auto router = std::make_shared<FallbackUwf>(std::vector<std::shared_ptr<Backend>>{first, second});
    app::PrecheckedUwf system(router);
    system.updateState(state());
    const Request request = SetNumber{NumberProperty::WarningThreshold, 600};
    const auto response = system.execute(request);
    QVERIFY(response.failure.has_value());
    QCOMPARE(response.effect, Effect::Uncertain);
    QCOMPARE(std::ranges::count_if(failed->calls, [](const auto& candidate) { return isWrite(candidate); }), std::ptrdiff_t{1});
    QCOMPARE(failed->calls.front(), request);
    QVERIFY(std::ranges::none_of(other->calls, [](const auto& candidate) { return isWrite(candidate); }));
    QVERIFY(failed->calls.size() > 1);
    QCOMPARE(system.state().runtime.warningThreshold, std::optional<std::uint32_t>{512});
  }
  void canceledRefreshPreservesPublishedStateWithoutBlockingWrites() {
    auto raw = std::make_shared<RecordingUwf>();
    std::stop_source stop;
    raw->recording->action = [&](const Request& request, const Context&) {
      if (isWrite(request)) return Response::success(std::monostate{}, Effect::Confirmed);
      return Response::success(std::uint32_t{999});
    };
    app::PrecheckedUwf system(
        raw, &compat::inferUwfRequestFailure,
        [&](const UwfTransport& transport, UwfStateFacts& working, const Context& context) {
          const auto read = transport.execute(GetNumber{NumberProperty::WarningThreshold}, context);
          if (read.failure) return read;
          (void)app::recordUwfState(working, GetNumber{NumberProperty::WarningThreshold}, read);
          stop.request_stop();
          return Response::fail(ErrorKind::Canceled, "Refresh canceled mid-flight");
        });
    system.updateState(state());
    const auto canceled = system.refreshState({stop.get_token(), nullptr});
    QVERIFY(canceled.failure);
    QCOMPARE(canceled.failure->kind, ErrorKind::Canceled);
    QCOMPARE(canceled.effect, Effect::None);
    // Published snapshot stays untouched and healthy so subsequent writes are not blocked.
    QVERIFY(!system.state().refreshFailure);
    QCOMPARE(system.state().runtime.warningThreshold, std::optional<std::uint32_t>{512});
    const auto write = system.execute(SetNumber{NumberProperty::CriticalThreshold, 900});
    QVERIFY2(write.succeeded(), write.failure ? write.failure->message.c_str() : "");
    QCOMPARE(system.state().runtime.criticalThreshold, std::optional<std::uint32_t>{900});
  }
  void interruptedRefreshDiscardsPartialCandidateAndPreservesBaseline() {
    auto raw = std::make_shared<RecordingUwf>();
    app::PrecheckedUwf system(raw);
    const auto baseline = state();
    system.updateState(baseline);
    raw->recording->action = [](const Request& request, const Context&) {
      if (const auto* boolean = std::get_if<GetBoolean>(&request)) {
        if (boolean->property == BooleanProperty::FilterEnabled && boolean->session == Session::Current) return Response::success(false);
        return Response::success(false);
      }
      if (std::holds_alternative<GetNumber>(request)) return Response::success(std::uint32_t{1024});
      if (std::holds_alternative<GetVolumes>(request)) return Response::fail(ErrorKind::Unavailable, "Volume query interrupted");
      return Response::fail(ErrorKind::Unavailable, "Transport interrupted");
    };
    const auto refreshed = system.refreshState();
    QVERIFY(refreshed.failure);
    QCOMPARE(refreshed.failure->kind, ErrorKind::Unavailable);
    const auto published = system.stateSnapshot();
    QVERIFY(published->refreshFailure.has_value());
    // Newly read Current.FilterEnabled (false) and OverlayType (1024) must not leak into the published baseline.
    QCOMPARE(published->current.filterEnabled, baseline.current.filterEnabled);
    QCOMPARE(published->current.overlayType, baseline.current.overlayType);
    QCOMPARE(volumePresence(published->current, volumeId), std::optional{true});
    const auto blocked = system.execute(SetNumber{NumberProperty::CriticalThreshold, 900});
    QVERIFY(blocked.failure);
    QCOMPARE(blocked.effect, Effect::None);
  }
  void overlayUsageSupplementaryReadsPreserveDiagnosticsAndCancelHistory() {
    // 1. Normal return after supplementary reads merges supplementary attempts and warnings.
    {
      auto raw = std::make_shared<RecordingUwf>();
      raw->recording->action = [](const Request& request, const Context&) {
        if (std::holds_alternative<GetOverlayUsage>(request)) {
          auto reply = Response::success(OverlayUsage{0, 0});
          reply.attempts.push_back({"WMI", {Support::Supported, "usage-initial"}, std::nullopt});
          reply.warnings.push_back("usage warning");
          return reply;
        }
        if (const auto* boolean = std::get_if<GetBoolean>(&request);
            boolean && boolean->property == BooleanProperty::FilterEnabled && boolean->session == Session::Current) {
          auto reply = Response::success(false);
          reply.attempts.push_back({"CSP", {Support::Supported, "filter-supplementary"}, std::nullopt});
          reply.warnings.push_back("supplementary warning");
          return reply;
        }
        return Response::fail(ErrorKind::Unsupported, "unexpected supplementary request");
      };
      app::PrecheckedUwf system(raw);
      const auto reply = system.execute(GetOverlayUsage{});
      QVERIFY(reply.succeeded());
      QCOMPARE(reply.attempts.size(), std::size_t{2});
      QCOMPARE(reply.attempts[0].backend, std::string("WMI"));
      QCOMPARE(reply.attempts[0].capability.reason, std::string("usage-initial"));
      QCOMPARE(reply.attempts[1].backend, std::string("CSP"));
      QCOMPARE(reply.attempts[1].capability.reason, std::string("filter-supplementary"));
      QCOMPARE(reply.warnings, (std::vector<std::string>{"usage warning", "supplementary warning"}));
    }

    // 2. Cancellation during a supplementary read retains the initial GetOverlayUsage attempt.
    {
      auto raw = std::make_shared<RecordingUwf>();
      raw->recording->action = [](const Request& request, const Context&) {
        if (std::holds_alternative<GetOverlayUsage>(request)) {
          auto reply = Response::success(OverlayUsage{0, 0});
          reply.attempts.push_back({"WMI", {Support::Supported, "usage-initial"}, std::nullopt});
          return reply;
        }
        auto canceled = Response::fail(ErrorKind::Canceled, "supplementary read canceled");
        canceled.attempts.push_back({"CSP", {Support::Supported, "filter-canceled"}, canceled.failure});
        return canceled;
      };
      app::PrecheckedUwf system(raw);
      const auto reply = system.execute(GetOverlayUsage{});
      QVERIFY(reply.failure.has_value());
      QCOMPARE(reply.failure->kind, ErrorKind::Canceled);
      QCOMPARE(reply.attempts.size(), std::size_t{2});
      QCOMPARE(reply.attempts[0].backend, std::string("WMI"));
      QCOMPARE(reply.attempts[0].capability.reason, std::string("usage-initial"));
      QCOMPARE(reply.attempts[1].backend, std::string("CSP"));
      QCOMPARE(reply.attempts[1].capability.reason, std::string("filter-canceled"));
    }
  }
  void disableHormWithoutControlDeviceRejectsUnavailableWithoutDispatch() {
    auto raw = std::make_shared<RecordingUwf>();
    app::PrecheckedUwf system(raw);
    auto facts = state();
    facts.runtime.horm.reset();
    facts.runtime.controlDevicePresent = false;
    system.updateState(std::move(facts));
    const auto reply = system.execute(SetBoolean{BooleanProperty::HormEnabled, false});
    QVERIFY(reply.failure.has_value());
    QCOMPARE(reply.failure->kind, ErrorKind::Unavailable);
    QCOMPARE(reply.effect, Effect::None);
    QVERIFY(raw->recording->calls.empty());
  }
  void thresholdWriteWarnsEvenWhenOtherThresholdIsZero() {
    auto raw = std::make_shared<RecordingUwf>();
    app::PrecheckedUwf system(raw);
    auto facts = state();
    facts.runtime.warningThreshold = 0u;
    facts.runtime.criticalThreshold = 0u;
    system.updateState(facts);
    const auto warnReply = system.execute(SetNumber{NumberProperty::WarningThreshold, 100});
    QVERIFY(warnReply.succeeded());
    QCOMPARE(warnReply.warnings, (std::vector<std::string>{"The warning threshold exceeds the critical threshold"}));

    facts.runtime.warningThreshold = 100u;
    facts.runtime.criticalThreshold = 200u;
    system.updateState(facts);
    const auto critReply = system.execute(SetNumber{NumberProperty::CriticalThreshold, 0});
    QVERIFY(critReply.succeeded());
    QCOMPARE(critReply.warnings, (std::vector<std::string>{"The warning threshold exceeds the critical threshold"}));
  }
  void commitFileDeletionRequiresMatchingPhysicalDriveWhenConfiguredLetterIsPresent() {
    struct Case {
      const char* name;
      std::optional<std::string> configured;
      std::optional<std::vector<std::string>> physical;
      std::optional<ErrorKind> expected;
    };
    const std::vector<Case> cases{
        {"configured-unknown-physical-c", std::nullopt, std::vector<std::string>{"C:"}, ErrorKind::Unavailable},
        {"configured-unknown-physical-unmounted", std::nullopt, std::vector<std::string>{}, ErrorKind::Unavailable},
        {"configured-unknown-physical-unknown", std::nullopt, std::nullopt, ErrorKind::Unavailable},
        {"configured-c-physical-unknown", "C:", std::nullopt, ErrorKind::Unavailable},
        {"configured-c-physical-unmounted", "C:", std::vector<std::string>{}, ErrorKind::Unsupported},
        {"configured-c-physical-mismatch", "C:", std::vector<std::string>{"D:"}, ErrorKind::Conflict},
        {"configured-empty-physical-unmounted", "", std::vector<std::string>{}, std::nullopt},
        {"configured-empty-physical-unknown", "", std::nullopt, std::nullopt},
        {"configured-empty-physical-malformed", "", std::vector<std::string>{"C:\\Bad"}, ErrorKind::Protocol},
    };
    for (const auto& item : cases) {
      auto raw = std::make_shared<RecordingUwf>();
      app::PrecheckedUwf system(raw, &compat::inferUwfRequestFailure);
      auto facts = state();
      facts.current.volumes.findMutable(volumeId)->driveLetter = item.configured;
      facts.targets[volumeId].physicalDriveLetters = item.physical;
      system.updateState(std::move(facts));
      const Request request = CommitFileDeletion{volumeId, "\\Data\\gone.bin"};
      const auto response = system.execute(request);
      QCOMPARE(response.failure.has_value(), item.expected.has_value());
      if (item.expected) {
        QVERIFY2(response.failure->kind == *item.expected, item.name);
        QCOMPARE(response.effect, Effect::None);
        QVERIFY(raw->recording->calls.empty());
      } else {
        QVERIFY2(response.succeeded(), item.name);
        QCOMPARE(response.effect, Effect::Confirmed);
        QCOMPARE(raw->recording->calls, std::vector<Request>{request});
      }
    }
  }
  void partialVolumeEnumerationDoesNotInferAbsenceUntilConfirmed() {
    auto facts = state();
    const auto retainedId = "aaaaaaaa-2222-3333-4444-555555555555";
    const auto reply = Response::success(VolumeInventory{{{retainedId, "D:", true, false, {}}}, false});
    QCOMPARE(app::recordUwfState(facts, GetVolumes{Session::Current}, reply), app::UwfStateUpdate::Complete);
    QVERIFY(!facts.current.volumes.complete());
    QCOMPARE(volumePresence(facts.current, retainedId), std::optional{true});
    QCOMPARE(volumeProtection(facts.current, retainedId), std::optional{true});
    // Omitted volume stays unknown (not false) until confirmed absent via GetVolume / GetVolumeProperty.
    QCOMPARE(volumePresence(facts.current, volumeId), std::nullopt);
    QCOMPARE(volumeProtection(facts.current, volumeId), std::nullopt);

    // Partial Next inventory refuses to certify complete UnprotectAll scope.
    QCOMPARE(app::recordUwfState(facts, GetVolumes{Session::Next}, reply), app::UwfStateUpdate::Complete);
    QVERIFY(!facts.next.volumes.complete());
    auto raw = std::make_shared<RecordingUwf>();
    app::PrecheckedUwf system(raw);
    system.updateState(facts);
    const auto unprotect = system.execute(UnprotectAll{});
    QVERIFY(unprotect.failure.has_value());
    QCOMPARE(unprotect.failure->kind, ErrorKind::Unavailable);
    QVERIFY(raw->recording->calls.empty());

    // Single-property NotFound (GetVolumeProperty) must NOT mark the whole volume absent:
    // an existing volume with a missing property leaf must keep presence unknown.
    const auto absentReply = Response::fail(ErrorKind::NotFound, "volume absent", Effect::None);
    QCOMPARE(app::recordUwfState(facts, GetVolumeProperty{volumeId, VolumeProperty::Protected, Session::Current}, absentReply), app::UwfStateUpdate::Complete);
    QVERIFY(!facts.current.volumes.absent().contains(volumeId));
    QCOMPARE(volumePresence(facts.current, volumeId), std::nullopt);
    QCOMPARE(volumeProtection(facts.current, volumeId), std::nullopt);
    {
      auto propRaw = std::make_shared<RecordingUwf>();
      propRaw->recording->action = [&](const Request&, const Context&) { return absentReply; };
      app::PrecheckedUwf propSystem(propRaw);
      propSystem.updateState(facts);
      const auto propResponse = propSystem.execute(GetVolumeProperty{volumeId, VolumeProperty::Protected, Session::Current});
      QVERIFY(propResponse.failure.has_value());
      QCOMPARE(propResponse.failure->kind, ErrorKind::NotFound);
      QVERIFY(!propSystem.state().current.volumes.absent().contains(volumeId));
      QCOMPARE(volumePresence(propSystem.state().current, volumeId), std::nullopt);
    }

    // Exact GetVolume NotFound (Effect::None) confirms absence in volumes.absent().
    QCOMPARE(app::recordUwfState(facts, GetVolume{volumeId, Session::Current}, absentReply), app::UwfStateUpdate::Complete);
    QVERIFY(facts.current.volumes.absent().contains(volumeId));
    QCOMPARE(volumePresence(facts.current, volumeId), std::optional{false});
    QCOMPARE(volumeProtection(facts.current, volumeId), std::optional{false});

    // GetVolumeProperty on an absent volume does not fabricate a torn VolumeStateFacts.
    QCOMPARE(app::recordUwfState(facts, GetVolumeProperty{volumeId, VolumeProperty::Protected, Session::Current}, Response::success(true)),
             app::UwfStateUpdate::Complete);
    QVERIFY(facts.current.volumes.find(volumeId) == nullptr);

    // SetVolume and EditFileExclusion{Clear} on an omitted volume in a partial Next inventory
    // record membership so it is not treated as absent, and MUST return RefreshRequired so
    // PrecheckedUwf populates all missing volume metadata via refresh.
    {
      auto partialSet = facts;
      QVERIFY(partialSet.next.volumes.find(volumeId) == nullptr);
      QCOMPARE(app::recordUwfState(partialSet, SetVolume{volumeId, VolumeProperty::Protected, true}, Response::success(std::monostate{}, Effect::Confirmed)),
               app::UwfStateUpdate::RefreshRequired);
      QCOMPARE(volumePresence(partialSet.next, volumeId), std::optional{true});
      QVERIFY(!partialSet.next.volumes.find(volumeId)->bindByDriveLetter.has_value());

      auto partialClear = facts;
      QVERIFY(partialClear.next.volumes.find(volumeId) == nullptr);
      QCOMPARE(app::recordUwfState(partialClear, EditFileExclusion{volumeId, "", ExclusionAction::Clear}, Response::success(std::monostate{}, Effect::Confirmed)),
               app::UwfStateUpdate::RefreshRequired);
      QCOMPARE(volumePresence(partialClear.next, volumeId), std::optional{true});
      QVERIFY(!partialClear.next.volumes.find(volumeId)->protectedVolume.has_value());
    }

    // Exact GetVolume success removes the volume from absent() and populates its full record.
    QCOMPARE(app::recordUwfState(facts, GetVolume{volumeId, Session::Current}, Response::success(Volume{volumeId, "C:", true, false, {}})),
             app::UwfStateUpdate::Complete);
    QVERIFY(!facts.current.volumes.absent().contains(volumeId));
    QCOMPARE(volumePresence(facts.current, volumeId), std::optional{true});
    QCOMPARE(volumeProtection(facts.current, volumeId), std::optional{true});
    QCOMPARE(facts.current.volumes.find(volumeId)->driveLetter, std::optional<std::string>{"C:"});

    // UwfStateRefresh must fail (not downgrade to a warning) if a partial-inventory
    // GetVolume probe returns a read-only violation with effect != Effect::None.
    auto violating = std::make_shared<RecordingUwf>();
    violating->recording->action = [&](const Request& request, const Context&) -> Response {
      if (std::holds_alternative<GetBoolean>(request)) return Response::success(true);
      if (const auto* n = std::get_if<GetNumber>(&request)) {
        if (n->property == NumberProperty::OverlayFlags || n->property == NumberProperty::ResetPersistentState)
          return Response::fail(ErrorKind::Unsupported, "unsupported", Effect::None);
        return Response::success(std::uint32_t{0});
      }
      if (std::holds_alternative<GetVolumes>(request)) return Response::success(VolumeInventory{{}, false});
      if (std::holds_alternative<GetVolume>(request))
        return Response::fail(ErrorKind::Unavailable, "violated read-only contract", Effect::Uncertain);
      if (std::holds_alternative<GetRegistryExclusions>(request)) return Response::success(std::vector<std::string>{});
      return Response::fail(ErrorKind::Unsupported, "unsupported", Effect::None);
    };
    UwfStateEnvironment env;
    env.isAdministrator = [] { return true; };
    env.systemVolumeId = [] { return std::string(volumeId); };
    app::PrecheckedUwf refreshSystem(violating, nullptr,
                                     [env = std::move(env)](const UwfTransport& transport, UwfStateFacts& working, const Context& context) {
                                       return app::readUwfState(transport, working, context, [&](const app::ReadUwfEnvironment& use) { use(env); });
                                     });
    const auto refreshResult = refreshSystem.refreshState();
    QVERIFY(refreshResult.failure.has_value());
    QCOMPARE(refreshResult.failure->effect, Effect::Uncertain);
  }
  void externalVolumeRegistrationConflictRefreshesNextVolumeSoRetrySucceeds() {
    auto raw = std::make_shared<RecordingUwf>();
    bool externallyRegistered = true;
    bool protectedOnHost = false;
    bool failExclusionsProbe = false;
    raw->recording->action = [&](const Request& request, const Context&) -> Response {
      if (std::holds_alternative<AddVolume>(request)) {
        if (externallyRegistered) return Response::fail(ErrorKind::Conflict, "Volume is already registered for Next", Effect::None);
        externallyRegistered = true;
        return Response::success(std::monostate{}, Effect::Confirmed);
      }
      if (const auto* query = std::get_if<GetVolume>(&request); query && query->session == Session::Next) {
        if (!externallyRegistered) return Response::fail(ErrorKind::NotFound, "Not registered", Effect::None);
        return Response::success(Volume{normalizeVolumeId(query->volume), "D:", protectedOnHost, false, {}});
      }
      if (const auto* exclusions = std::get_if<GetFileExclusions>(&request); exclusions && exclusions->session == Session::Next) {
        if (failExclusionsProbe) return Response::fail(ErrorKind::Unavailable, "Exclusions query failed", Effect::None);
        return Response::success(std::vector<std::string>{"\\External"});
      }
      if (const auto* swap = std::get_if<GetSwapfileSize>(&request); swap && swap->session == Session::Next) return Response::success(std::uint32_t{0});
      if (const auto* setter = std::get_if<SetVolume>(&request); setter && setter->property == VolumeProperty::Protected) {
        if (!externallyRegistered) return Response::fail(ErrorKind::NotFound, "Not registered", Effect::None);
        protectedOnHost = setter->value;
        return Response::success(std::monostate{}, Effect::Confirmed);
      }
      return Response::fail(ErrorKind::Unsupported, "Unexpected request", Effect::None);
    };

    app::PrecheckedUwf system(raw);
    auto facts = state();
    facts.current.filterEnabled = false;
    facts.next.volumes.emplace();  // Complete Next inventory initially missing volumeId
    facts.targets[volumeId].volumeEligibility = VolumeAdmission{true, true};
    system.updateState(facts);

    const Request protect = SetVolume{volumeId, VolumeProperty::Protected, true, "D:", true};
    // If GetFileExclusions fails during conflict recovery, working must not publish a half-populated volume.
    failExclusionsProbe = true;
    const auto incomplete = system.execute(protect);
    QVERIFY(incomplete.failure.has_value());
    QCOMPARE(incomplete.failure->kind, ErrorKind::Conflict);
    QCOMPARE(volumePresence(system.stateSnapshot()->next, volumeId), std::optional{false});

    failExclusionsProbe = false;
    const auto first = system.execute(protect);
    QVERIFY(first.failure.has_value());
    QCOMPARE(first.failure->kind, ErrorKind::Conflict);
    QCOMPARE(first.effect, Effect::None);
    // PrecheckedUwf must have probed GetVolume + GetFileExclusions(Next) and published the complete external registration.
    const auto* recovered = findVolumeFacts(system.stateSnapshot()->next, volumeId);
    QVERIFY(recovered != nullptr);
    QCOMPARE(recovered->protectedVolume, std::optional{false});
    QCOMPARE(recovered->fileExclusions, (std::optional<std::vector<std::string>>{{"\\External"}}));
    QCOMPARE(recovered->swapfileMarker, std::optional<std::uint32_t>{0u});

    raw->recording->calls.clear();
    const auto retry = system.execute(protect);
    QVERIFY2(retry.succeeded(), retry.failure ? retry.failure->message.c_str() : "");
    QCOMPARE(retry.effect, Effect::Confirmed);
    QVERIFY(protectedOnHost);
    QCOMPARE(raw->recording->calls, (std::vector<Request>{SetVolume{volumeId, VolumeProperty::Protected, true}}));
    const auto* afterRetry = findVolumeFacts(system.stateSnapshot()->next, volumeId);
    QVERIFY(afterRetry != nullptr);
    QCOMPARE(afterRetry->protectedVolume, std::optional{true});
    QCOMPARE(afterRetry->fileExclusions, (std::optional<std::vector<std::string>>{{"\\External"}}));
  }
};
}  // namespace

QTEST_APPLESS_MAIN(UwfStateExecutionTests)
#include "UwfStateExecutionTests.moc"
