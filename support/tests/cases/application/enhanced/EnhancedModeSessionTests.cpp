// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#include <QPointer>
#include <QSignalSpy>
#include <QTest>
#include <functional>
#include <stdexcept>
#include <string_view>
#include <utility>

#include "application/enhanced/contracts/EnhancedModeActions.h"
#include "application/enhanced/EnhancedModeSession.h"
#include "simulation/app/EnhancedMode.h"

namespace {
using namespace uwf::app;

class MemoryActions final : public EnhancedModeActions {
 public:
  EnhancedModeStatus current;
  bool readFails = false;
  std::function<void()> beforeRead;
  int reads = 0;
  void requestRefresh() override {
    ++reads;
    const auto read = beforeRead;
    if (read) read();
    if (readFails)
      emit refreshFailed(std::make_exception_ptr(std::runtime_error("SCM unavailable")));
    else
      emit statusChanged(current);
  }
  void setAgentState(const EnhancedModeAgentState state) override {
    if (current.agentState == state) return;
    current.agentState = state;
    emit agentConnectionStateChanged(state);
  }
  ChangeWork prepareChange(const EnhancedModeAction action, const QString&) override {
    auto next = current;
    switch (action) {
      case EnhancedModeAction::Disable: {
        auto& service = next.service ? *next.service : next.service.emplace();
        service.runtime.running = service.runtime.preshutdownAccepted = service.config.automaticStart = false;
        service.config.startupDisabled = true;
        next.state = next.serviceInstallationSatisfied() ? EnhancedModeState::Disabled : EnhancedModeState::RepairRequired;
        break;
      }
      case EnhancedModeAction::Remove:
        next = {};
        break;
      case EnhancedModeAction::Enable:
      case EnhancedModeAction::Start:
      case EnhancedModeAction::Repair:
        next = uwf::simulation::application::completeEnhancedModeStatus();
        break;
    }
    return [next] { return EnhancedModeChangeResult{next, {}}; };
  }
  void acceptChangeResult(EnhancedModeChangeResult& result) override {
    if (!result.status) return;
    result.status->agentState = current.agentState;
    current = *result.status;
    const QPointer guard(this);
    emit statusChanged(*result.status);
    if (guard) result.status = current;
  }
};

class CallbackAgent final : public EnhancedModeAgentConnection {
 public:
  std::function<void(std::string_view)> callback;
  bool connectOnStart = false;
  bool active = false;
  void notify(const std::string_view boundary) {
    const auto invoke = callback;
    if (invoke) invoke(boundary);
  }
  void start() override {
    active = true;
    const bool authenticate = connectOnStart;
    notify("start");
    if (authenticate) emit connectionStateChanged(true);
  }
  void stop() override {
    if (!active) return;
    active = false;
    notify("stop");
    emit connectionStateChanged(false);
  }
  bool running() const override { return active; }
  PreshutdownCommitControl preparePreshutdownControl() const override {
    const auto submit = [invoke = callback](const std::string_view event) {
      if (invoke) invoke(event);
      return PreshutdownControlResult::Acknowledged;
    };
    return {[submit] { return submit("mark-handled"); }, [submit] { return submit("mark-required"); }};
  }
};

class EnhancedModeSessionTests final : public QObject {
  Q_OBJECT
 private slots:
  void sessionBoundariesMayReleaseTheirOwner_data() {
    QTest::addColumn<QString>("boundary");
    QTest::addColumn<bool>("soleOwner");
    for (const auto* boundary : {"read", "connecting", "start", "connection", "stop", "unobserved", "mark-handled", "mark-required"})
      for (const bool soleOwner : {false, true})
        QTest::newRow(
            qUtf8Printable(QStringLiteral("%1/%2").arg(QString::fromLatin1(boundary), soleOwner ? QStringLiteral("sole") : QStringLiteral("shared"))))
            << QString::fromLatin1(boundary) << soleOwner;
  }
  void sessionBoundariesMayReleaseTheirOwner() {
    QFETCH(QString, boundary);
    QFETCH(bool, soleOwner);
    auto actions = std::make_unique<MemoryActions>();
    auto* source = actions.get();
    source->current = uwf::simulation::application::completeEnhancedModeStatus();
    auto agentOwner = std::make_shared<CallbackAgent>();
    QPointer agent(agentOwner.get());
    agent->connectOnStart = boundary == QStringLiteral("connection");
    auto session = std::make_unique<EnhancedModeSession>(std::move(actions), soleOwner ? std::move(agentOwner) : agentOwner);
    const auto controls = session->preshutdownControlSource();
    const bool initialized = boundary == QStringLiteral("stop") || boundary == QStringLiteral("unobserved") || boundary.startsWith(QStringLiteral("mark-"));
    if (initialized) session->requestRefresh();
    if (boundary == QStringLiteral("stop") || boundary == QStringLiteral("unobserved")) {
      const auto agentState = source->current.agentState;
      source->current = {};
      source->current.agentState = agentState;
    }
    const auto release = [&] { session.reset(); };
    if (boundary == QStringLiteral("read")) source->beforeRead = release;
    agent->callback = [&](const std::string_view observed) {
      if (observed == boundary.toStdString()) release();
    };
    connect(session.get(), &EnhancedModeSession::agentConnectionStateChanged, this, [&](const EnhancedModeAgentState state) {
      if ((boundary == QStringLiteral("connecting") && state == EnhancedModeAgentState::Connecting) ||
          (boundary == QStringLiteral("connection") && state == EnhancedModeAgentState::Connected) ||
          (boundary == QStringLiteral("unobserved") && state == EnhancedModeAgentState::Unobserved))
        release();
    });
    if (boundary == QStringLiteral("mark-handled"))
      QCOMPARE(controls().markHandled(), PreshutdownControlResult::Acknowledged);
    else if (boundary == QStringLiteral("mark-required"))
      QCOMPARE(controls().markRequired(), PreshutdownControlResult::Acknowledged);
    else
      session->requestRefresh();
    QVERIFY(!session);
    QVERIFY(!controls().markHandled);
    QVERIFY(!controls().markRequired);
    QCOMPARE(static_cast<bool>(agent), !soleOwner);
    if (agent) QVERIFY(!agent->active);
  }
  void reentrantObservationsSupersedeOlderWork_data() {
    QTest::addColumn<QString>("boundary");
    for (const auto* boundary : {"read", "connecting", "start", "stop"}) QTest::newRow(boundary) << QString::fromLatin1(boundary);
  }
  void reentrantObservationsSupersedeOlderWork() {
    QFETCH(QString, boundary);
    auto actions = std::make_unique<MemoryActions>();
    auto* source = actions.get();
    source->current = uwf::simulation::application::completeEnhancedModeStatus();
    auto agent = std::make_shared<CallbackAgent>();
    EnhancedModeSession session(std::move(actions), agent);
    if (boundary == QStringLiteral("stop")) {
      session.requestRefresh();
      source->current = {};
    }
    bool reentered = false;
    const bool expectedRunning = boundary == QStringLiteral("stop");
    const auto replace = [&] {
      if (std::exchange(reentered, true)) return;
      source->current = expectedRunning ? uwf::simulation::application::completeEnhancedModeStatus() : EnhancedModeStatus{};
      session.requestRefresh();
    };
    if (boundary == QStringLiteral("read")) source->beforeRead = replace;
    agent->callback = [&](const std::string_view observed) {
      if (observed == boundary.toStdString()) replace();
    };
    connect(&session, &EnhancedModeSession::agentConnectionStateChanged, this, [&](const EnhancedModeAgentState state) {
      if (boundary == QStringLiteral("connecting") && state == EnhancedModeAgentState::Connecting) replace();
    });
    QSignalSpy published(&session, &EnhancedModeSession::statusChanged);
    session.requestRefresh();
    QVERIFY(reentered);
    QCOMPARE(agent->running(), expectedRunning);
    QVERIFY(!published.isEmpty());
    const auto last = qvariant_cast<EnhancedModeStatus>(published.back().front());
    QCOMPARE(last.serviceContractSatisfied(), expectedRunning);
    QCOMPARE(last.agentState, expectedRunning ? EnhancedModeAgentState::Connecting : EnhancedModeAgentState::Unobserved);
    agent->callback = {};
    source->beforeRead = {};
  }

