// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#include <QTest>
#include <algorithm>
#include <functional>

#include "application/uwf/UwfRequestPrecheck.h"
#include "application/uwf/adapters/UwfOverlayMaintenance.h"
#include "domain/uwf/solvers/UwfFailureSolver.h"

namespace {
using namespace uwf;
using namespace uwf::compat;
constexpr char a[] = "11111111-1111-1111-1111-111111111111";
constexpr char b[] = "22222222-2222-2222-2222-222222222222";
constexpr char partition[] = "33333333-3333-3333-3333-333333333333";

UwfStateFacts initialFacts() {
  UwfStateFacts state;
  state.administrator = true;
  state.runtime.horm = false;
  state.current.filterEnabled = false;
  state.runtime.protectScope = std::vector<std::string>{a, b, partition};
  auto& nextVolumes = state.next.volumes.emplace();
  for (const auto* volume : {a, b}) {
    auto& record = nextVolumes[volume];
    record.protectedVolume = false;
    record.bindByDriveLetter = true;
  }
  state.targets[partition].volumeEligibility = VolumeAdmission{true, true};
  return state;
}

// This port accepts only primitive writes. A synthesized read or a batch sent
// to it is a test failure, even if the caller subsequently masks the error.
class RecordingUwf final : public UwfTransport {
 public:
  mutable std::vector<Request> calls;
  std::function<Response(const Request&, const Context&)> onWrite;
  Capability probeImpl(const Request&) const override { return {Support::Supported, {}}; }
  Response dispatch(const Request& request, const Context& context) const override {
    calls.push_back(request);
    if (!std::holds_alternative<AddVolume>(request) && !std::holds_alternative<SetVolume>(request))
      return Response::fail(ErrorKind::Protocol, "Unexpected downstream request");
    return onWrite ? onWrite(request, context) : Response::success(std::monostate{}, Effect::Confirmed);
  }
};

struct Fixture {
  std::shared_ptr<RecordingUwf> downstream = std::make_shared<RecordingUwf>();
  std::shared_ptr<app::PrecheckedUwf> system;
  explicit Fixture(bool solver = true)
      : system(std::make_shared<app::PrecheckedUwf>(downstream, solver ? &compat::inferUwfRequestFailure : nullptr,
                                                    [](const UwfTransport&, UwfStateFacts&, const Context&) { return Response::success(); })) {
    system->updateState(initialFacts());
  }
};

class AllVolumeProtectionTests final : public QObject {
  Q_OBJECT
 private slots:
  void queriesProjectOnlyTheirOwnPublishedScope_data() {
    QTest::addColumn<UwfStateFacts>("facts");
    QTest::addColumn<std::optional<bool>>("allProtected");
    QTest::addColumn<std::optional<bool>>("allUnprotected");
    auto baseline = initialFacts();
    baseline.runtime.protectScope = std::vector<std::string>{a, b};
    baseline.next.volumes.forEachPresent([](const std::string&, VolumeStateFacts& volume) { volume.protectedVolume = true; });
    const auto row = [&](const char* name, std::optional<bool> protectedValue, std::optional<bool> unprotectedValue, auto configure) {
      auto facts = baseline;
      configure(facts);
      QTest::newRow(name) << facts << protectedValue << unprotectedValue;
    };
    row("all-protected", true, false, [](auto&) {});
    row("mixed", false, false, [](auto& f) { f.next.volumes.upsert(b).protectedVolume = false; });
    row("all-unprotected", false, true, [](auto& f) {
      f.next.volumes.forEachPresent([](const std::string&, VolumeStateFacts& volume) { volume.protectedVolume = false; });
    });
    row("unknown-member", {}, {}, [](auto& f) { f.next.volumes.upsert(b).protectedVolume = std::nullopt; });
    row("no-next-inventory", {}, {}, [](auto& f) { f.next.volumes.reset(); });
    row("empty-physical-scope", {}, false, [](auto& f) { f.runtime.protectScope = std::vector<std::string>{}; });
    row("empty-next-inventory", false, true, [](auto& f) { f.next.volumes.emplace(); });
    row("physical-scope-unavailable", {}, false, [](auto& f) { f.runtime.protectScope = std::monostate{}; });
  }
  void queriesProjectOnlyTheirOwnPublishedScope() {
    QFETCH(UwfStateFacts, facts);
    QFETCH(std::optional<bool>, allProtected);
    QFETCH(std::optional<bool>, allUnprotected);
    Fixture f;
    f.system->updateState(facts);
    const auto protect = f.system->execute(GetAllProtected{});
    const auto unprotect = f.system->execute(GetAllUnprotected{});
    const auto* physical = std::get_if<AllVolumeProtectionObservation>(&protect.value);
    const auto* registered = std::get_if<AllVolumeProtectionObservation>(&unprotect.value);
    QVERIFY(physical && registered);
    QCOMPARE(physical->value, allProtected);
    QCOMPARE(registered->value, allUnprotected);
    QCOMPARE(physical->failure, protect.failure);
    QCOMPARE(registered->failure, unprotect.failure);
    const auto snapshot = app::uwfOverlayMaintenance(f.system)->snapshot();
    QVERIFY(snapshot);
    QCOMPARE(snapshot->bulkProtection.protectAll.satisfied, physical->value);
    QCOMPARE(snapshot->bulkProtection.unprotectAll.satisfied, registered->value);
    QCOMPARE(snapshot->bulkProtection.protectAll.targetVolumes.has_value(), physical->hasConfirmedScope());
    QCOMPARE(snapshot->bulkProtection.unprotectAll.targetVolumes.has_value(), registered->hasConfirmedScope());
    QVERIFY(f.downstream->calls.empty());
  }

