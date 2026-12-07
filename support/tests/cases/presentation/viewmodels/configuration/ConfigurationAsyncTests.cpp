// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#include <QElapsedTimer>
#include <QScopeGuard>
#include <QSignalSpy>
#include <QTest>
#include <QThread>
#include <QThreadPool>
#include <QTimer>
#include <atomic>
#include <exception>
#include <memory>
#include <thread>
#include <utility>

#include "application/configuration/contracts/ConfigurationPlan.h"
#include "application/configuration/editing/ConfigurationEditSession.h"
#include "application/configuration/execution/ConfigurationExecutor.h"
#include "application/staging/editing/FileStagingDraft.h"
#include "application/staging/contracts/FileStagingTypes.h"
#include "application/state/contracts/ApplicationStateSource.h"
#include "application/uwf/adapters/UwfConfigurationRepository.h"
#include "foundation/logging/Log.h"
#include "presentation/viewmodels/configuration/ApplyPlanViewModel.h"
#include "presentation/viewmodels/configuration/ImportViewModel.h"
#include "presentation/viewmodels/overlay/OverlayViewModel.h"
#include "presentation/viewmodels/shell/MainWindowViewModel.h"
#include "simulation/app/ConfigurationState.h"
#include "simulation/app/SimulatedUwf.h"
#include "simulation/uwf/FakeUwfBackend.h"
#include "support/app/ConfigurationFixture.h"
#include "support/app/FileTargetFixture.h"
#include "support/app/WorkerGate.h"

using namespace uwf;

namespace {
class StateSource final : public app::ApplicationStateSource {
 public:
  ReadOperation next;
  ReadOperation readOperation() override { return next; }
  ReadOperation publishedOperation() override { return next; }
};
class UsageSource final : public app::OverlayUsageReader {
 public:
  std::shared_ptr<test::WorkerGate> gate;
  app::OverlayUsageState read() const override {
    gate->wait({}, false);
    return app::OverlayUsageUnavailable{};
  }
};
class Actions final : public app::ConfigurationActions {
 public:
  std::shared_ptr<test::WorkerGate> gate;
  int prepares = 0;
  int completions = 0;
  int outcome = 0;
  std::exception_ptr prepareFailure;
  std::exception_ptr workerFailure;
  ApplyOperation prepareApply(const app::ConfigurationPlan&) override {
    ++prepares;
    if (prepareFailure) std::rethrow_exception(prepareFailure);
    if (outcome == 3) throw std::runtime_error("prepare failed");
    return [gate = gate, outcome = outcome, failure = workerFailure] {
      gate->wait({}, false);
      if (failure) std::rethrow_exception(failure);
      if (outcome == 2) throw std::runtime_error("worker failed");
      app::ConfigurationApplyResult result;
      result.steps.push_back({"Filter", app::ConfigurationStepOutcome::Succeeded, outcome == 1 ? app::WriteEffect::None : app::WriteEffect::Confirmed,
                              app::ConfigurationOperation{app::ConfigurationOperationKind::Filter, {}}});
      return result;
    };
  }
  void completeApply(const app::ConfigurationApplyResult&) override { ++completions; }
};
class ResultActions final : public app::ConfigurationActions {
 public:
  app::ConfigurationApplyResult result;
  bool logFailure = false;
  ApplyOperation prepareApply(const app::ConfigurationPlan&) override {
    return [result = result, logFailure = logFailure] {
      if (logFailure) UWF_LOG_E("test-backend") << "owned configuration failure";
      return result;
    };
  }
};

class ApplyStagingSource final : public app::CommitTraversalSource {
 public:
  const std::shared_ptr<test::WorkerGate> preparationGate = std::make_shared<test::WorkerGate>();
  const std::shared_ptr<test::WorkerGate> readbackGate = std::make_shared<test::WorkerGate>();
  std::atomic_bool watching{false};
  std::atomic_bool replaced{false};
  mutable std::atomic_int ownerCalls{0};
  mutable std::atomic_int preparationCalls{0};
  mutable std::atomic_int readbackCalls{0};
  app::FileCommitTarget resolveFileTarget(const QString& path) const override {
    observe();
    return test::application::memoryFileTarget(path);
  }
  std::string driveLetterForPath(const QString& path) const override {
    observe();
    return path.left(2).toUpper().toStdString();
  }
  std::optional<app::CommitNode> inspect(const app::CommitNode&) const override { throw std::logic_error("Unexpected staging inspection"); }
  bool exists(const app::CommitNode&) const override { throw std::logic_error("Unexpected staging existence read"); }
  QString enumerateChildren(const app::CommitNode&, std::stop_token, const app::CommitNodeVisitor&) const override {
    throw std::logic_error("Unexpected staging traversal");
  }

 private:
  void observe() const {
    if (!watching) return;
    // A regression must fail an assertion rather than block the test's owner thread.
    if (std::this_thread::get_id() == m_owner) {
      ++ownerCalls;
      return;
    }
    if (replaced) {
      ++readbackCalls;
      if (m_blockReadback.exchange(false)) readbackGate->wait({}, false);
    } else {
      ++preparationCalls;
      if (m_blockPreparation.exchange(false)) preparationGate->wait({}, false);
    }
  }
  const std::thread::id m_owner = std::this_thread::get_id();
  mutable std::atomic_bool m_blockPreparation{true};
  mutable std::atomic_bool m_blockReadback{true};
};

class ApplyStagingStore final : public app::FileStagingStore {
 public:
  explicit ApplyStagingStore(std::shared_ptr<ApplyStagingSource> source) : m_source(std::move(source)) {}
  QList<app::FileStagingEntry> entries;
  std::atomic_int writes{0};
  QList<app::FileStagingEntry> load() const override { return entries; }
  void replace(const QList<app::FileStagingEntry>& replacement) override {
    entries = replacement;
    // Persisted data does not contain the editing session's host observations.
    for (auto& entry : entries) entry.fileTarget.reset();
    ++writes;
    m_source->replaced = true;
  }

