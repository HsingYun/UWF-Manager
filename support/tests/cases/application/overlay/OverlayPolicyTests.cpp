// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#include <QScopeGuard>
#include <QStringList>
#include <QTest>
#include <algorithm>
#include <chrono>
#include <functional>
#include <future>
#include <map>
#include <memory>
#include <optional>
#include <utility>
#include <vector>

#include "application/configuration/execution/ConfigurationExecutor.h"
#include "application/overlay/policy/OverlayPolicyConstraints.h"
#include "application/state/ApplicationStateSession.h"
#include "application/uwf/adapters/UwfConfigurationRepository.h"
#include "foundation/logging/Log.h"

namespace {
using namespace uwf::app;
using namespace uwf::compat;

class MemoryPolicyUwf final : public uwf::compat::Uwf {
 public:
  bool loaded = true;
  std::map<OverlayProperty, std::int64_t> values{{OverlayProperty::CurrentFilterEnabled, 0}, {OverlayProperty::CurrentOverlayType, 1},
                                                 {OverlayProperty::CurrentOverlayFlags, 0},  {OverlayProperty::NextFilterEnabled, 1},
                                                 {OverlayProperty::NextOverlayType, 1},      {OverlayProperty::NextOverlayFlags, 0},
                                                 {OverlayProperty::ResetPersistentState, 0}};
  std::map<OverlayProperty, Failure> observationFailures;
  std::vector<std::pair<OverlayProperty, std::int64_t>> writes;
  std::vector<std::pair<OverlayOption, bool>> optionWrites;
  std::function<std::optional<Response>(OverlayProperty, std::int64_t)> onWrite;
  std::optional<Effect> returnedEffect;

  UwfStateSnapshot stateSnapshot() const override {
    auto facts = std::make_shared<UwfStateFacts>();
    if (!loaded) {
      facts->refreshFailure = Failure{ErrorKind::Unavailable, Effect::None, "UWF state unavailable", {}};
      return facts;
    }
    const auto scalar = [&](const OverlayProperty node) -> std::optional<std::int64_t> {
      if (observationFailures.contains(node)) return std::nullopt;
      return values.at(node);
    };
    const auto flagsFor = [&](const OverlayProperty node, ObservedBitFacts& bits) {
      if (const auto failed = observationFailures.find(node); failed != observationFailures.end()) {
        bits = failed->second.kind == ErrorKind::Unsupported ? ObservedBitFacts::unsupported() : ObservedBitFacts::failed(failed->second);
        return;
      }
      bits = ObservedBitFacts::known(static_cast<std::uint32_t>(values.at(node)));
    };
    if (const auto v = scalar(OverlayProperty::CurrentFilterEnabled)) facts->current.filterEnabled = *v != 0;
    if (const auto v = scalar(OverlayProperty::NextFilterEnabled)) facts->next.filterEnabled = *v != 0;
    if (const auto v = scalar(OverlayProperty::CurrentOverlayType)) facts->current.overlayType = static_cast<std::uint32_t>(*v);
    if (const auto v = scalar(OverlayProperty::NextOverlayType)) facts->next.overlayType = static_cast<std::uint32_t>(*v);
    flagsFor(OverlayProperty::CurrentOverlayFlags, facts->current.overlayFlags);
    flagsFor(OverlayProperty::NextOverlayFlags, facts->next.overlayFlags);
    if (const auto failed = observationFailures.find(OverlayProperty::ResetPersistentState); failed != observationFailures.end()) {
      facts->runtime.resetState = failed->second.kind == ErrorKind::Unsupported ? uwf::core::Observed<std::uint32_t, Failure>::unsupported()
                                                                                : uwf::core::Observed<std::uint32_t, Failure>::failed(failed->second);
    } else {
      facts->runtime.resetState.set(static_cast<std::uint32_t>(values.at(OverlayProperty::ResetPersistentState)));
    }
    return facts;
  }
  void updateState(UwfStateFacts) const override {}
  void synchronize(const std::function<void()>& action) const override { action(); }
  Response refreshState(const Context&) const override { return Response::success(std::monostate{}, Effect::None); }
  Capability probeImpl(const Request&) const override { return {Support::Supported, {}}; }
  Response dispatch(const Request& request, const Context&) const override {
    auto* self = const_cast<MemoryPolicyUwf*>(this);
    OverlayProperty node = OverlayProperty::NextOverlayFlags;
    std::int64_t nextValue = 0;
    if (const auto* option = std::get_if<SetOverlayOption>(&request)) {
      self->optionWrites.emplace_back(option->option, option->value);
      const auto mask = option->option == OverlayOption::Passthrough  ? OverlayFlags::Passthrough
                        : option->option == OverlayOption::Persistent ? OverlayFlags::Persistent
                                                                      : OverlayFlags::ReadOnlyMedia;
      const auto prior = static_cast<std::uint32_t>(self->values.at(OverlayProperty::NextOverlayFlags));
      nextValue = option->value ? prior | mask : prior & ~mask;
    } else if (const auto* number = std::get_if<SetNumber>(&request); number && number->property == NumberProperty::ResetPersistentState) {
      node = OverlayProperty::ResetPersistentState;
      nextValue = number->value;
    } else {
      return Response::fail(ErrorKind::Unsupported, "Unexpected policy request");
    }
    const auto previous = self->values.at(node);
    self->writes.emplace_back(node, nextValue);
    if (self->onWrite) {
      if (auto overridden = self->onWrite(node, nextValue)) return std::move(*overridden);
    } else {
      self->values.at(node) = nextValue;
    }
    const auto effect = self->returnedEffect.value_or(previous == nextValue ? Effect::None : Effect::Confirmed);
    return Response::success(std::monostate{}, effect);
  }
};

OverlayPolicySnapshot expectedBaseline(const std::optional<std::uint32_t> flags = {}, const std::optional<std::int64_t> reset = {}) {
  OverlayPolicySnapshot baseline;
  if (flags) baseline.next.flags = PolicyObservation<OverlayFlags>::available(OverlayFlags{*flags});
  if (reset) baseline.resetPersistentState = PolicyObservation<std::int64_t>::available(*reset);
  return baseline;
}

const OverlayPolicyFailure* firstPolicyFailure(const ConfigurationApplyResult& result) {
  for (const auto& step : result.steps)
    if (const auto* failure = step.policyFailure()) return failure;
  return nullptr;
}

QStringList logRecords(const char level) {
  QStringList result;
  const auto marker = std::string(" ") + level + ' ';
  for (const auto& line : uwf::recentLogLines())
    if (line.find(marker) < line.find(']')) result.append(QString::fromStdString(line));
  return result;
}

Failure diagnosticFailure() {
  return {.kind = ErrorKind::AccessDenied,
          .effect = Effect::None,
          .message = "provider rejected the change\n节点错误详情",
          .diagnostics = {{"CSP", "Replace", 0x80070005u, "COM diagnostic 完整 UTF-8 原始详情\n<wap-provisioningdoc>拒绝写入</wap-provisioningdoc>"}}};
}

Response failureResponse(Failure detail) {
  Response response;
  response.effect = detail.effect;
  response.failure = std::move(detail);
  return response;
}

class OverlayPolicyTests final : public QObject {
  Q_OBJECT
 private slots:
  void failedObservationsDoNotEstablishPersistenceOrResetMode() {
    OverlayPolicySnapshot state;
    state.current.overlayType.setValue(1);
    state.current.flags.setValue(OverlayFlags{OverlayFlags::Persistent});
    state.resetPersistentState.setValue(1);
    QCOMPARE(state.currentPersistentDisk(), std::optional{true});
    QCOMPARE(state.resetMode(), std::optional{PersistentReset::Clear});
    state.current.overlayType = PolicyObservation<std::int64_t>::failed({});
    state.resetPersistentState = PolicyObservation<std::int64_t>::failed({});
    QVERIFY(!state.currentPersistentDisk());
    QVERIFY(!state.resetMode());
    state.current.overlayType.setValue(1);
    state.current.flags = PolicyObservation<OverlayFlags>::failed({});
    QVERIFY(!state.currentPersistentDisk());
  }