  void protectRegistersNewPhysicalVolumesAndPreservesExistingBindings() {
    Fixture f;
    const auto result = f.system->execute(ProtectAll{});
    QVERIFY(result.succeeded());
    QCOMPARE(result.effect, Effect::Confirmed);
    const auto& receipt = std::get<AllVolumeProtectionResult>(result.value);
    QCOMPARE(receipt.items.size(), std::size_t{3});
    QCOMPARE(f.system->state().next.volumes.find(a)->bindByDriveLetter, std::optional<bool>{true});
    QCOMPARE(f.system->state().next.volumes.find(partition)->bindByDriveLetter, std::optional<bool>{false});
    QVERIFY(std::ranges::any_of(f.downstream->calls, [](const Request& req) {
      const auto* registration = std::get_if<AddVolume>(&req);
      return registration && registration->volume == partition && registration->driveLetter.empty();
    }));
    QVERIFY(std::ranges::all_of(f.downstream->calls, [](const Request& req) {
      const auto* write = std::get_if<SetVolume>(&req);
      return write ? (write->property == VolumeProperty::Protected && write->value) : std::holds_alternative<AddVolume>(req);
    }));
    const auto size = f.downstream->calls.size();
    const auto again = f.system->execute(ProtectAll{});
    QVERIFY(again.succeeded());
    QCOMPARE(again.effect, Effect::None);
    QCOMPARE(f.downstream->calls.size(), size);
  }

  void registrationRefreshUsesCurrentProtectionForTheOriginalTargets_data() {
    QTest::addColumn<bool>("nested");
    QTest::newRow("direct") << false;
    QTest::newRow("synchronized") << true;
  }
  void registrationRefreshUsesCurrentProtectionForTheOriginalTargets() {
    QFETCH(bool, nested);
    const auto downstream = std::make_shared<RecordingUwf>();
    std::vector<std::optional<bool>> partitionMembership;
    downstream->onWrite = [&](const Request&, const Context& context) {
      partitionMembership.push_back(context.facts ? volumePresence(context.facts->next, partition) : std::nullopt);
      return Response::success(std::monostate{}, Effect::Confirmed);
    };
    auto initial = initialFacts();
    initial.runtime.protectScope = std::vector<std::string>{partition, b};
    initial.next.volumes.upsert(b).protectedVolume = true;
    int refreshes = 0;
    app::PrecheckedUwf system(downstream, &compat::inferUwfRequestFailure, [&](const UwfTransport&, UwfStateFacts& facts, const Context&) {
      ++refreshes;
      facts.next.volumes.upsert(b).protectedVolume = false;
      facts.runtime.protectScope = std::vector<std::string>{partition, a};
      return Response::success();
    });

    system.updateState(std::move(initial));
    const auto protect = [&] { return call(system, ProtectAll{}); };
    const auto result = nested ? synchronizedUwf(system, protect) : protect();
    // Registration and protection share one setter's input (AddVolume already defaults
    // BindByDriveLetter to false). The setter for b sees the completed registration.
    QCOMPARE(partitionMembership, (std::vector<std::optional<bool>>{false, false, true}));
    QCOMPARE(refreshes, 1);
    QCOMPARE(result.items.size(), std::size_t{2});
    QCOMPARE(result.items[0].volume, std::string(partition));
    QCOMPARE(result.items[1].volume, std::string(b));
    QCOMPARE(result.items[1].before, std::optional<bool>{false});
    QCOMPARE(result.items[1].confirmedProtection, std::optional<bool>{true});
    QCOMPARE(result.items[1].effect, Effect::Confirmed);
    QCOMPARE(system.state().next.volumes.find(b)->protectedVolume, std::optional<bool>{true});
    QCOMPARE(system.state().next.volumes.find(a)->protectedVolume, std::optional<bool>{false});
  }