 private:
  std::shared_ptr<ApplyStagingSource> m_source;
};

QStringList logRecords(const char level) {
  QStringList result;
  const auto marker = std::string(" ") + level + ' ';
  for (const auto& line : recentLogLines())
    if (line.find(marker) < line.find(']')) result.append(QString::fromStdString(line));
  return result;
}
}  // namespace
class ConfigurationAsyncTests final : public QObject {
  Q_OBJECT
 private slots:
  void stagingApplyPreparesAndProjectsItsReceiptOnTheWorker() {
    auto source = std::make_shared<ApplyStagingSource>();
    auto store = std::make_shared<ApplyStagingStore>(source);
    const app::FileStagingEntry original{app::FileStagingKind::File, QStringLiteral("C:\\Data\\original.bin")};
    const app::FileStagingEntry added{app::FileStagingKind::File, QStringLiteral("C:\\Data\\added.bin")};
    store->entries = {original};
    auto draft = std::make_shared<app::FileStagingDraft>(store, source);
    static_cast<void>(draft->load());
    draft->replace({original, added});
    QVERIFY(draft->changes());
    auto snapshot = uwf::simulation::application::editableSnapshot();
    snapshot.current.registryExclusions = snapshot.next.registryExclusions = {std::string(app::kFileStagingRegistryRoot)};
    uwf::simulation::FakeUwfBackend::State backendState;
    backendState.current.registryExclusions = backendState.next.registryExclusions = snapshot.current.registryExclusions;
    auto system = uwf::simulation::makeSimulatedUwf(std::make_shared<uwf::simulation::FakeUwfBackend>(std::move(backendState)));
    auto actions = std::make_shared<app::ConfigurationExecutor>(app::uwfConfigurationRepository(system, draft));
    presentation::ApplyPlanViewModel model(app::planConfiguration({}, snapshot, draft->changes()), actions);
    QVERIFY2(model.canApply(), qPrintable(model.warning()));
    QSignalSpy results(&model, &presentation::ApplyPlanViewModel::resultChanged);
    const auto unblock = qScopeGuard([&] {
      source->preparationGate->release();
      source->readbackGate->release();
      QThreadPool::globalInstance()->waitForDone(2000);
    });
    source->watching = true;
    model.apply();
    QCOMPARE(source->ownerCalls.load(), 0);
    QTRY_COMPARE(source->preparationGate->started.load(), 1);
    QVERIFY(model.applying());
    QCOMPARE(store->writes.load(), 0);
    bool preparationHeartbeat = false;
    QTimer::singleShot(0, &model, [&] { preparationHeartbeat = true; });
    QTRY_VERIFY(preparationHeartbeat);
    QCOMPARE(source->preparationGate->finished.load(), 0);

    source->preparationGate->release();
    QTRY_COMPARE(source->readbackGate->started.load(), 1);
    QCOMPARE(store->writes.load(), 1);
    QVERIFY(model.applying());
    QCOMPARE(results.count(), 0);
    bool readbackHeartbeat = false;
    QTimer::singleShot(0, &model, [&] { readbackHeartbeat = true; });
    QTRY_VERIFY(readbackHeartbeat);
    QCOMPARE(source->readbackGate->finished.load(), 0);
    source->readbackGate->release();
    QTRY_COMPARE(results.count(), 1);
    QVERIFY2(!model.resultFailed(), qPrintable(model.resultText()));
    QVERIFY(!model.applying());
    QVERIFY(model.result().staging());
    QVERIFY(model.result().staging()->attempted);
    QVERIFY(!draft->changes());
    const auto baseline = draft->baseline();
    QCOMPARE(baseline.size(), qsizetype{2});
    for (const auto& entry : baseline) QVERIFY(entry.fileTarget);
    QCOMPARE(source->ownerCalls.load(), 0);
    QVERIFY(source->preparationCalls.load() > 0);
    QVERIFY(source->readbackCalls.load() > 0);
  }
  void aFailedInitialReadDisablesWritesUntilARealSnapshotIsLoaded() {
    StateSource source;
    source.next = [](std::stop_token) -> app::ApplicationState { throw std::runtime_error("Temporarily offline"); };
    presentation::MainWindowViewModel model(source, {.totalRamMb = 16384, .systemDrive = QStringLiteral("C:")});
    QSignalSpy failures(&model, &presentation::MainWindowViewModel::refreshFailed);
    model.refresh();
    QTRY_COMPARE(failures.count(), 1);
    QVERIFY(model.workspaceDiagnostic().has_value());
    QCOMPARE(*model.workspaceDiagnostic(), QStringLiteral("Temporarily offline"));
    QVERIFY(!model.state().hasCommittedState());
    QVERIFY(!model.configurationWritesAllowed());
    QVERIFY(!model.configuration()->global()->controlsEnabled());
    auto snapshot = uwf::simulation::application::editableSnapshot();
    QVERIFY(snapshot.current.filter.enabled);
    source.next = [snapshot](std::stop_token) { return app::ApplicationState{{}, snapshot, {}}; };
    model.refresh();
    QTRY_VERIFY(!model.refreshing());
    QVERIFY(model.state().hasCommittedState());
    QVERIFY(model.state().snapshot().current.filter.enabled);
    QVERIFY(model.configurationWritesAllowed());
    QVERIFY(!model.workspaceDiagnostic());
  }
  void failedReadDiagnosticsSurviveInteractionChangesUntilAReadSucceeds_data() {
    QTest::addColumn<bool>("initialRead");
    QTest::addColumn<bool>("emptyError");
    QTest::newRow("initial-failure") << true << false;
    QTest::newRow("retained-snapshot") << false << false;
    QTest::newRow("initial-empty-error") << true << true;
    QTest::newRow("retained-snapshot-empty-error") << false << true;
  }
  void failedReadDiagnosticsSurviveInteractionChangesUntilAReadSucceeds() {
    QFETCH(bool, initialRead);
    QFETCH(bool, emptyError);
    StateSource source;
    const auto snapshot = uwf::simulation::application::editableSnapshot();
    const auto successfulRead = [snapshot](std::stop_token) { return app::ApplicationState{{}, snapshot, {}}; };
    source.next = successfulRead;
    presentation::MainWindowViewModel model(source, {.totalRamMb = 16384, .systemDrive = QStringLiteral("C:")});
    if (!initialRead) {
      model.refresh();
      QTRY_VERIFY(!model.refreshing());
      QVERIFY(model.state().hasCommittedState());
      QVERIFY(!model.workspaceDiagnostic());
    }
    bool terminalAvailabilityObserved = false;
    bool failureObserved = false;
    const auto availabilityConnection = connect(&model, &presentation::MainWindowViewModel::interactionAvailabilityChanged, &model, [&] {
      if (model.refreshing()) return;
      terminalAvailabilityObserved = true;
      QVERIFY(model.workspaceDiagnostic());
      QVERIFY(!model.workspaceDiagnostic()->isEmpty());
    });
    connect(&model, &presentation::MainWindowViewModel::refreshFailed, &model, [&] {
      failureObserved = true;
      QVERIFY(model.workspaceDiagnostic());
      QVERIFY(!model.workspaceDiagnostic()->isEmpty());
    });
    source.next = [emptyError](std::stop_token) -> app::ApplicationState { throw std::runtime_error(emptyError ? "" : "Provider temporarily unavailable"); };
    model.refresh();
    QTRY_VERIFY(failureObserved);
    QVERIFY(terminalAvailabilityObserved);
    QCOMPARE(model.state().hasCommittedState(), !initialRead);
    const auto diagnostic = model.workspaceDiagnostic();
    QVERIFY(diagnostic && !diagnostic->isEmpty());
    if (!emptyError) QCOMPARE(*diagnostic, QStringLiteral("Provider temporarily unavailable"));
    // Busy-state changes and retranslation must preserve the last read failure.
    model.setExternalOperationActive(true);
    QCOMPARE(model.workspaceDiagnostic(), diagnostic);
    model.setExternalOperationActive(false);
    QCOMPARE(model.workspaceDiagnostic(), diagnostic);
    model.retranslate();
    QCOMPARE(model.workspaceDiagnostic(), diagnostic);
    disconnect(availabilityConnection);
    auto gate = std::make_shared<test::WorkerGate>();
    const auto unblock = qScopeGuard([&] {
      gate->release();
      QThreadPool::globalInstance()->waitForDone(2000);
    });
    source.next = [successfulRead, gate](std::stop_token stop) {
      gate->wait(stop, false);
      return successfulRead(stop);
    };
    bool recoveryObserved = false;
    connect(&model, &presentation::MainWindowViewModel::stateCommitted, &model, [&] {
      recoveryObserved = true;
      QVERIFY(!model.workspaceDiagnostic());
    });
    model.refresh();
    QTRY_COMPARE(gate->started.load(), 1);
    QCOMPARE(model.workspaceDiagnostic(), diagnostic);
    gate->release();
    QTRY_VERIFY(recoveryObserved);
    QVERIFY(!model.workspaceDiagnostic());
  }
  void aCompletedUnavailableSnapshotStillPublishesADiagnostic_data() {
    QTest::addColumn<QString>("reason");
    QTest::newRow("provider-reason") << QStringLiteral("UWF is not registered");
    QTest::newRow("default-reason") << QString{};
  }
  void aCompletedUnavailableSnapshotStillPublishesADiagnostic() {
    QFETCH(QString, reason);
    StateSource source;
    source.next = [reason](std::stop_token) {
      app::ApplicationState state;
      state.snapshot.unavailableReason = reason.toStdString();
      return state;
    };
    presentation::MainWindowViewModel model(source);
    bool committed = false;
    connect(&model, &presentation::MainWindowViewModel::stateCommitted, &model, [&] {
      committed = true;
      QVERIFY(model.workspaceDiagnostic());
      QVERIFY(!model.workspaceDiagnostic()->isEmpty());
      if (!reason.isEmpty()) QCOMPARE(*model.workspaceDiagnostic(), reason);
    });
    model.refresh();
    QTRY_VERIFY(committed);
    QVERIFY(model.state().hasCommittedState());
    QVERIFY(!model.state().snapshot().uwfAvailable);
    QVERIFY(model.workspaceDiagnostic());
  }
  void exceptionalApplyBoundariesLogOnce_data() {
    QTest::addColumn<bool>("prepare");
    QTest::addColumn<int>("kind");
    QTest::addColumn<char>("level");
    QTest::newRow("prepare-standard") << true << 0 << 'E';
    QTest::newRow("worker-standard") << false << 0 << 'E';
    QTest::newRow("prepare-non-standard") << true << 1 << 'E';
    QTest::newRow("worker-non-standard") << false << 1 << 'E';
    QTest::newRow("prepare-policy-blocked") << true << 2 << 'W';
    QTest::newRow("worker-canceled") << false << 3 << 'I';
    QTest::newRow("worker-structured-diagnostic") << false << 4 << 'E';
  }
  void exceptionalApplyBoundariesLogOnce() {
    QFETCH(bool, prepare);
    QFETCH(int, kind);
    QFETCH(char, level);
    const std::string detail = "原始失败详情\n保留完整 UTF-8 第二行";
    const std::string response = "<SyncML>只应记录到日志的原始响应</SyncML>";
    const std::string extended = "COM extended error\n完整原始信息";
    std::exception_ptr failure;
    if (kind == 0)
      failure = std::make_exception_ptr(std::runtime_error(detail));
    else if (kind == 1)
      failure = std::make_exception_ptr(42);
    else if (kind == 2)
      failure = std::make_exception_ptr(
          app::OverlayPolicyError({.origin = app::OverlayPolicyFailureOrigin::Policy, .kind = app::OperationFailureKind::InvalidArgument, .message = detail}));
    else if (kind == 3)
      failure = std::make_exception_ptr(app::OperationError(std::make_error_code(std::errc::operation_canceled), detail));
    else
      failure =
          std::make_exception_ptr(app::OverlayPolicyError({.origin = app::OverlayPolicyFailureOrigin::Provider,
                                                           .kind = app::OperationFailureKind::AccessDenied,
                                                           .node = app::OverlayProperty::NextOverlayFlags,
                                                           .operation = "Replace",
                                                           .message = detail,
                                                           .diagnostics = "backend=CSP transport=0x80004005 provider=0x80070005\n" + response + "\n" + extended,
                                                           .effect = app::WriteEffect::Uncertain}));
    auto actions = std::make_shared<Actions>();
    actions->gate = std::make_shared<test::WorkerGate>();
    actions->gate->release();
    if (prepare)
      actions->prepareFailure = failure;
    else
      actions->workerFailure = failure;
    core::PendingChanges changes;
    changes.setFilterEnabled = true;
    presentation::ApplyPlanViewModel model(app::planConfiguration(changes, {}), actions);
    QSignalSpy results(&model, &presentation::ApplyPlanViewModel::resultChanged);
    clearLogLines();
    model.apply();
    QTRY_COMPARE(results.count(), 1);
    QCOMPARE(logRecords(level).size(), 1);
    QCOMPARE(logRecords('E').size(), level == 'E' ? 1 : 0);
    const auto records = logRecords(level);
    const auto& record = records.front();
    QVERIFY(record.contains(prepare ? QStringLiteral("context=prepare") : QStringLiteral("context=worker")));
    QVERIFY(record.contains(kind == 1 ? QStringLiteral("error=non-standard-exception") : QString::fromStdString(detail)));
    if (level == 'W') {
      QVERIFY(record.contains(QStringLiteral("apply blocked")));
      QVERIFY(!record.contains(QStringLiteral("apply failed")));
    }
    if (kind == 4) {
      QVERIFY(record.contains(QStringLiteral("transport=0x80004005")));
      QVERIFY(record.contains(QStringLiteral("provider=0x80070005")));
      QVERIFY(record.contains(QString::fromStdString(response)));
      QVERIFY(record.contains(QString::fromStdString(extended)));
      QVERIFY(!model.resultText().contains(QString::fromStdString(response)));
      QVERIFY(!model.resultText().contains(QString::fromStdString(extended)));
    }
  }
  void returnedFailureDoesNotRepeatItsOwnersError() {
    auto actions = std::make_shared<ResultActions>();
    actions->result.steps.push_back({"Owned failure", app::ConfigurationStepOutcome::ExecutionFailed});
    actions->logFailure = true;
    core::PendingChanges changes;
    changes.setFilterEnabled = true;
    presentation::ApplyPlanViewModel model(app::planConfiguration(changes, {}), actions);
    QSignalSpy results(&model, &presentation::ApplyPlanViewModel::resultChanged);
    clearLogLines();
    model.apply();
    QTRY_COMPARE(results.count(), 1);
    QVERIFY(model.resultFailed());
    QCOMPARE(logRecords('E').size(), 1);
    QVERIFY(logRecords('E').constFirst().contains(QStringLiteral("test-backend")));
  }
  void applyResultsDescribeTheOutcomeAndRestartAvailability_data() {
    QTest::addColumn<int>("failures");
    QTest::addColumn<bool>("written");
    QTest::addColumn<bool>("reconciliationRequired");
    QTest::addColumn<bool>("failed");
    QTest::addColumn<bool>("restart");
    QTest::addColumn<QString>("description");
    QTest::newRow("all-applied") << 0 << true << true << false << true
                                 << QStringLiteral("The configuration has been written to the system.\nTakes effect after restart");
    QTest::newRow("partially-applied") << 1 << true << true << true << true
                                       << QStringLiteral(
                                              "Some changes may already have been written. The system state refreshes automatically; reopen Review and apply to retry remaining changes.");
    QTest::newRow("none-applied") << 1 << false << false << true << false << QStringLiteral("No configuration changes were written. You can retry.");
    QTest::newRow("write-uncertain") << 1 << false << true << true << false
                                     << QStringLiteral(
                                            "Some changes may already have been written. The system state refreshes automatically; reopen Review and apply to retry remaining changes.");
    QTest::newRow("no-write-needed") << 0 << false << false << false << false << QStringLiteral("No configuration changes were needed.");
    QTest::newRow("no-write-needed-with-refresh") << 0 << false << true << false << false << QStringLiteral("No configuration changes were needed.");
  }
  void applyResultsDescribeTheOutcomeAndRestartAvailability() {
    QFETCH(int, failures);
    QFETCH(bool, written);
    QFETCH(bool, reconciliationRequired);
    QFETCH(bool, failed);
    QFETCH(bool, restart);
    QFETCH(QString, description);
    auto actions = std::make_shared<ResultActions>();
    if (written)
      actions->result.steps.push_back({"Filter", app::ConfigurationStepOutcome::Succeeded, app::WriteEffect::Confirmed,
                                       app::ConfigurationOperation{app::ConfigurationOperationKind::Filter, {}}});
    if (failures)
      actions->result.steps.push_back(
          {"Threshold failed", app::ConfigurationStepOutcome::Failed, !written && reconciliationRequired ? app::WriteEffect::Uncertain : app::WriteEffect::None,
           app::ConfigurationOperation{written ? app::ConfigurationOperationKind::WarningThreshold : app::ConfigurationOperationKind::Filter, {}}});
    if (!written && !failures)
      actions->result.steps.push_back({"Filter unchanged", app::ConfigurationStepOutcome::Succeeded, app::WriteEffect::None,
                                       app::ConfigurationOperation{app::ConfigurationOperationKind::Filter, {}}, reconciliationRequired});
    core::PendingChanges changes;
    changes.setFilterEnabled = true;
    if (written && failures) changes.setOverlay.warningThresholdMb = 1024;
    presentation::ApplyPlanViewModel model(app::planConfiguration(changes, {}), actions);
    QSignalSpy results(&model, &presentation::ApplyPlanViewModel::resultChanged);
    model.apply();
    QTRY_COMPARE(results.count(), 1);
    QCOMPARE(model.resultFailed(), failed);
    QCOMPARE(model.canRestart(), restart);
    QCOMPARE(model.resultHeading(), failed ? QStringLiteral("Some changes could not be applied") : QStringLiteral("Configuration applied"));
    QCOMPARE(model.resultDescription(), description);
  }
  void applySessionOwnsAllInteractionGates_data() {
    QTest::addColumn<int>("outcome");
    QTest::addColumn<bool>("reconciliationReadFails");
    for (int outcome = 0; outcome < 4; ++outcome) {
      QTest::newRow(qUtf8Printable(QStringLiteral("outcome-%1").arg(outcome))) << outcome << false;
      if (outcome == 0 || outcome == 2) QTest::newRow(qUtf8Printable(QStringLiteral("outcome-%1-read-fails").arg(outcome))) << outcome << true;
    }
  }
  void applySessionOwnsAllInteractionGates() {
    QFETCH(int, outcome);
    QFETCH(bool, reconciliationReadFails);
    auto gate = std::make_shared<test::WorkerGate>();
    const auto unblock = qScopeGuard([&] {
      gate->release();
      QThreadPool::globalInstance()->waitForDone(2000);
    });
    test::application::MutableApplicationStateSource source;
    source.snapshot = uwf::simulation::application::editableSnapshot();
    presentation::MainWindowViewModel owner(source, {.totalRamMb = 16384, .systemDrive = QStringLiteral("C:")});
    owner.refresh();
    QTRY_VERIFY(!owner.refreshing());
    QVERIFY(owner.configurationWritesAllowed());
    QSignalSpy reconciled(&owner, &presentation::MainWindowViewModel::stateCommitted);
    QSignalSpy reconciliationFailed(&owner, &presentation::MainWindowViewModel::refreshFailed);
    core::PendingChanges changes;
    changes.setFilterEnabled = false;
    auto actions = std::make_shared<Actions>();
    actions->gate = gate;
    actions->outcome = outcome;
    auto plan = std::make_shared<presentation::ApplyPlanViewModel>(app::planConfiguration(changes, source.snapshot), actions);
    owner.trackApplyPlan(plan);
    owner.setExternalOperationActive(true);
    QVERIFY(!plan->canApply());
    plan->apply();
    QCOMPARE(actions->prepares, 0);
    owner.setExternalOperationActive(false);
    QVERIFY(plan->canApply());
    bool busyObserved = false;
    bool resultObserved = false;
    QSignalSpy availability(plan.get(), &presentation::ApplyPlanViewModel::availabilityChanged);
    connect(&owner, &presentation::MainWindowViewModel::configurationApplyingChanged, &owner, [&](bool applying) {
      if (!applying) return;
      busyObserved = true;
      QVERIFY(!owner.exitAllowed());
      QVERIFY(!owner.powerActionsAllowed());
      QVERIFY(!owner.configurationWritesAllowed());
      QVERIFY(!owner.configuration()->global()->controlsEnabled());
      QVERIFY(!owner.discardPendingChanges());
      owner.refresh();
      QVERIFY(!owner.refreshing());
      plan->apply();  // Reentrant input cannot prepare a second write.
    });
    connect(plan.get(), &presentation::ApplyPlanViewModel::resultChanged, &owner, [&] {
      resultObserved = true;
      QCOMPARE(availability.count(), 2);
      QCOMPARE(owner.state().reconciliationRequired(), outcome == 0 || outcome == 2);
      QCOMPARE(owner.configuration()->global()->controlsEnabled(), owner.configurationWritesAllowed());
      if (outcome == 3) QVERIFY(plan->canApply());
    });
    if (reconciliationReadFails) source.failure = QStringLiteral("reconciliation read failed");
    plan->apply();
    QVERIFY(busyObserved);
    QCOMPARE(availability.count(), outcome == 3 ? 2 : 1);
    QCOMPARE(actions->prepares, 1);
    if (outcome != 3) {
      QTRY_COMPARE(gate->started.load(), 1);
      QVERIFY(owner.applyingConfiguration());
      QVERIFY(!resultObserved);
      gate->release();
    }
    QTRY_VERIFY(resultObserved);
    if (outcome == 0 || outcome == 2) {
      // Reconciliation is queued; wait for its terminal signal before checking idle state.
      QTRY_COMPARE(reconciled.count() + reconciliationFailed.count(), 1);
      QCOMPARE(reconciliationFailed.count(), reconciliationReadFails ? 1 : 0);
      QCOMPARE(source.reads, 2);
    }
    QTRY_VERIFY(!owner.refreshing());
    QVERIFY(!owner.applyingConfiguration());
    QVERIFY(owner.exitAllowed());
    QCOMPARE(owner.powerActionsAllowed(), !reconciliationReadFails);
    QCOMPARE(owner.configurationWritesAllowed(), !reconciliationReadFails);
    if (reconciliationReadFails) {
      QVERIFY(!plan->canApply());
      plan->apply();
      QCOMPARE(actions->prepares, 1);
    }
    QCOMPARE(actions->completions, 1);
    QCOMPARE(source.reads, outcome == 0 || outcome == 2 ? 2 : 1);
  }
  void readsAndWritesKeepTheEventLoopResponsive_data() {
    QTest::addColumn<int>("operation");
    QTest::addColumn<bool>("destroy");
    for (int operation = 0; operation < 3; ++operation)
      for (const bool destroy : {false, true})
        QTest::newRow(qPrintable(QStringLiteral("operation-%1-destroy-%2").arg(operation).arg(destroy))) << operation << destroy;
  }
  void readsAndWritesKeepTheEventLoopResponsive() {
    QFETCH(int, operation);
    QFETCH(bool, destroy);
    auto gate = std::make_shared<test::WorkerGate>();
    const auto unblock = qScopeGuard([&] {
      gate->release();
      QThreadPool::globalInstance()->waitForDone(2000);
    });
    StateSource source;
    source.next = [gate](std::stop_token) {
      gate->wait({}, false);
      return app::ApplicationState{};
    };
    std::unique_ptr<QObject> model;
    std::function<void()> start;
    int delivered = 0;
    bool wrongThread = false;
    const auto completed = [&] {
      ++delivered;
      wrongThread |= QThread::currentThread() != thread();
    };
    if (operation == 0) {
      auto value = std::make_unique<presentation::MainWindowViewModel>(source);
      connect(value.get(), &presentation::MainWindowViewModel::stateCommitted, this, completed, Qt::DirectConnection);
      start = [target = value.get()] { target->refresh(); };
      model = std::move(value);
    } else if (operation == 1) {
      auto reader = std::make_shared<UsageSource>();
      reader->gate = gate;
      auto value = std::make_unique<presentation::OverlayViewModel>(reader);
      core::UwfSnapshot snapshot;
      snapshot.uwfAvailable = true;
      value->applySnapshot(snapshot);
      connect(value.get(), &presentation::OverlayViewModel::usageChanged, this, completed, Qt::DirectConnection);
      start = [target = value.get()] { target->refreshUsage(); };
      model = std::move(value);
    } else {
      auto actions = std::make_shared<Actions>();
      actions->gate = gate;
      core::PendingChanges changes;
      changes.setFilterEnabled = true;
      auto value = std::make_unique<presentation::ApplyPlanViewModel>(app::planConfiguration(changes, core::UwfSnapshot{}), actions);
      connect(value.get(), &presentation::ApplyPlanViewModel::resultChanged, this, completed, Qt::DirectConnection);
      start = [target = value.get()] {
        target->apply();
        target->apply();
      };
      model = std::move(value);
    }
    start();
    QTRY_COMPARE(gate->started.load(), 1);
    bool heartbeat = false;
    QTimer::singleShot(0, this, [&] { heartbeat = true; });
    QTRY_VERIFY(heartbeat);
    QCOMPARE(gate->finished.load(), 0);
    if (destroy) {
      QElapsedTimer elapsed;
      elapsed.start();
      model.reset();
      QVERIFY(elapsed.elapsed() < 100);
    }
    gate->release();
    QTRY_COMPARE(gate->finished.load(), 1);
    if (destroy) {
      QCoreApplication::sendPostedEvents();
      QCOMPARE(delivered, 0);
    } else if (operation != 1)
      QTRY_COMPARE(delivered, 1);
    QVERIFY(!wrongThread);
  }
  void supersededStateCannotReplaceTheLatestSnapshot() {
    auto gate = std::make_shared<test::WorkerGate>();
    const auto unblock = qScopeGuard([&] {
      gate->release();
      QThreadPool::globalInstance()->waitForDone(2000);
    });
    StateSource source;
    source.next = [gate](std::stop_token) {
      gate->wait({}, false);
      return app::ApplicationState{};
    };
    presentation::MainWindowViewModel model(source);
    QSignalSpy committed(&model, &presentation::MainWindowViewModel::stateCommitted);
    model.refresh();
    QTRY_COMPARE(gate->started.load(), 1);
    source.next = [](std::stop_token) {
      app::ApplicationState state;
      state.snapshot.uwfAvailable = true;
      return state;
    };
    model.refresh();
    QTRY_COMPARE(committed.size(), 1);
    QVERIFY(model.state().snapshot().uwfAvailable);
    gate->release();
    QTRY_COMPARE(gate->finished.load(), 1);
    QCoreApplication::sendPostedEvents();
    QCOMPARE(committed.size(), 1);
    QVERIFY(model.state().snapshot().uwfAvailable);
  }
  void asyncImportEvaluatesLargeBatchOffUiThreadAndHonorsCancellation() {
    const auto uiThread = QThread::currentThread();
    auto gate = std::make_shared<test::WorkerGate>();
    std::atomic_int resolverCalls{0};
    std::atomic_bool resolvedOffUiThread{false};
    const auto unblock = qScopeGuard([&] {
      gate->release();
      QThreadPool::globalInstance()->waitForDone(2000);
    });
    app::ConfigurationEditSession session(16384, QStringLiteral("C:"), [&](const std::string& path) {
      if (resolverCalls.fetch_add(1) == 0) {
        resolvedOffUiThread.store(QThread::currentThread() != uiThread);
        gate->wait({}, false);
      }
      return path.size() >= 2 && path[1] == ':' ? path.substr(0, 2) : std::string{};
    });
    const core::VolumeInfo volume{"C:", "Volume{11111111-2222-3333-4444-555555555555}", "NTFS", "System", 0, 0, core::VolumeSupport::Supported};
    const auto volumeEditor = session.editVolume(volume, true);
    auto snapshot = uwf::simulation::application::editableSnapshot();
    snapshot.current.filter.enabled = false;
    snapshot.next.filter.enabled = false;
    snapshot.current.volumes = {{volume.volumeName, "C:", true, core::VolumeBinding::DriveLetter, std::string("C:")}};
    snapshot.next = snapshot.current;
    session.resetSnapshot(snapshot);
    volumeEditor->applySnapshot(snapshot);

    QString script;
    script.reserve(80000);
    script += QStringLiteral("uwfmgr file add-exclusion C:\\Batch\\Entry0\n");
    for (int i = 1; i < 1500; ++i) script += QStringLiteral("uwfmgr registry add-exclusion HKLM\\SOFTWARE\\Batch\\Key%1\n").arg(i);

    // 1. Destroying ImportViewModel while worker is running cancels cleanly without mutating live session.
    {
      auto canceled = std::make_unique<presentation::ImportViewModel>();
      canceled->setImportSource([&] { return session.prepareImport(); });
      canceled->importText(script);
      QTRY_COMPARE(gate->started.load(), 1);
      bool heartbeat = false;
      QTimer::singleShot(0, this, [&] { heartbeat = true; });
      QTRY_VERIFY(heartbeat);
      QVERIFY(resolvedOffUiThread.load());
      canceled.reset();
      gate->release();
      QThreadPool::globalInstance()->waitForDone(2000);
      QCoreApplication::sendPostedEvents();
      QVERIFY(session.pendingChanges().addFileExclusions.empty());
      QVERIFY(session.pendingChanges().addRegistryExclusions.empty());
    }

    // 2. Full 1,500-command async batch resolves drive paths off the UI thread and commits atomically with one pendingChanged.
    gate = std::make_shared<test::WorkerGate>();
    resolverCalls.store(0);
    resolvedOffUiThread.store(false);
    presentation::ImportViewModel model;
    model.setImportSource([&] { return session.prepareImport(); });
    QSignalSpy pending(&session, &app::ConfigurationEditSession::pendingChanged);
    QSignalSpy reports(&model, &presentation::ImportViewModel::reportAppended);
    model.importText(script);
    QTRY_COMPARE(gate->started.load(), 1);
    bool heartbeat = false;
    QTimer::singleShot(0, this, [&] { heartbeat = true; });
    QTRY_VERIFY(heartbeat);
    QVERIFY(resolvedOffUiThread.load());
    QVERIFY(session.pendingChanges().addRegistryExclusions.empty());
    // Flipping live commitEnabled while import evaluates off-thread must not be clobbered on commit.
    volumeEditor->files()->setCommitEnabled(true);
    gate->release();
    QTRY_COMPARE(reports.count(), 1);
    QCOMPARE(model.totals().success, 1500);
    QCOMPARE(model.totals().failed, 0);
    QCOMPARE(pending.count(), 1);
    QVERIFY(volumeEditor->files()->commitEnabled());
    QCOMPARE(volumeEditor->files()->pendingAdded(), QStringList{QStringLiteral("C:\\Batch\\Entry0")});
    QCOMPARE(session.registryEditor()->pendingAdded().size(), qsizetype{1499});
  }
  void importAvailabilityNotifiesAfterTotalsUpdateAndOnAppendReport() {
    auto env = uwf::simulation::application::editableSnapshot();
    env.current.filter.enabled = false;
    env.next.filter.enabled = false;
    app::ConfigurationEditSession session(16384, QStringLiteral("C:"));
    const core::VolumeInfo volume{"C:", "Volume{11111111-2222-3333-4444-555555555555}", "NTFS", "System", 0, 0, core::VolumeSupport::Supported};
    session.editVolume(volume, true);
    session.resetSnapshot(env);

    presentation::ImportViewModel model;
    model.setImportSource([&] { return session.prepareImport(); });
    QList<bool> reviewStatesOnAvailability;
    connect(&model, &presentation::ImportViewModel::availabilityChanged, this, [&] { reviewStatesOnAvailability.append(model.canReview()); });
    model.importText(QStringLiteral("uwfmgr registry add-exclusion HKLM\\SOFTWARE\\AvailCheck\n"));
    QTRY_COMPARE(reviewStatesOnAvailability.size(), 2);
    QCOMPARE(reviewStatesOnAvailability[0], false);
    QCOMPARE(reviewStatesOnAvailability[1], true);

    presentation::ImportViewModel appended;
    QSignalSpy availability(&appended, &presentation::ImportViewModel::availabilityChanged);
    QVERIFY(!appended.canReview());
    appended.appendReport({app::ImportResult{app::ImportResult::Status::Success, 1, QStringLiteral("uwfmgr filter enable"), QStringLiteral("ok")}});
    QCOMPARE(availability.count(), 1);
    QVERIFY(appended.canReview());
  }
  void reentrantResetSnapshotCopiesUsageByValue() {
    presentation::ConfigurationViewModel model(16384, {}, QStringLiteral("C:"));
    const auto first = uwf::simulation::application::editableSnapshot();
    auto second = first;
    second.next.filter.enabled = false;
    bool triggered = false;
    const std::string expectedError = "Queued usage error string long enough to allocate on heap cleanly";
    connect(model.global().get(), &presentation::GlobalConfigurationViewModel::stateChanged, this, [&] {
      if (std::exchange(triggered, true)) return;
      // Pass a temporary SnapshotUsage that destructs immediately when resetSnapshot enqueues.
      model.resetSnapshot(second, {}, app::ConfigurationEditSession::SnapshotMode::Discard,
                          presentation::ConfigurationSnapshotUsage{.project = true, .sampled = false, .error = expectedError});
    });
    model.resetSnapshot(first, {}, app::ConfigurationEditSession::SnapshotMode::Discard,
                        presentation::ConfigurationSnapshotUsage{.project = true, .sampled = true, .error = std::nullopt});
    QVERIFY(triggered);
    const auto usage = model.global()->usage();
    QVERIFY(usage.stale);
    QVERIFY2(usage.freshnessText.contains(QString::fromStdString(expectedError)), qPrintable(usage.freshnessText));
  }
  void largeBatchImportPrechecksStagingConflictsOffUiThread() {
    const core::VolumeInfo volume{"C:", uwf::simulation::application::fixtureVolumeCName, "NTFS", "System", 0, 0, core::VolumeSupport::Supported};
    const auto volumeId = compat::normalizeVolumeId(volume.volumeName);
    auto gate = std::make_shared<test::WorkerGate>();
    const auto unblock = qScopeGuard([&] {
      gate->release();
      QThreadPool::globalInstance()->waitForDone(3000);
    });
    const auto uiThread = QThread::currentThread();
    std::atomic<bool> resolvedOffUiThread{false};
    app::ConfigurationEditSession session(16384, QStringLiteral("C:"), [&, uiThread](const std::string& path) -> std::string {
      if (QThread::currentThread() != uiThread) resolvedOffUiThread.store(true);
      if (path.find("Entry0") != std::string::npos) gate->wait({}, false);
      return "C:";
    });
    const auto volumeEditor = session.editVolume(volume, true);
    auto snapshot = uwf::simulation::application::editableSnapshot();
    snapshot.current.filter.enabled = false;
    snapshot.next.filter.enabled = false;
    snapshot.current.volumes = {{volume.volumeName, "C:", true, core::VolumeBinding::DriveLetter, std::string("C:")}};
    snapshot.next = snapshot.current;
    session.resetSnapshot(snapshot);
    volumeEditor->applySnapshot(snapshot);

    QList<app::FileStagingEntry> staged;
    staged.reserve(1000);
    for (int i = 0; i < 999; ++i) {
      const QString rel = QStringLiteral("\\Staged\\Item%1.dat").arg(i);
      staged.append({app::FileStagingKind::File, QStringLiteral("C:") + rel, app::FileCommitTarget{volumeId, rel}});
    }
    staged.append({app::FileStagingKind::Directory, QStringLiteral("C:\\Batch\\Overlap"), app::FileCommitTarget{volumeId, QStringLiteral("\\Batch\\Overlap")}});
    volumeEditor->fileConflicts().setStagedEntries(staged);

    QString script;
    script.reserve(60000);
    for (int i = 0; i < 999; ++i) script += QStringLiteral("uwfmgr file add-exclusion C:\\Batch\\Entry%1\n").arg(i);
    script += QStringLiteral("uwfmgr file add-exclusion C:\\Batch\\Overlap\\nested.log\n");

    presentation::ImportViewModel model;
    model.setImportSource([&] { return session.prepareImport(); });
    QSignalSpy reports(&model, &presentation::ImportViewModel::reportAppended);
    model.importText(script);
    QTRY_COMPARE(gate->started.load(), 1);
    QVERIFY(resolvedOffUiThread.load());
    gate->release();
    QTRY_COMPARE(reports.count(), 1);
    QCOMPARE(model.totals().success, 999);
    QCOMPARE(model.totals().failed, 1);
    QCOMPARE(volumeEditor->files()->pendingAdded().size(), qsizetype{999});
  }
};
QTEST_GUILESS_MAIN(ConfigurationAsyncTests)
#include "ConfigurationAsyncTests.moc"