  void compatibilityEffectsCrossTheOverlayPortUnchanged_data() {
    QTest::addColumn<int>("effect");
    QTest::addColumn<bool>("option");
    for (const auto effect : {Effect::None, Effect::Confirmed, Effect::Uncertain})
      for (const bool option : {false, true})
        QTest::newRow(qUtf8Printable(QStringLiteral("effect-%1-option-%2").arg(static_cast<int>(effect)).arg(option))) << static_cast<int>(effect) << option;
  }
  void compatibilityEffectsCrossTheOverlayPortUnchanged() {
    QFETCH(int, effect);
    QFETCH(bool, option);
    const auto port = std::make_shared<MemoryPolicyUwf>();
    port->values[OverlayProperty::CurrentFilterEnabled] = option ? 0 : 1;
    port->values[OverlayProperty::CurrentOverlayType] = 1;
    port->values[OverlayProperty::CurrentOverlayFlags] = OverlayFlags::Persistent;
    port->values[OverlayProperty::NextOverlayFlags] = option ? 0 : OverlayFlags::Persistent;
    port->returnedEffect = static_cast<Effect>(effect);
    const auto repository = uwfConfigurationRepository(port);
    OverlayPolicyDelta changes;
    if (option)
      changes.passthrough = true;
    else
      changes.reset = PersistentReset::Clear;
    const auto result = repository->applyOverlayPolicy(changes, {});
    if (static_cast<Effect>(effect) == Effect::Uncertain) {
      QVERIFY(result.failed());
      QCOMPARE(result.writeEffect(), WriteEffect::Uncertain);
      QVERIFY(firstPolicyFailure(result) != nullptr);
      QCOMPARE(firstPolicyFailure(result)->kind, OperationFailureKind::Failed);
    } else {
      QVERIFY(!result.failed());
      QCOMPARE(result.writeEffect(), static_cast<Effect>(effect) == Effect::None ? WriteEffect::None : WriteEffect::Confirmed);
    }
    QCOMPARE(port->writes.size(), std::size_t{1});
  }

  void unsupportedObservationsUseSemanticKindsOnly() {
    for (const bool unsupported : {false, true}) {
      const auto port = std::make_shared<MemoryPolicyUwf>();
      port->observationFailures[OverlayProperty::ResetPersistentState] = {
          .kind = unsupported ? ErrorKind::Unsupported : ErrorKind::AccessDenied,
          .effect = Effect::None,
          .message = "Original backend message",
          // Contradict the semantic kind to verify diagnostics cannot reclassify it.
          .diagnostics = {{"CSP", "Get", unsupported ? 0x80070005u : 0x80004001u, "opaque detail"}}};
      const auto state = uwfConfigurationRepository(port)->publishedOverlayPolicy();
      QCOMPARE(state.resetPersistentState.isUnsupported(), unsupported);
      QCOMPARE(state.resetPersistentState.isFailed(), !unsupported);
      if (!unsupported) {
        QVERIFY(state.resetPersistentState.failure() != nullptr);
        QVERIFY(state.resetPersistentState.failure()->diagnostics.find("0x80004001") != std::string::npos);
      }
    }
  }

  void commandReceiptDoesNotRequireASecondObservation_data() {
    QTest::addColumn<int>("effect");
    QTest::addColumn<bool>("matches");
    for (const auto effect : {Effect::None, Effect::Confirmed, Effect::Uncertain})
      for (const bool matches : {false, true})
        QTest::newRow(qUtf8Printable(QStringLiteral("effect-%1-matches-%2").arg(static_cast<int>(effect)).arg(matches))) << static_cast<int>(effect) << matches;
  }
  void commandReceiptDoesNotRequireASecondObservation() {
    QFETCH(int, effect);
    QFETCH(bool, matches);
    const auto compatEffect = static_cast<Effect>(effect);
    const auto expectedWriteEffect =
        compatEffect == Effect::None ? WriteEffect::None : compatEffect == Effect::Confirmed ? WriteEffect::Confirmed : WriteEffect::Uncertain;
    const auto port = std::make_shared<MemoryPolicyUwf>();
    port->values[OverlayProperty::NextOverlayFlags] = matches && compatEffect == Effect::None ? OverlayFlags::Passthrough : 0;
    port->returnedEffect = compatEffect;
    port->onWrite = [&](const auto node, const auto value) -> std::optional<Response> {
      if (matches) port->values[node] = value;
      return std::nullopt;
    };
    const auto repository = uwfConfigurationRepository(port);
    const auto result = repository->applyOverlayPolicy({.passthrough = true}, {});
    const bool success = compatEffect != Effect::Uncertain;
    QCOMPARE(!result.failed(), success);
    QCOMPARE(result.writeEffect(), expectedWriteEffect);
    QCOMPARE(result.steps.front().writeEffect, expectedWriteEffect);
    QCOMPARE(result.steps.front().outcome, success ? ConfigurationStepOutcome::Succeeded : ConfigurationStepOutcome::Failed);
    QCOMPARE(port->optionWrites.size(), std::size_t{1});

    if (success) QVERIFY(result.observedOverlayPolicy->next.flags.observedValue()->passthrough());
    if (!success) {
      QVERIFY(firstPolicyFailure(result) != nullptr);
      QCOMPARE(firstPolicyFailure(result)->effect, result.writeEffect());
    }
  }

  void failedPolicyOperationsLogOneCompleteError_data() {
    QTest::addColumn<int>("kind");
    QTest::newRow("provider-rejected") << 0;
    QTest::newRow("transport-uncertain") << 1;
    QTest::newRow("matching-readback-after-api-error") << 2;
    QTest::newRow("partially-applied") << 3;
    QTest::newRow("required-read-failed") << 4;
  }
  void failedPolicyOperationsLogOneCompleteError() {
    QFETCH(int, kind);
    const auto port = std::make_shared<MemoryPolicyUwf>();
    port->values[OverlayProperty::CurrentOverlayFlags] = port->values[OverlayProperty::NextOverlayFlags] = OverlayFlags::Persistent;
    auto detail = diagnosticFailure();
    if (kind == 1 || kind == 2) {
      detail.kind = ErrorKind::Unavailable;
      detail.effect = Effect::Uncertain;
      detail.diagnostics = {{"CSP", "Replace", 0x80004005u, "lost transport reply"}};
    }
    if (kind == 4) {
      port->observationFailures[OverlayProperty::NextOverlayFlags] = detail;
    } else {
      port->onWrite = [&](const OverlayProperty node, const std::int64_t value) -> std::optional<Response> {
        const bool fail = kind != 3 || port->writes.size() == 2;
        if (!fail || kind == 2) port->values[node] = value;
        if (fail) return failureResponse(detail);
        return std::nullopt;
      };
    }
    OverlayPolicyDelta changes;
    changes.passthrough = true;
    if (kind == 3) changes.persistent = false;
    const auto repository = uwfConfigurationRepository(port);
    uwf::clearLogLines();
    const auto result = repository->applyOverlayPolicy(changes, {});
    QVERIFY(result.failed());
    const auto errors = logRecords('E');
    QCOMPARE(errors.size(), 1);
    const auto& record = errors.front();
    QVERIFY(record.contains(QString::fromStdString(detail.message)));
    QVERIFY(record.contains(QString::fromStdString(detail.diagnostics.front().detail)));
    QVERIFY(record.contains(kind == 1 || kind == 2 ? QStringLiteral("code=0x80004005") : QStringLiteral("code=0x80070005")));
    QVERIFY(record.contains(QString::fromStdString(std::string(overlayPropertyName(OverlayProperty::NextOverlayFlags)))));
    if (kind == 4) {
      QVERIFY(port->writes.empty());
      QVERIFY(record.contains(QStringLiteral("writeAttempted=false")));
    } else {
      QVERIFY(record.contains(QStringLiteral("writeAttempted=true")));
      QVERIFY(record.contains(QStringLiteral("before=0 requested=1")));
    }
    const auto effect = kind == 1 || kind == 2 ? WriteEffect::Uncertain : kind == 3 ? WriteEffect::Confirmed : WriteEffect::None;
    QCOMPARE(result.writeEffect(), effect);
    QVERIFY(record.contains(effect == WriteEffect::Uncertain   ? QStringLiteral("effect=uncertain")
                            : effect == WriteEffect::Confirmed ? QStringLiteral("effect=confirmed")
                                                               : QStringLiteral("effect=none")));
    QCOMPARE(port->writes.size(), kind == 4 ? std::size_t{0} : kind == 3 ? std::size_t{2} : std::size_t{1});
  }