  void invalidatedScopeLeavesNoStaleTargetsAndUnprotectIncludesOfflineVolumes() {
    Fixture f;
    auto facts = f.system->state();
    facts.next.volumes.upsert(a).protectedVolume = facts.next.volumes.upsert(b).protectedVolume = true;
    facts.runtime.protectScope = std::vector<std::string>{a};
    f.system->updateState(facts);
    const auto single = call(*f.system, GetAllProtected{});
    QVERIFY(single.confirmedVolumes());
    QCOMPARE(single.confirmedVolumes()->size(), std::size_t{1});
    facts.runtime.protectScope = std::monostate{};
    f.system->updateState(facts);
    const auto query = f.system->execute(GetAllProtected{});
    QVERIFY(query.failure);
    QCOMPARE(query.failure->kind, ErrorKind::Unavailable);
    const auto* unavailable = std::get_if<AllVolumeProtectionObservation>(&query.value);
    QVERIFY(unavailable && !unavailable->hasConfirmedScope() && !unavailable->value);
    QVERIFY(!unavailable->confirmedVolumes());
    const auto registered = call(*f.system, GetAllUnprotected{});
    QVERIFY(registered.hasConfirmedScope() && !registered.failure);
    QCOMPARE(registered.value, std::optional<bool>{false});
    QVERIFY(registered.confirmedVolumes());
    QCOMPARE(registered.confirmedVolumes()->size(), std::size_t{2});
    QVERIFY(f.system->execute(ProtectAll{}).failure);
    const auto offline = call(*f.system, UnprotectAll{});
    QCOMPARE(offline.items.size(), std::size_t{2});
    QCOMPARE(offline.items[1].volume, std::string(b));
    QCOMPARE(offline.items[1].confirmedProtection, std::optional<bool>{false});
    QCOMPARE(f.downstream->calls.size(), std::size_t{2});
  }

  void emptyAndUnknownScopesHaveDifferentMutationContracts() {
    Fixture f;
    auto facts = f.system->state();
    facts.runtime.protectScope = std::vector<std::string>{};
    facts.next.volumes.emplace();
    f.system->updateState(facts);
    QVERIFY(f.system->execute(ProtectAll{}).failure);
    const auto noop = f.system->execute(UnprotectAll{});
    QVERIFY(noop.succeeded());
    QCOMPARE(noop.effect, Effect::None);
    QVERIFY(std::get<AllVolumeProtectionResult>(noop.value).items.empty());
    facts.next.volumes.reset();
    f.system->updateState(facts);
    QVERIFY(f.system->execute(UnprotectAll{}).failure);
    QVERIFY(f.downstream->calls.empty());
  }

  void unreadableAndMatchingVolumesRetainIndividualReceipts_data() {
    QTest::addColumn<bool>("protect");
    QTest::newRow("protect") << true;
    QTest::newRow("unprotect") << false;
  }
  void unreadableAndMatchingVolumesRetainIndividualReceipts() {
    QFETCH(bool, protect);
    Fixture f;
    auto facts = f.system->state();
    facts.next.volumes.upsert(a).protectedVolume = std::nullopt;
    facts.next.volumes.upsert(b).protectedVolume = !protect;
    facts.next.volumes.upsert(partition).protectedVolume = protect;
    f.system->updateState(facts);
    const auto response = protect ? f.system->execute(ProtectAll{}) : f.system->execute(UnprotectAll{});
    QVERIFY(response.failure);
    const auto* batch = std::get_if<AllVolumeProtectionResult>(&response.value);
    QVERIFY(batch);
    QCOMPARE(response.effect, Effect::Confirmed);
    QCOMPARE(batch->items.size(), std::size_t{3});
    QVERIFY(batch->items[0].failure);
    QCOMPARE(batch->items[0].effect, Effect::None);
    QCOMPARE(batch->items[1].confirmedProtection, std::optional<bool>{protect});
    QCOMPARE(batch->items[1].effect, Effect::Confirmed);
    QCOMPARE(batch->items[2].confirmedProtection, std::optional<bool>{protect});
    QCOMPARE(batch->items[2].effect, Effect::None);
    QCOMPARE(f.downstream->calls.size(), std::size_t{1});
    QCOMPARE(std::get<SetVolume>(f.downstream->calls.front()).volume, std::string(b));
  }