  void completeServiceContractControlsTheConnection_data() {
    QTest::addColumn<EnhancedModeStatus>("status");
    QTest::addColumn<bool>("alreadyRunning");
    const auto row = [](const char* name, const EnhancedModeStatus& status) {
      for (const bool alreadyRunning : {false, true})
        QTest::newRow(qUtf8Printable(
            QStringLiteral("%1/%2").arg(QString::fromLatin1(name), alreadyRunning ? QStringLiteral("active-agent") : QStringLiteral("inactive-agent"))))
            << status << alreadyRunning;
    };
    row("enabled", uwf::simulation::application::completeEnhancedModeStatus());
    row("not-installed", EnhancedModeStatus{});
    auto disabled = uwf::simulation::application::completeEnhancedModeStatus();
    disabled.state = EnhancedModeState::Disabled;
    disabled.service->runtime.running = disabled.service->runtime.preshutdownAccepted = disabled.service->config.automaticStart = false;
    disabled.service->config.startupDisabled = true;
    row("installed-disabled", disabled);
    auto stopped = uwf::simulation::application::completeEnhancedModeStatus();
    stopped.service->runtime.running = false;
    stopped.state = EnhancedModeState::Stopped;
    row("stopped", stopped);
    auto missingPrivilege = uwf::simulation::application::completeEnhancedModeStatus();
    missingPrivilege.service->config.requiredPrivilegesConfigured = false;
    row("incomplete-contract", missingPrivilege);
    auto wrongExecutable = uwf::simulation::application::completeEnhancedModeStatus();
    wrongExecutable.service->config.executableMatches = false;
    row("wrong-executable", wrongExecutable);
  }
  void completeServiceContractControlsTheConnection() {
    QFETCH(EnhancedModeStatus, status);
    QFETCH(bool, alreadyRunning);
    auto actions = std::make_unique<MemoryActions>();
    auto* source = actions.get();
    source->current = status;
    auto agent = std::make_shared<uwf::simulation::application::MemoryEnhancedModeAgent>();
    if (alreadyRunning) agent->start();
    EnhancedModeSession session(std::move(actions), agent);
    QSignalSpy changed(&session, &EnhancedModeSession::statusChanged);
    session.requestRefresh();
    QCOMPARE(agent->running(), status.serviceContractSatisfied());
    const int expectedStarts = alreadyRunning || status.serviceContractSatisfied() ? 1 : 0;
    QCOMPARE(agent->starts, expectedStarts);
    QCOMPARE(agent->stops, alreadyRunning && !status.serviceContractSatisfied() ? 1 : 0);
    QCOMPARE(changed.size(), 1);
    const auto observed = qvariant_cast<EnhancedModeStatus>(changed.back().front());
    const auto expectedAgentState =
        status.serviceContractSatisfied() ? (alreadyRunning ? status.agentState : EnhancedModeAgentState::Connecting) : EnhancedModeAgentState::Unobserved;
    QCOMPARE(observed.agentState, expectedAgentState);
    session.requestRefresh();
    QCOMPARE(agent->starts, expectedStarts);
    source->requestChange(status.service && status.service->exists ? EnhancedModeAction::Disable : EnhancedModeAction::Remove);
    QTRY_VERIFY(!source->operationInProgress());
    QVERIFY(!agent->running());
    QVERIFY(!session.preshutdownControlSource()().markRequired);
    QVERIFY(agent->preshutdownCommitStates().empty());
  }
  void authenticationDuringStatusPublicationReachesTheCompletionResult() {
    auto actions = std::make_unique<MemoryActions>();
    auto* source = actions.get();
    auto agent = std::make_shared<uwf::simulation::application::MemoryEnhancedModeAgent>();
    agent->connectOnStart = true;
    EnhancedModeSession session(std::move(actions), agent);
    QSignalSpy changed(&session, &EnhancedModeSession::statusChanged);
    EnhancedModeChangeResult enabled;
    bool completed = false;
    QObject subscriptions;
    connect(source, &EnhancedModeActions::operationFinished, &subscriptions, [&](const auto, const auto& result, const auto failure) {
      QVERIFY(!failure);
      enabled = result;
      completed = true;
    });
    source->requestChange(EnhancedModeAction::Enable);
    QTRY_VERIFY(completed);
    QVERIFY(enabled.status);
    QCOMPARE(enabled.status->agentState, EnhancedModeAgentState::Connected);
    QCOMPARE(qvariant_cast<EnhancedModeStatus>(changed.back().front()).agentState, EnhancedModeAgentState::Connected);
    QCOMPARE(source->reads, 0);
  }
  void startupFailureAndDisconnectRequestARecheckWithoutCommitting() {
    auto actions = std::make_unique<MemoryActions>();
    auto* source = actions.get();
    source->current = uwf::simulation::application::completeEnhancedModeStatus();
    auto agent = std::make_shared<uwf::simulation::application::MemoryEnhancedModeAgent>();
    agent->canStart = false;
    EnhancedModeSession session(std::move(actions), agent);
    session.requestRefresh();
    QCOMPARE(source->current.agentState, EnhancedModeAgentState::Disconnected);
    agent->canStart = true;
    session.requestRefresh();
    QVERIFY(agent->running());
    QSignalSpy requested(&session, &EnhancedModeSession::refreshRequested);
    agent->publishConnectionState(true);
    QCoreApplication::processEvents();
    QCOMPARE(requested.size(), 0);
    agent->publishConnectionState(false);
    QCOMPARE(requested.size(), 0);
    QTRY_COMPARE(requested.size(), 1);
    QCOMPARE(source->reads, 2);
    QVERIFY(agent->preshutdownCommitStates().empty());
  }
  void queryFailureRetainsTheConfirmedConnectionAndHandshake_data() {
    QTest::addColumn<bool>("remove");
    QTest::newRow("disable") << false;
    QTest::newRow("remove") << true;
  }
  void queryFailureRetainsTheConfirmedConnectionAndHandshake() {
    QFETCH(bool, remove);
    auto actions = std::make_unique<MemoryActions>();
    auto* source = actions.get();
    source->current = uwf::simulation::application::completeEnhancedModeStatus();
    auto agent = std::make_shared<uwf::simulation::application::MemoryEnhancedModeAgent>();
    agent->connectOnStart = true;
    EnhancedModeSession session(std::move(actions), agent);
    const auto control = session.preshutdownControlSource();
    QVERIFY(!control().markHandled);
    session.requestRefresh();
    source->readFails = true;
    QSignalSpy failed(&session, &EnhancedModeSession::refreshFailed);
    session.requestRefresh();
    QCOMPARE(failed.size(), 1);
    QVERIFY(agent->running());
    QCOMPARE(control().markHandled(), PreshutdownControlResult::Acknowledged);
    agent->setAcknowledgement(false);
    QCOMPARE(control().markRequired(), PreshutdownControlResult::Unacknowledged);
    QCOMPARE(agent->preshutdownCommitStates(), std::vector<bool>({true, false}));
    source->readFails = false;
    source->requestChange(remove ? EnhancedModeAction::Remove : EnhancedModeAction::Disable);
    QTRY_VERIFY(!source->operationInProgress());
    QVERIFY(!agent->running());
    QVERIFY(!control().markRequired);
    QCOMPARE(agent->preshutdownCommitStates(), std::vector<bool>({true, false}));
  }
  void destructionStopsSharedAndDestroysSoleOwnedConnections() {
    auto shared = std::make_shared<uwf::simulation::application::MemoryEnhancedModeAgent>();
    {
      auto actions = std::make_unique<MemoryActions>();
      actions->current = uwf::simulation::application::completeEnhancedModeStatus();
      EnhancedModeSession session(std::move(actions), shared);
      session.requestRefresh();
      QVERIFY(shared->running());
    }
    QVERIFY(!shared->running());
    QCOMPARE(shared->stops, 1);
    auto owned = std::make_shared<uwf::simulation::application::MemoryEnhancedModeAgent>();
    QPointer<uwf::simulation::application::MemoryEnhancedModeAgent> lifetime(owned.get());
    {
      EnhancedModeSession session(std::make_unique<MemoryActions>(), std::move(owned));
      QVERIFY(lifetime);
    }
    QVERIFY(!lifetime);
  }
  void invalidDependenciesFailBeforeConnecting() {
    auto agent = std::make_shared<uwf::simulation::application::MemoryEnhancedModeAgent>();
    QVERIFY_THROWS_EXCEPTION(std::invalid_argument, EnhancedModeSession({}, agent));
    QVERIFY_THROWS_EXCEPTION(std::invalid_argument, EnhancedModeSession(std::make_unique<MemoryActions>(), std::shared_ptr<EnhancedModeAgentConnection>{}));
  }
  void failedOperationRequestsDeferredRefreshWhenObservationDidNotAdvance() {
    class UnobservedChangeActions final : public EnhancedModeActions {
     public:
      bool throwFailure = true;
      void requestRefresh() override {}
      void setAgentState(EnhancedModeAgentState) override {}
      ChangeWork prepareChange(EnhancedModeAction, const QString&) override {
        return [fail = throwFailure]() -> EnhancedModeChangeResult {
          if (fail) throw std::runtime_error("SCM start failed");
          EnhancedModeChangeResult result;
          result.statusReadError = QStringLiteral("SCM query timed out");
          return result;
        };
      }
    };
    for (const bool throwFailure : {true, false}) {
      auto actions = std::make_unique<UnobservedChangeActions>();
      actions->throwFailure = throwFailure;
      auto* source = actions.get();
      auto agent = std::make_shared<uwf::simulation::application::MemoryEnhancedModeAgent>();
      EnhancedModeSession session(std::move(actions), agent);
      QSignalSpy requested(&session, &EnhancedModeSession::refreshRequested);
      source->requestChange(EnhancedModeAction::Enable);
      QTRY_VERIFY(!source->operationInProgress());
      QTRY_COMPARE(requested.size(), 1);
    }
  }
};
}  // namespace

QTEST_GUILESS_MAIN(EnhancedModeSessionTests)
#include "EnhancedModeSessionTests.moc"