  void policyAndBaselineBlocksAreWarningsWithoutWrites() {
    for (const bool stale : {false, true}) {
      const auto port = std::make_shared<MemoryPolicyUwf>();
      port->values[OverlayProperty::CurrentFilterEnabled] = stale ? 0 : 1;
      const auto repository = uwfConfigurationRepository(port);
      const auto baseline = stale ? expectedBaseline(OverlayFlags::Passthrough) : OverlayPolicySnapshot{};
      uwf::clearLogLines();
      const auto result = repository->applyOverlayPolicy({.passthrough = true}, baseline);
      QVERIFY(result.failed());
      QVERIFY(port->writes.empty());
      QVERIFY(logRecords('E').isEmpty());
      QCOMPARE(logRecords('W').size(), 1);
      QVERIFY(logRecords('W').constFirst().contains(QStringLiteral("apply blocked:")));
    }
  }

  void configurationExecutionDoesNotRepeatThePolicyError() {
    const auto port = std::make_shared<MemoryPolicyUwf>();
    const auto detail = diagnosticFailure();
    port->onWrite = [detail](OverlayProperty, std::int64_t) -> std::optional<Response> { return failureResponse(detail); };
    const auto repository = uwfConfigurationRepository(port);
    uwf::core::UwfSnapshot settings;
    settings.uwfAvailable = settings.elevated = true;
    settings.next.overlay = {.type = uwf::core::OverlayType::Disk, .maximumSizeMb = 2048, .warningThresholdMb = 512, .criticalThresholdMb = 1024};
    ConfigurationChanges changes;
    changes.overlayPolicy.passthrough = true;
    const auto plan = planApplicationConfiguration({.changes = changes, .snapshot = settings, .policy = repository->publishedOverlayPolicy()});
    uwf::clearLogLines();
    const auto result = ConfigurationExecutor(repository).apply(plan);
    QVERIFY(result.failed());
    QCOMPARE(logRecords('E').size(), 1);
    QCOMPARE(std::ranges::count_if(result.steps, [](const auto& step) { return step.policyFailure() != nullptr; }), std::ptrdiff_t{1});
    QVERIFY(result.steps.front().policyFailure()->diagnostics.find("0x80070005") != std::string::npos);
    QCOMPARE(result.steps.front().policyFailure()->kind, OperationFailureKind::AccessDenied);
    for (const auto& step : result.steps) {
      QVERIFY(step.description.find("<wap-provisioningdoc>") == std::string::npos);
      QVERIFY(step.description.find("backend=CSP") == std::string::npos);
    }
  }

  void providerNormalizationOfUneditedFlagsIsAnObservation() {
    const auto port = std::make_shared<MemoryPolicyUwf>();
    port->values[OverlayProperty::NextOverlayFlags] = 0x80;
    port->onWrite = [&](OverlayProperty node, std::int64_t value) -> std::optional<Response> {
      port->values[node] = value | 0x101;
      return std::nullopt;
    };
    const auto repository = uwfConfigurationRepository(port);
    const auto result = repository->applyOverlayPolicy({.persistent = true}, expectedBaseline(0x80));
    QVERIFY(!result.failed());
    QCOMPARE(result.observedOverlayPolicy->next.flags.observedValue()->raw, 0x82u);

    QCOMPARE(repository->publishedOverlayPolicy().next.flags.observedValue()->raw, 0x183u);
    QCOMPARE(result.steps.front().outcome, ConfigurationStepOutcome::Succeeded);
    QCOMPARE(result.steps.front().message->overlayOption, std::optional{OverlayOption::Persistent});
    QCOMPARE(result.steps.front().message->flagValue, std::optional{true});
    QCOMPARE(port->writes.size(), std::size_t{1});
  }

  void configurationReceiptsUseOnlyTheirWriteOutcomes_data() {
    QTest::addColumn<int>("boundary");
    QTest::newRow("first-step-rejected") << 0;
    QTest::newRow("later-step-uncertain") << 1;
    QTest::newRow("final-readback-failed") << 2;
  }
  void configurationReceiptsUseOnlyTheirWriteOutcomes() {
    QFETCH(int, boundary);
    const auto port = std::make_shared<MemoryPolicyUwf>();
    const auto repository = uwfConfigurationRepository(port);
    const auto baseline = repository->publishedOverlayPolicy();
    int writes = 0;
    port->onWrite = [&, boundary](const OverlayProperty node, const std::int64_t value) -> std::optional<Response> {
      ++writes;
      if (boundary == 0 || (boundary == 1 && writes == 2)) {
        auto failure = diagnosticFailure();
        failure.effect = boundary == 0 ? Effect::None : Effect::Uncertain;
        return failureResponse(std::move(failure));
      }
      port->values[node] = value;
      if (boundary == 2 && writes == 2) port->observationFailures[node] = diagnosticFailure();
      return std::nullopt;
    };
    const OverlayPolicyDelta changes{.passthrough = true, .persistent = true};
    const auto result = repository->applyOverlayPolicy(changes, baseline);
    QCOMPARE(result.steps.size(), std::size_t{2});
    QCOMPARE(result.succeededOperations(), boundary == 0 ? 0 : boundary == 1 ? 1 : 2);
    QCOMPARE(result.failedOperations(), boundary == 2 ? 0 : 1);
    QCOMPARE(result.notAttemptedOperations(), boundary == 0 ? 1 : 0);
    QCOMPARE(result.dependencySkippedOperations(), 0);
    QCOMPARE(result.batchFailures(), 0);
    QCOMPARE(result.failed(), boundary != 2);
    QCOMPARE(result.anyWriteConfirmed(), boundary != 0);
    QCOMPARE(result.reconciliationRequired(), boundary != 0);
    QCOMPARE(result.writeEffect(), boundary == 0 ? WriteEffect::None : boundary == 1 ? WriteEffect::Uncertain : WriteEffect::Confirmed);
    if (boundary == 2) {
      QCOMPARE(result.steps[0].outcome, ConfigurationStepOutcome::Succeeded);
      QCOMPARE(result.steps[1].outcome, ConfigurationStepOutcome::Succeeded);
    }
  }