  void failedWritesKeepOriginalDiagnosticsAndDoNotBecomeSuccessAfterMatchingRead() {
    Fixture f;
    auto facts = f.system->state();
    facts.runtime.protectScope = std::vector<std::string>{a, b};
    f.system->updateState(facts);
    f.downstream->onWrite = [](const Request& request, const Context&) {
      if (std::get<SetVolume>(request).volume == a)
        return Response::fail(ErrorKind::AccessDenied, "Uncertain write", Effect::Uncertain, {{"Recorded", "SetProtected", 5, "Native failure"}});
      return Response::success(std::monostate{}, Effect::Confirmed);
    };
    const auto result = app::uwfOverlayMaintenance(f.system)->setAllVolumesProtected(true);
    QVERIFY(!result.succeeded());
    QCOMPARE(result.effect, app::WriteEffect::Uncertain);
    QCOMPARE(result.allVolumeItems.size(), std::size_t{2});
    QVERIFY(result.allVolumeItems[0].failure);
    QCOMPARE(result.allVolumeItems[0].failure->diagnostic.code, std::int64_t{5});
    QCOMPARE(result.allVolumeItems[1].confirmedProtection, std::optional<bool>{true});
    facts.next.volumes.upsert(a).protectedVolume = facts.next.volumes.upsert(b).protectedVolume = true;
    f.system->updateState(facts);
    QCOMPARE(call(*f.system, GetAllProtected{}).value, std::optional<bool>{true});
    QVERIFY(!result.succeeded());
    QCOMPARE(f.downstream->calls.size(), std::size_t{2});
  }

  void sessionRestrictionsApplyToBothDirectionsWithAndWithoutPrecheck_data() {
    QTest::addColumn<UwfStateFacts>("mode");
    QTest::addColumn<std::optional<ErrorKind>>("failure");
    auto baseline = initialFacts();
    baseline.systemVolumeId = a;
    baseline.current.filterEnabled = true;
    baseline.current.volumes.emplace()[a].protectedVolume = true;
    baseline.current.overlayFlags = ObservedBitFacts::known(flags::readOnlyMedia);
    baseline.runtime.romDisposition = BitFacts::known(0);
    baseline.runtime.fullCommit = false;
    baseline.runtime.protectScope = std::vector<std::string>{a, b};
    const auto row = [&](const char* name, std::optional<ErrorKind> failure, auto configure) {
      auto mode = baseline;
      configure(mode);
      QTest::newRow(name) << mode << failure;
    };
    row("not-administrator", ErrorKind::AccessDenied, [](auto& f) { f.administrator = false; });
    row("horm-active", ErrorKind::AccessDenied, [](auto& f) { f.runtime.horm = true; });
    row("volatile-rom", ErrorKind::AccessDenied, [](auto&) {});
    row("unprotected-system-volume", {}, [](auto& f) { f.current.volumes.upsert(a).protectedVolume = false; });
    row("filter-off", {}, [](auto& f) { f.current.filterEnabled = false; });
    row("rom-disposition", {}, [](auto& f) { f.runtime.romDisposition = BitFacts::known(disposition::filterChange | disposition::horm); });
    row("full-commit", {}, [](auto& f) {
      f.runtime.romDisposition = BitFacts::known(disposition::fullCommit);
      f.runtime.fullCommit = true;
    });
    row("unknown-system-volume-protection", ErrorKind::Unavailable, [](auto& f) { f.current.volumes.upsert(a).protectedVolume = std::nullopt; });
    row("unknown-system-volume-protection-without-rom", {}, [](auto& f) {
      f.current.overlayFlags = ObservedBitFacts::known(0);
      f.current.volumes.upsert(a).protectedVolume = std::nullopt;
    });
    row("unknown-administrator", ErrorKind::Unavailable, [](auto& f) {
      f.administrator = std::nullopt;
      f.current.filterEnabled = false;
    });
    row("unknown-horm", ErrorKind::Unavailable, [](auto& f) {
      f.runtime.horm = std::nullopt;
      f.current.filterEnabled = false;
    });
  }
  void sessionRestrictionsApplyToBothDirectionsWithAndWithoutPrecheck() {
    QFETCH(UwfStateFacts, mode);
    QFETCH(std::optional<ErrorKind>, failure);
    for (bool precheck : {false, true}) {
      for (bool protect : {false, true}) {
        Fixture f(precheck);
        mode.next.volumes.forEachPresent([protect](const std::string&, VolumeStateFacts& volume) { volume.protectedVolume = protect; });
        f.system->updateState(mode);
        const auto response = protect ? f.system->execute(ProtectAll{}) : f.system->execute(UnprotectAll{});
        if (failure) {
          QVERIFY(response.failure);
          QCOMPARE(response.failure->kind, *failure);
          QVERIFY(std::holds_alternative<std::monostate>(response.value));
        } else {
          QVERIFY2(!response.failure, response.failure ? response.failure->message.c_str() : "");
          QVERIFY(std::holds_alternative<AllVolumeProtectionResult>(response.value));
        }
        QCOMPARE(response.effect, Effect::None);
        QVERIFY(f.downstream->calls.empty());
      }
    }
  }