  void successfulReceiptNeedsNoFinalFlagObservation() {
    uwf::clearLogLines();
    const auto port = std::make_shared<MemoryPolicyUwf>();
    port->onWrite = [&](OverlayProperty node, std::int64_t) -> std::optional<Response> {
      port->values[node] = 0x80;
      return std::nullopt;
    };
    const auto repository = uwfConfigurationRepository(port);
    const auto result = repository->applyOverlayPolicy({.persistent = true}, {});
    QVERIFY(!result.failed());
    QCOMPARE(result.writeEffect(), WriteEffect::Confirmed);
    QCOMPARE(result.steps.front().outcome, ConfigurationStepOutcome::Succeeded);
    QCOMPARE(result.steps.front().writeEffect, WriteEffect::Confirmed);
    QCOMPARE(result.observedOverlayPolicy->next.flags.observedValue()->raw, OverlayFlags::Persistent);
    QCOMPARE(port->writes.size(), std::size_t{1});

    QVERIFY(logRecords('E').isEmpty());
    QCOMPARE(repository->publishedOverlayPolicy().next.flags.observedValue()->raw, std::uint32_t{0x80});
  }

  void confirmedEffectSurvivesAnOperationsFailure() {
    const auto port = std::make_shared<MemoryPolicyUwf>();
    port->onWrite = [](const OverlayProperty, const std::int64_t) -> std::optional<Response> {
      auto detail = diagnosticFailure();
      detail.effect = Effect::Confirmed;
      return failureResponse(std::move(detail));
    };
    const auto result = uwfConfigurationRepository(port)->applyOverlayPolicy({.persistent = true}, {});
    QVERIFY(result.failed());
    QCOMPARE(result.steps.front().writeEffect, WriteEffect::Confirmed);
    QCOMPARE(result.writeEffect(), WriteEffect::Confirmed);
  }

  void malformedLaterObservationCannotEraseASuccessfulReceipt() {
    const auto port = std::make_shared<MemoryPolicyUwf>();
    port->onWrite = [&](OverlayProperty node, std::int64_t) -> std::optional<Response> {
      port->observationFailures[node] = {.kind = ErrorKind::Protocol, .effect = Effect::None, .message = "Published observation is malformed", .diagnostics = {}};
      return std::nullopt;
    };
    const auto repository = uwfConfigurationRepository(port);
    const auto result = repository->applyOverlayPolicy({.passthrough = true}, {});
    QVERIFY(!result.failed());
    QCOMPARE(result.steps.front().outcome, ConfigurationStepOutcome::Succeeded);
    QCOMPARE(result.steps.front().writeEffect, WriteEffect::Confirmed);
    QCOMPARE(result.writeEffect(), WriteEffect::Confirmed);
    QCOMPARE(result.observedOverlayPolicy->next.flags.observedValue()->raw, OverlayFlags::Passthrough);

    QVERIFY(repository->publishedOverlayPolicy().next.flags.isFailed());
  }

  void unavailableTransportIsDistinctFromUnreadableNodes() {
    const auto port = std::make_shared<MemoryPolicyUwf>();
    port->loaded = false;
    const auto repository = uwfConfigurationRepository(port);
    const auto missing = repository->publishedOverlayPolicy();
    QVERIFY(!missing.transportAvailable);

    QVERIFY(missing.next.flags.isUnobserved());
    port->loaded = true;
    port->observationFailures[OverlayProperty::NextOverlayFlags] = {.kind = ErrorKind::AccessDenied, .effect = Effect::None, .message = "Denied", .diagnostics = {}};
    const auto unreadable = repository->publishedOverlayPolicy();
    QVERIFY(unreadable.transportAvailable);
    QVERIFY(unreadable.next.flags.isFailed());
    QVERIFY(unreadable.current.flags.isAvailable());
  }

  void independentObservationsAndCoreComposition() {
    const auto port = std::make_shared<MemoryPolicyUwf>();
    port->values[OverlayProperty::NextOverlayFlags] = 0x80000001;
    port->observationFailures[OverlayProperty::ResetPersistentState] = {.kind = ErrorKind::AccessDenied, .effect = Effect::None, .message = "Access denied", .diagnostics = {}};
    const auto repository = uwfConfigurationRepository(port);
    const auto state = repository->publishedOverlayPolicy();
    QCOMPARE(state.next.flags.observedValue()->raw, std::uint32_t{0x80000001});
    QVERIFY(state.resetPersistentState.isFailed());
    QVERIFY(!state.resetPersistentState.isAvailable());
    QVERIFY(port->writes.empty());
    ApplicationState application;
    application.snapshot.uwfAvailable = true;
    application.snapshot.elevated = true;
    application.overlayPolicy = state;
    ApplicationStateSession session;
    session.commit(application);
    QVERIFY(session.configurationWritesAllowed());
    QVERIFY(session.overlayPolicy().resetPersistentState.isFailed());
    port->observationFailures[OverlayProperty::ResetPersistentState].kind = ErrorKind::Unsupported;
    QVERIFY(repository->publishedOverlayPolicy().resetPersistentState.isUnsupported());
    port->observationFailures[OverlayProperty::ResetPersistentState].kind = ErrorKind::Unavailable;
    QVERIFY(repository->publishedOverlayPolicy().resetPersistentState.isFailed());
  }

  void preservesAllUneditedFlagBits() {
    for (const std::uint32_t initial : {0u, 1u, 2u, 3u, 0x40u, 0x80000000u, 0xFFFFFFFBu}) {
      for (const bool enable : {false, true}) {
        const auto port = std::make_shared<MemoryPolicyUwf>();
        port->values[OverlayProperty::NextOverlayFlags] = initial;
        const auto repository = uwfConfigurationRepository(port);
        const auto result = repository->applyOverlayPolicy({.passthrough = enable}, expectedBaseline(initial));
        QVERIFY(!result.failed());
        const auto actual = result.observedOverlayPolicy->next.flags.observedValue()->raw;
        QCOMPARE(actual & ~OverlayFlags::Passthrough, initial & ~OverlayFlags::Passthrough);
        QCOMPARE((actual & OverlayFlags::Passthrough) != 0, enable);
        QCOMPARE(port->writes.size(), std::size_t{1});
        QCOMPARE(result.writeEffect(), initial == actual ? WriteEffect::None : WriteEffect::Confirmed);
      }
    }
  }

  void optionsUseSeparateDomainCommandsAndObserveOpaqueProviderChanges() {
    const auto port = std::make_shared<MemoryPolicyUwf>();
    port->values[OverlayProperty::NextOverlayType] = 0;
    port->values[OverlayProperty::NextOverlayFlags] = 0x82;
    port->onWrite = [&](const OverlayProperty node, const std::int64_t value) -> std::optional<Response> {
      port->values[node] = value | 0x100;
      return std::nullopt;
    };
    const auto repository = uwfConfigurationRepository(port);
    const auto result = repository->applyOverlayPolicy({.passthrough = true, .persistent = false, .readOnlyMedia = true}, expectedBaseline(0x82));
    QVERIFY(!result.failed());
    QCOMPARE(port->optionWrites, (std::vector<std::pair<OverlayOption, bool>>{
                                     {OverlayOption::Passthrough, true}, {OverlayOption::Persistent, false}, {OverlayOption::ReadOnlyMedia, true}}));
    QCOMPARE(result.observedOverlayPolicy->next.flags.observedValue()->raw, std::uint32_t{0x85});

    QCOMPARE(repository->publishedOverlayPolicy().next.flags.observedValue()->raw, std::uint32_t{0x185});
    QCOMPARE(result.steps.size(), std::size_t{3});
    QCOMPARE(result.steps[0].message->overlayOption, std::optional{OverlayOption::Passthrough});
    QCOMPARE(result.steps[1].message->overlayOption, std::optional{OverlayOption::Persistent});
    QCOMPARE(result.steps[2].message->overlayOption, std::optional{OverlayOption::ReadOnlyMedia});
  }

  void ramPassthroughAndDiskPersistentAreDifferent() {
    const auto port = std::make_shared<MemoryPolicyUwf>();
    port->values[OverlayProperty::NextOverlayType] = 0;
    const auto repository = uwfConfigurationRepository(port);
    OverlayPolicyDelta changes;
    changes.passthrough = true;
    QVERIFY(!repository->applyOverlayPolicy(changes, {}).failed());
    changes.persistent = true;
    const auto rejected = repository->applyOverlayPolicy(changes, {});
    QVERIFY(rejected.failed());
    QVERIFY(firstPolicyFailure(rejected) != nullptr);
    QCOMPARE(firstPolicyFailure(rejected)->origin, OverlayPolicyFailureOrigin::Policy);
    QCOMPARE(port->writes.size(), std::size_t{1});
    port->values[OverlayProperty::NextOverlayType] = 1;
    QVERIFY(!repository->applyOverlayPolicy(changes, {}).failed());
    QCOMPARE(port->values[OverlayProperty::NextOverlayFlags], 3);
  }

  void flagChangesUseCurrentSessionPreconditions_data() {
    QTest::addColumn<bool>("currentEnabled");
    QTest::addColumn<bool>("nextEnabled");
    QTest::addColumn<int>("nextType");
    QTest::addColumn<std::uint32_t>("initialFlags");
    QTest::addColumn<bool>("persistent");
    QTest::addColumn<bool>("allowed");
    QTest::newRow("on-disk-passthrough") << true << true << 1 << std::uint32_t{1} << false << false;
    QTest::newRow("on-disk-persistent") << true << true << 1 << std::uint32_t{1} << true << false;
    QTest::newRow("on-next-off-passthrough") << true << false << 1 << std::uint32_t{1} << false << false;
    QTest::newRow("on-next-off-persistent") << true << false << 1 << std::uint32_t{1} << true << false;
    QTest::newRow("off-next-off-passthrough") << false << false << 1 << std::uint32_t{1} << false << true;
    QTest::newRow("off-next-off-persistent") << false << false << 1 << std::uint32_t{1} << true << true;
    QTest::newRow("off-next-on-disk-passthrough") << false << true << 1 << std::uint32_t{1} << false << true;
    QTest::newRow("off-next-on-disk-persistent") << false << true << 1 << std::uint32_t{1} << true << true;
    QTest::newRow("off-next-on-ram-passthrough") << false << true << 0 << std::uint32_t{0} << false << true;
    QTest::newRow("off-next-on-ram-persistent") << false << true << 0 << std::uint32_t{0} << true << false;
  }
  void flagChangesUseCurrentSessionPreconditions() {
    QFETCH(bool, currentEnabled);
    QFETCH(bool, nextEnabled);
    QFETCH(int, nextType);
    QFETCH(std::uint32_t, initialFlags);
    QFETCH(bool, persistent);
    QFETCH(bool, allowed);
    const auto port = std::make_shared<MemoryPolicyUwf>();
    port->values[OverlayProperty::CurrentFilterEnabled] = currentEnabled;
    port->values[OverlayProperty::NextFilterEnabled] = nextEnabled;
    port->values[OverlayProperty::NextOverlayType] = nextType;
    port->values[OverlayProperty::NextOverlayFlags] = initialFlags;
    const auto repository = uwfConfigurationRepository(port);
    const auto mask = persistent ? OverlayFlags::Persistent : OverlayFlags::Passthrough;
    const bool original = (initialFlags & mask) != 0;
    OverlayPolicyDelta changes;
    if (persistent)
      changes.persistent = !original;
    else
      changes.passthrough = !original;
    const auto result = repository->applyOverlayPolicy(changes, expectedBaseline(initialFlags));
    QCOMPARE(!result.failed(), allowed);
    if (!allowed) {
      QVERIFY(firstPolicyFailure(result) != nullptr);
      QCOMPARE(firstPolicyFailure(result)->origin, OverlayPolicyFailureOrigin::Policy);
      QCOMPARE(result.writeEffect(), WriteEffect::None);
      QCOMPARE(result.notAttemptedOperations(), 1);
      QCOMPARE(result.batchFailures(), 1);
      QVERIFY(port->writes.empty());
      return;
    }
    QCOMPARE(port->writes, (std::vector<std::pair<OverlayProperty, std::int64_t>>{{OverlayProperty::NextOverlayFlags, initialFlags ^ mask}}));
    if (persistent)
      changes.persistent = original;
    else
      changes.passthrough = original;
    QVERIFY(!repository->applyOverlayPolicy(changes, expectedBaseline(initialFlags ^ mask)).failed());
    QCOMPARE(port->values[OverlayProperty::NextOverlayFlags], std::int64_t{initialFlags});
    QCOMPARE(port->writes.size(), std::size_t{2});
  }

  void unreadableCurrentSessionPreventsFlagWrites() {
    for (const auto mask : {OverlayFlags::Passthrough, OverlayFlags::Persistent, OverlayFlags::ReadOnlyMedia}) {
      const auto port = std::make_shared<MemoryPolicyUwf>();
      port->observationFailures[OverlayProperty::CurrentFilterEnabled] = {.kind = ErrorKind::Unavailable, .effect = Effect::None, .message = "Unavailable", .diagnostics = {}};
      const auto repository = uwfConfigurationRepository(port);
      OverlayPolicyDelta changes;
      if (mask == OverlayFlags::Persistent)
        changes.persistent = true;
      else if (mask == OverlayFlags::Passthrough)
        changes.passthrough = true;
      else {
        port->values[OverlayProperty::NextOverlayFlags] = OverlayFlags::ReadOnlyMedia;
        changes.readOnlyMedia = false;
      }
      const auto result = repository->applyOverlayPolicy(changes, {});
      QVERIFY(result.failed());
      QVERIFY(firstPolicyFailure(result) != nullptr);
      QCOMPARE(firstPolicyFailure(result)->node, OverlayProperty::CurrentFilterEnabled);
      QCOMPARE(result.writeEffect(), WriteEffect::None);
      QVERIFY(port->writes.empty());
    }
  }

  void explicitUnchangedOptionsStillRequireAStoppedCurrentSession_data() {
    QTest::addColumn<bool>("persistent");
    QTest::addColumn<bool>("current");
    for (const bool persistent : {false, true})
      for (const bool current : {false, true})
        QTest::newRow(qUtf8Printable(QStringLiteral("persistent-%1-current-%2").arg(persistent).arg(current))) << persistent << current;
  }
  void explicitUnchangedOptionsStillRequireAStoppedCurrentSession() {
    QFETCH(bool, persistent);
    QFETCH(bool, current);
    const auto port = std::make_shared<MemoryPolicyUwf>();
    port->values[OverlayProperty::CurrentFilterEnabled] = current;
    port->values[OverlayProperty::NextOverlayFlags] = OverlayFlags::Passthrough | OverlayFlags::Persistent;
    const auto repository = uwfConfigurationRepository(port);
    OverlayPolicyDelta changes;
    if (persistent)
      changes.persistent = true;
    else
      changes.passthrough = true;
    const auto result = repository->applyOverlayPolicy(changes, {});
    QCOMPARE(!result.failed(), !current);
    QCOMPARE(result.writeEffect(), WriteEffect::None);
    QCOMPARE(port->writes.size(), current ? std::size_t{0} : std::size_t{1});
    if (!current) {
      QCOMPARE(result.steps.front().outcome, ConfigurationStepOutcome::Succeeded);
      QCOMPARE(result.steps.front().writeEffect, WriteEffect::None);
    }
  }