  void failedRefreshBlocksEvenSatisfiedBatchesUntilRecovery() {
    auto downstream = std::make_shared<RecordingUwf>();
    bool failRefresh = true;
    app::PrecheckedUwf system(downstream, &compat::inferUwfRequestFailure, [&](const UwfTransport&, UwfStateFacts&, const Context&) {
      if (failRefresh) return Response::fail(ErrorKind::Unavailable, "Global refresh failed", Effect::None, {{"Test", "Refresh", 17, "Inventory unavailable"}});
      return Response::success();
    });
    system.updateState(initialFacts());
    QVERIFY(system.refreshState().failure);
    for (bool protect : {false, true}) {
      auto facts = system.state();
      facts.runtime.protectScope = std::vector<std::string>{a, b};
      facts.next.volumes.forEachPresent([protect](const std::string&, VolumeStateFacts& volume) { volume.protectedVolume = protect; });
      system.updateState(facts);
      const auto response = protect ? system.execute(ProtectAll{}) : system.execute(UnprotectAll{});
      QVERIFY(response.failure);
      QCOMPARE(response.failure->kind, ErrorKind::Unavailable);
      QCOMPARE(response.failure->diagnostics.size(), std::size_t{1});
      QCOMPARE(response.failure->diagnostics.front().code, std::int64_t{17});
      QCOMPARE(response.effect, Effect::None);
    }
    failRefresh = false;
    QVERIFY(system.refreshState().succeeded());
    QCOMPARE(call(system, ProtectAll{}).items.size(), std::size_t{2});
    QVERIFY(downstream->calls.empty());
  }

  void admissionChangedAfterFirstReceiptStopsSubsequentTargets_data() {
    QTest::addColumn<bool>("lostAdministrator");
    QTest::newRow("horm-enabled") << false;
    QTest::newRow("administrator-lost") << true;
  }
  void admissionChangedAfterFirstReceiptStopsSubsequentTargets() {
    QFETCH(bool, lostAdministrator);
    Fixture f;
    f.downstream->onWrite = [&](const Request&, const Context&) {
      auto facts = f.system->state();
      if (lostAdministrator)
        facts.administrator = false;
      else
        facts.runtime.horm = true;
      f.system->updateState(std::move(facts));
      return Response::success(std::monostate{}, Effect::Confirmed);
    };
    const auto response = f.system->execute(ProtectAll{});
    QVERIFY(response.failure);
    QCOMPARE(response.failure->kind, ErrorKind::AccessDenied);
    QCOMPARE(response.effect, Effect::Confirmed);
    const auto* batch = std::get_if<AllVolumeProtectionResult>(&response.value);
    QVERIFY(batch);
    QCOMPARE(batch->items.size(), std::size_t{1});
    QCOMPARE(batch->items.front().confirmedProtection, std::optional<bool>{true});
    QCOMPARE(f.downstream->calls.size(), std::size_t{1});
  }

  void cancellationAfterFirstReceiptStopsSubsequentTargets() {
    Fixture f;
    std::stop_source stop;
    f.downstream->onWrite = [&](const Request&, const Context&) {
      stop.request_stop();
      return Response::success(std::monostate{}, Effect::Confirmed);
    };
    const auto response = f.system->execute(ProtectAll{}, {stop.get_token()});
    QVERIFY(response.failure);
    QCOMPARE(response.failure->kind, ErrorKind::Canceled);
    QCOMPARE(response.effect, Effect::Confirmed);
    const auto* batch = std::get_if<AllVolumeProtectionResult>(&response.value);
    QVERIFY(batch);
    QCOMPARE(batch->items.size(), std::size_t{1});
    QCOMPARE(batch->items.front().confirmedProtection, std::optional<bool>{true});
    QCOMPARE(f.downstream->calls.size(), std::size_t{1});
  }
};
}  // namespace
QTEST_APPLESS_MAIN(AllVolumeProtectionTests)
#include "AllVolumeProtectionTests.moc"