  void explicitUnchangedResetStillDispatchesAndRequiresActivePersistentDisk() {
    const auto port = std::make_shared<MemoryPolicyUwf>();
    port->values[OverlayProperty::CurrentFilterEnabled] = 0;
    port->values[OverlayProperty::CurrentOverlayType] = 1;
    port->values[OverlayProperty::CurrentOverlayFlags] = OverlayFlags::Persistent;
    port->values[OverlayProperty::NextOverlayFlags] = OverlayFlags::Persistent;
    port->values[OverlayProperty::ResetPersistentState] = 0;
    const auto repository = uwfConfigurationRepository(port);

    // Same-value Preserve when Current UWF is disabled must fail policy admission without writing.
    const auto rejected = repository->applyOverlayPolicy({.reset = PersistentReset::Preserve}, {});
    QVERIFY(rejected.failed());
    QVERIFY(firstPolicyFailure(rejected) != nullptr);
    QCOMPARE(firstPolicyFailure(rejected)->origin, OverlayPolicyFailureOrigin::Policy);
    QVERIFY(port->writes.empty());

    // When Current persistent Disk overlay is active, same-value Preserve dispatches without a shortcut.
    port->values[OverlayProperty::CurrentFilterEnabled] = 1;
    const auto accepted = repository->applyOverlayPolicy({.reset = PersistentReset::Preserve}, {});
    QVERIFY(!accepted.failed());
    QCOMPARE(accepted.writeEffect(), WriteEffect::None);
    QCOMPARE(port->writes, (std::vector<std::pair<OverlayProperty, std::int64_t>>{{OverlayProperty::ResetPersistentState, 0}}));
  }

  void romChangesInEitherDirectionRequireCurrentFilterOff() {
    const auto port = std::make_shared<MemoryPolicyUwf>();
    const auto repository = uwfConfigurationRepository(port);
    OverlayPolicyDelta changes;
    changes.readOnlyMedia = true;
    QVERIFY(repository->applyOverlayPolicy(changes, {}).failed());  // Disk cannot enable ROM.
    port->values[OverlayProperty::NextOverlayType] = 0;
    port->values[OverlayProperty::CurrentFilterEnabled] = 1;
    QVERIFY(repository->applyOverlayPolicy(changes, {}).failed());
    port->values[OverlayProperty::CurrentFilterEnabled] = 0;
    QVERIFY(!repository->applyOverlayPolicy(changes, {}).failed());
    port->values[OverlayProperty::CurrentFilterEnabled] = 1;
    port->values[OverlayProperty::CurrentOverlayFlags] = 4;
    QVERIFY(repository->publishedOverlayPolicy().current.flags.observedValue()->readOnlyMedia());
    QVERIFY(repository->applyOverlayPolicy(changes, {}).failed());
    QCOMPARE(port->writes.size(), std::size_t{1});
    changes.readOnlyMedia = false;
    QVERIFY(repository->applyOverlayPolicy(changes, {}).failed());
    QCOMPARE(port->writes.size(), std::size_t{1});
    port->values[OverlayProperty::CurrentFilterEnabled] = 0;
    QVERIFY(!repository->applyOverlayPolicy(changes, {}).failed());
    QCOMPARE(port->values[OverlayProperty::NextOverlayFlags], 0);
    QCOMPARE(port->writes.size(), std::size_t{2});
    QVERIFY(repository->publishedOverlayPolicy().current.flags.observedValue()->readOnlyMedia());  // Next changes do not alter loaded Current flags.
  }

  void resetRequiresTheLoadedAndScheduledPersistentDisk() {
    const auto port = std::make_shared<MemoryPolicyUwf>();
    port->values[OverlayProperty::CurrentFilterEnabled] = 1;
    port->values[OverlayProperty::CurrentOverlayType] = 0;
    port->values[OverlayProperty::NextOverlayType] = 0;
    const auto repository = uwfConfigurationRepository(port);
    OverlayPolicyDelta changes;
    changes.reset = PersistentReset::UseSavedMode;
    QVERIFY(repository->applyOverlayPolicy(changes, {}).failed());
    QVERIFY(port->writes.empty());
    port->values[OverlayProperty::ResetPersistentState] = 255;
    QCOMPARE(repository->publishedOverlayPolicy().resetMode(), PersistentReset::UseSavedMode);
    QCOMPARE(repository->publishedOverlayPolicy().currentPersistentDisk(), false);
    changes.reset = PersistentReset::Clear;
    QVERIFY(repository->applyOverlayPolicy(changes, {}).failed());
    port->values[OverlayProperty::CurrentOverlayType] = 1;
    port->values[OverlayProperty::CurrentOverlayFlags] = OverlayFlags::Persistent;
    QVERIFY(repository->applyOverlayPolicy(changes, {}).failed());
    port->values[OverlayProperty::NextOverlayType] = 1;
    QVERIFY(repository->applyOverlayPolicy(changes, {}).failed());
    QVERIFY(port->writes.empty());
    port->values[OverlayProperty::NextOverlayFlags] = OverlayFlags::Persistent;
    QVERIFY(!repository->applyOverlayPolicy(changes, {}).failed());
    QCOMPARE(repository->publishedOverlayPolicy().resetMode(), PersistentReset::Clear);
    QCOMPARE(port->values[OverlayProperty::ResetPersistentState], 1);
    port->values[OverlayProperty::ResetPersistentState] = 17;
    QVERIFY(!repository->publishedOverlayPolicy().resetMode());
  }

  void conflictsAndAllValidationPrecedeWrites() {
    const auto port = std::make_shared<MemoryPolicyUwf>();
    const auto repository = uwfConfigurationRepository(port);
    OverlayPolicyDelta changes;
    changes.passthrough = true;
    const auto conflict = repository->applyOverlayPolicy(changes, expectedBaseline(0x40));
    QVERIFY(firstPolicyFailure(conflict) != nullptr);
    QCOMPARE(firstPolicyFailure(conflict)->origin, OverlayPolicyFailureOrigin::Conflict);
    QVERIFY(port->writes.empty());

    changes.reset = static_cast<PersistentReset>(2);
    const auto invalid = repository->applyOverlayPolicy(changes, expectedBaseline(0));
    QVERIFY(firstPolicyFailure(invalid) != nullptr);
    QCOMPARE(firstPolicyFailure(invalid)->origin, OverlayPolicyFailureOrigin::Policy);
    QVERIFY(port->writes.empty());

    changes.reset = PersistentReset::Clear;
    port->observationFailures[OverlayProperty::ResetPersistentState] = {.kind = ErrorKind::AccessDenied, .effect = Effect::None, .message = "denied", .diagnostics = {}};
    QVERIFY(repository->applyOverlayPolicy(changes, expectedBaseline(0)).failed());
    QVERIFY(port->writes.empty());
  }

  void partialFailureRetainsEarlierEffectsAndNeverReplays() {
    const auto port = std::make_shared<MemoryPolicyUwf>();
    port->onWrite = [&](OverlayProperty node, std::int64_t value) -> std::optional<Response> {
      if (port->writes.size() == 2) return failureResponse({.kind = ErrorKind::AccessDenied, .effect = Effect::None, .message = "denied", .diagnostics = {}});
      port->values.at(node) = value;
      return std::nullopt;
    };
    const auto repository = uwfConfigurationRepository(port);
    const auto result = repository->applyOverlayPolicy({.passthrough = true, .persistent = true}, {});
    QVERIFY(result.failed());
    QCOMPARE(result.writeEffect(), WriteEffect::Confirmed);
    QVERIFY(result.reconciliationRequired());
    QCOMPARE(result.steps[0].outcome, ConfigurationStepOutcome::Succeeded);
    QCOMPARE(result.steps[0].writeEffect, WriteEffect::Confirmed);
    QCOMPARE(result.steps[1].outcome, ConfigurationStepOutcome::Failed);
    QCOMPARE(result.steps[1].writeEffect, WriteEffect::None);
    QVERIFY(firstPolicyFailure(result) != nullptr);
    QCOMPARE(firstPolicyFailure(result)->effect, WriteEffect::None);
    QCOMPARE(port->writes.size(), std::size_t{2});
    QCOMPARE(port->values[OverlayProperty::NextOverlayFlags], 1);  // No rollback.
    QVERIFY(!result.observedOverlayPolicy->next.flags.observedValue()->persistent());
  }

  void ambiguousWriteIsNeitherReadBackNorRetried() {
    const auto port = std::make_shared<MemoryPolicyUwf>();
    const auto repository = uwfConfigurationRepository(port);
    port->onWrite = [&](OverlayProperty node, std::int64_t value) -> std::optional<Response> {
      port->values.at(node) = value;
      return failureResponse({.kind = ErrorKind::Unavailable, .effect = Effect::Uncertain, .message = "lost reply", .diagnostics = {}});
    };
    const auto failed = repository->applyOverlayPolicy({.passthrough = true}, {});
    QVERIFY(failed.failed());
    QCOMPARE(failed.writeEffect(), WriteEffect::Uncertain);
    QCOMPARE(failed.steps[0].outcome, ConfigurationStepOutcome::Failed);
    QVERIFY(!failed.observedOverlayPolicy->next.flags.isAvailable());
    QCOMPARE(port->writes.size(), std::size_t{1});
  }

  void failedSetterDoesNotReadOrUpgradeWriteEvidence_data() {
    QTest::addColumn<int>("writeEffect");
    QTest::addColumn<bool>("matches");
    for (const auto effect : {Effect::None, Effect::Confirmed, Effect::Uncertain})
      for (const bool matches : {false, true})
        QTest::newRow(qUtf8Printable(QStringLiteral("effect-%1-match-%2").arg(static_cast<int>(effect)).arg(matches))) << static_cast<int>(effect) << matches;
  }
  void failedSetterDoesNotReadOrUpgradeWriteEvidence() {
    QFETCH(int, writeEffect);
    QFETCH(bool, matches);
    const auto compatEffect = static_cast<Effect>(writeEffect);
    const auto expectedWriteEffect =
        compatEffect == Effect::None ? WriteEffect::None : compatEffect == Effect::Confirmed ? WriteEffect::Confirmed : WriteEffect::Uncertain;
    const auto port = std::make_shared<MemoryPolicyUwf>();
    port->onWrite = [&](const OverlayProperty node, const std::int64_t value) -> std::optional<Response> {
      if (matches) port->values[node] = value;
      return failureResponse({.kind = ErrorKind::Failed, .effect = compatEffect, .message = "incomplete side effect", .diagnostics = {}});
    };
    const auto repository = uwfConfigurationRepository(port);
    const auto result = repository->applyOverlayPolicy({.passthrough = true, .persistent = true}, {});
    QVERIFY(result.failed());
    QCOMPARE(result.writeEffect(), expectedWriteEffect);
    QVERIFY(firstPolicyFailure(result) != nullptr);
    QCOMPARE(firstPolicyFailure(result)->effect, expectedWriteEffect);
    QCOMPARE(result.steps.front().writeEffect, expectedWriteEffect);
    QCOMPARE(result.steps.front().outcome, ConfigurationStepOutcome::Failed);

    QCOMPARE(result.steps.back().outcome, ConfigurationStepOutcome::NotAttempted);
    QCOMPARE(firstPolicyFailure(result)->message, std::string("incomplete side effect"));
    QCOMPARE(port->writes.size(), std::size_t{1});
  }

  void batchUsesOnlyPublishedStateAndWriteReceipts() {
    const auto port = std::make_shared<MemoryPolicyUwf>();
    const auto repository = uwfConfigurationRepository(port);
    const auto result = repository->applyOverlayPolicy({.passthrough = true, .persistent = true}, {});
    QVERIFY(!result.failed());
    QCOMPARE(result.writeEffect(), WriteEffect::Confirmed);
    QCOMPARE(result.steps[1].outcome, ConfigurationStepOutcome::Succeeded);
    QCOMPARE(result.steps[1].writeEffect, WriteEffect::Confirmed);
    QCOMPARE(result.observedOverlayPolicy->next.flags.observedValue()->raw, OverlayFlags::Passthrough | OverlayFlags::Persistent);
    QCOMPARE(port->writes.size(), std::size_t{2});
  }

  void laterReadFailureDoesNotTurnAConfirmedCommandIntoFailure() {
    const auto port = std::make_shared<MemoryPolicyUwf>();
    port->onWrite = [&](OverlayProperty node, std::int64_t value) -> std::optional<Response> {
      port->values.at(node) = value;
      port->observationFailures[node] = {.kind = ErrorKind::AccessDenied, .effect = Effect::None, .message = "denied", .diagnostics = {}};
      return std::nullopt;
    };
    const auto repository = uwfConfigurationRepository(port);
    const auto result = repository->applyOverlayPolicy({.passthrough = true}, {});
    QVERIFY(!result.failed());
    QCOMPARE(result.writeEffect(), WriteEffect::Confirmed);
    QVERIFY(result.reconciliationRequired());
    QVERIFY(result.observedOverlayPolicy->next.flags.observedValue()->passthrough());
    QCOMPARE(port->writes.size(), std::size_t{1});

    QVERIFY(repository->publishedOverlayPolicy().next.flags.isFailed());
  }

  void receiptSnapshotRetainsEarlierAcknowledgedValues() {
    uwf::clearLogLines();
    const auto port = std::make_shared<MemoryPolicyUwf>();
    port->onWrite = [&](OverlayProperty node, std::int64_t value) -> std::optional<Response> {
      port->values.at(node) = value;
      if (port->writes.size() == 2) port->values[node] = 0;
      return std::nullopt;
    };
    const auto repository = uwfConfigurationRepository(port);
    const auto result = repository->applyOverlayPolicy({.passthrough = true, .persistent = true}, {});
    QVERIFY(!result.failed());
    QCOMPARE(result.writeEffect(), WriteEffect::Confirmed);
    QCOMPARE(result.steps[0].outcome, ConfigurationStepOutcome::Succeeded);
    QCOMPARE(result.steps[0].writeEffect, WriteEffect::Confirmed);
    QCOMPARE(result.observedOverlayPolicy->next.flags.observedValue()->raw, OverlayFlags::Passthrough | OverlayFlags::Persistent);
    QCOMPARE(port->writes.size(), std::size_t{2});

    QVERIFY(logRecords('E').isEmpty());
    QCOMPARE(repository->publishedOverlayPolicy().next.flags.observedValue()->raw, std::uint32_t{0});
  }

  void batchCompletesWithoutAProviderObservationAfterItsWrites() {
    const auto port = std::make_shared<MemoryPolicyUwf>();
    port->onWrite = [&](OverlayProperty node, std::int64_t value) -> std::optional<Response> {
      port->values.at(node) = value;
      if (port->writes.size() == 2)
        port->observationFailures[OverlayProperty::NextOverlayFlags] = {.kind = ErrorKind::AccessDenied, .effect = Effect::None, .message = "denied", .diagnostics = {}};
      return std::nullopt;
    };
    const auto repository = uwfConfigurationRepository(port);
    const auto result = repository->applyOverlayPolicy({.passthrough = true, .persistent = true}, {});
    QVERIFY(!result.failed());
    QCOMPARE(result.writeEffect(), WriteEffect::Confirmed);
    QCOMPARE(result.steps[0].outcome, ConfigurationStepOutcome::Succeeded);
    QCOMPARE(result.steps[0].writeEffect, WriteEffect::Confirmed);
    QCOMPARE(result.steps[1].outcome, ConfigurationStepOutcome::Succeeded);
    QCOMPARE(result.steps[1].writeEffect, WriteEffect::Confirmed);
    QVERIFY(result.observedOverlayPolicy->next.flags.observedValue()->passthrough());
    QCOMPARE(port->writes.size(), std::size_t{2});

    QVERIFY(repository->publishedOverlayPolicy().next.flags.isFailed());
  }

  void snapshotDoesNotBlockBehindAnInFlightApply() {
    using namespace std::chrono_literals;
    const auto port = std::make_shared<MemoryPolicyUwf>();
    std::promise<void> entered, release;
    auto enteredFuture = entered.get_future();
    auto releaseFuture = release.get_future().share();
    bool released = false;
    const auto finish = qScopeGuard([&] {
      if (!released) release.set_value();
    });
    port->onWrite = [&](OverlayProperty node, std::int64_t value) -> std::optional<Response> {
      entered.set_value();
      releaseFuture.wait();
      port->values[node] = value;
      return std::nullopt;
    };
    const auto repository = uwfConfigurationRepository(port);
    auto writer = std::async(std::launch::async, [&] { return repository->applyOverlayPolicy({.passthrough = true}, {}); });
    QVERIFY(enteredFuture.wait_for(2s) == std::future_status::ready);
    auto reader = std::async(std::launch::async, [&] { return repository->publishedOverlayPolicy(); });
    QVERIFY(reader.wait_for(2s) == std::future_status::ready);
    QVERIFY(reader.get().transportAvailable);
    release.set_value();
    released = true;
    QVERIFY(!writer.get().failed());
  }

  void ramToDiskRequiresExplicitOverlayFlagsWhileDiskToRamAllowsUnsupported() {
    using uwf::core::OverlayType;
    auto makePlan = [](const OverlayType initialType, const OverlayType targetType, const PolicyObservation<OverlayFlags>& nextFlags) {
      ConfigurationReviewInput input;
      input.snapshot.uwfAvailable = true;
      input.snapshot.current.filter.enabled = false;
      input.snapshot.next.filter.enabled = false;
      input.snapshot.next.overlay.type = initialType;
      input.snapshot.next.overlay.maximumSizeMb = 2048;
      input.policy.transportAvailable = true;
      input.policy.current.filterEnabled = PolicyObservation<bool>::available(false);
      input.policy.next.filterEnabled = PolicyObservation<bool>::available(false);
      input.policy.next.overlayType = PolicyObservation<std::int64_t>::available(static_cast<std::int64_t>(initialType));
      input.policy.next.flags = nextFlags;
      input.policy.resetPersistentState = PolicyObservation<std::int64_t>::unsupported();
      input.changes.settings.setOverlay.type = targetType;
      return reviewApplicationConfiguration(std::move(input));
    };

    const auto unsupported = PolicyObservation<OverlayFlags>::unsupported();
    // Disk -> RAM sets allowUnsupportedFlags and validates cleanly on WMI-only.
    const auto diskToRam = makePlan(OverlayType::Disk, OverlayType::RAM, unsupported);
    const auto diskToRamTarget = configurationOverlayTarget(diskToRam);
    QVERIFY(diskToRamTarget.flagMask != 0);
    QVERIFY(diskToRamTarget.allowUnsupportedFlags);
    QVERIFY(validateOverlayPolicyPlan(diskToRam).valid());

    // RAM -> Disk requires explicit Next.OverlayFlags so any active Read-Only Media bit is
    // confirmed clear before switching to Disk; Unsupported flags fail closed with FlagsUnavailable.
    const auto ramToDisk = makePlan(OverlayType::RAM, OverlayType::Disk, unsupported);
    const auto ramToDiskTarget = configurationOverlayTarget(ramToDisk);
    QVERIFY(ramToDiskTarget.flagMask != 0);
    QVERIFY(!ramToDiskTarget.allowUnsupportedFlags);
    const auto validation = validateOverlayPolicyPlan(ramToDisk);
    QVERIFY(!validation.valid());
    QCOMPARE(validation.conflicts.front().issue, OverlayPolicyIssue::FlagsUnavailable);
    QVERIFY_THROWS_EXCEPTION(OverlayPolicyError, (void)configurationPhases(ramToDisk));

    // When Next.OverlayFlags IS available and ROM is set, RAM -> Disk without disabling ROM
    // is rejected with MediaNeedsRam; explicitly disabling ROM emits a BeforeSettings ROM-clear phase.
    const auto romFlags = PolicyObservation<OverlayFlags>::available(OverlayFlags{OverlayFlags::ReadOnlyMedia});
    const auto ramToDiskStillRom = makePlan(OverlayType::RAM, OverlayType::Disk, romFlags);
    const auto romConflict = validateOverlayPolicyPlan(ramToDiskStillRom);
    QVERIFY(!romConflict.valid());
    QCOMPARE(romConflict.conflicts.front().issue, OverlayPolicyIssue::MediaNeedsRam);

    ConfigurationReviewInput clearRomInput;
    clearRomInput.snapshot.uwfAvailable = true;
    clearRomInput.snapshot.current.filter.enabled = false;
    clearRomInput.snapshot.next.filter.enabled = false;
    clearRomInput.snapshot.next.overlay.type = OverlayType::RAM;
    clearRomInput.snapshot.next.overlay.maximumSizeMb = 2048;
    clearRomInput.policy.transportAvailable = true;
    clearRomInput.policy.current.filterEnabled = PolicyObservation<bool>::available(false);
    clearRomInput.policy.next.filterEnabled = PolicyObservation<bool>::available(false);
    clearRomInput.policy.next.overlayType = PolicyObservation<std::int64_t>::available(static_cast<std::int64_t>(OverlayType::RAM));
    clearRomInput.policy.next.flags = romFlags;
    clearRomInput.policy.resetPersistentState = PolicyObservation<std::int64_t>::unsupported();
    clearRomInput.changes.settings.setOverlay.type = OverlayType::Disk;
    clearRomInput.changes.overlayPolicy.readOnlyMedia = false;
    const auto ramToDiskWithRom = reviewApplicationConfiguration(std::move(clearRomInput));
    QVERIFY(validateOverlayPolicyPlan(ramToDiskWithRom).valid());
    const auto phases = configurationPhases(ramToDiskWithRom);
    QVERIFY(!phases.empty());
    const auto* beforeFlags = std::get_if<ConfigurationOverlayPolicyPhase>(&phases.front());
    QVERIFY(beforeFlags != nullptr);
    QCOMPARE(beforeFlags->order, OverlayPolicyPhaseOrder::BeforeSettings);
    QCOMPARE(beforeFlags->changes.readOnlyMedia, std::optional{false});

    // Disk -> Disk no-op requires no flag observation.
    const auto noopDisk = makePlan(OverlayType::Disk, OverlayType::Disk, unsupported);
    QCOMPARE(configurationOverlayTarget(noopDisk).flagMask, std::uint32_t{0});
    QVERIFY(!configurationOverlayTarget(noopDisk).allowUnsupportedFlags);
    QVERIFY(validateOverlayPolicyPlan(noopDisk).valid());
  }
};
}  // namespace

QTEST_APPLESS_MAIN(OverlayPolicyTests)
#include "OverlayPolicyTests.moc"
