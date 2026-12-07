// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#include <QScopeGuard>
#include <QTest>
#include <atomic>
#include <memory>
#include <stdexcept>
#include <thread>
#include <vector>

#include "application/enhanced/EnhancedModeManager.h"
#include "simulation/app/EnhancedMode.h"
#include "support/app/UwfMaintenanceFixture.h"
#include "support/app/WorkerGate.h"

namespace {
using namespace uwf;
using namespace uwf::test::application;

class EnhancedModeManagerTests final : public QObject {
  Q_OBJECT
 private slots:
  void requestsStaySerializedThroughStatePublication() {
    const auto owner = std::this_thread::get_id();
    auto gate = std::make_shared<test::WorkerGate>();
    auto service = std::make_shared<uwf::simulation::application::MemoryEnhancedModeServiceControl>();
    service->beforeInstall = [gate] { gate->wait(); };
    UwfMaintenanceFixture fixture;
    fixture.state->uwfCapability = app::UwfCapability::Unavailable;
    app::EnhancedModeManager manager(service, fixture.repository());
    std::atomic_int workerReads{0};
    service->beforeQuery = [&, owner] {
      if (std::this_thread::get_id() != owner) ++workerReads;
    };
    int starts = 0;
    std::vector<app::EnhancedModeStatus> statuses;
    std::vector<app::EnhancedModeChangeResult> results;
    connect(&manager, &app::EnhancedModeActions::operationStarted, this, [&] {
      QCOMPARE(std::this_thread::get_id(), owner);
      QVERIFY(manager.operationInProgress());
      ++starts;
      manager.requestChange(app::EnhancedModeAction::Disable);
    });
    connect(&manager, &app::EnhancedModeActions::statusChanged, this, [&](const auto status) {
      QCOMPARE(std::this_thread::get_id(), owner);
      QVERIFY(manager.operationInProgress());
      statuses.push_back(status);
      manager.requestChange(app::EnhancedModeAction::Disable);
      // Session observers can authenticate synchronously while accepting status.
      manager.setAgentState(status.serviceContractSatisfied() ? app::EnhancedModeAgentState::Connected : app::EnhancedModeAgentState::Unobserved);
    });
    connect(&manager, &app::EnhancedModeActions::operationFinished, this, [&](const auto, const auto& result, const auto failure) {
      QCOMPARE(std::this_thread::get_id(), owner);
      QVERIFY(!manager.operationInProgress());
      QVERIFY(!failure);
      results.push_back(result);
    });

    const auto releaseWorker = qScopeGuard([gate] { gate->release(); });
    manager.requestChange(app::EnhancedModeAction::Enable, QStringLiteral("serialized service"));
    QTRY_COMPARE(gate->started.load(), 1);
    QCOMPARE(workerReads.load(), 0);
    manager.requestChange(app::EnhancedModeAction::Start);
    manager.requestChange(app::EnhancedModeAction::Repair);
    manager.requestChange(app::EnhancedModeAction::Disable);
    const auto queries = service->queries;
    manager.requestRefresh();
    QCOMPARE(service->queries, queries);
    QCOMPARE(starts, 1);
    QVERIFY(statuses.empty());
    gate->release();
    QTRY_COMPARE(results.size(), std::size_t{1});
    QCOMPARE(statuses.size(), std::size_t{1});
    QVERIFY(results.back().status);
    QCOMPARE(results.back().status->state, app::EnhancedModeState::Enabled);
    QCOMPARE(results.back().status->agentState, app::EnhancedModeAgentState::Connected);
    QCOMPARE(service->installedDescription, QStringLiteral("serialized service"));
    QCOMPARE(service->installs, 1);
    QCOMPARE(service->starts, 0);
    QCOMPARE(service->removals, 0);

    manager.requestChange(app::EnhancedModeAction::Start);
    QTRY_COMPARE(results.size(), std::size_t{2});
    QCOMPARE(service->starts, 1);
    manager.requestChange(app::EnhancedModeAction::Repair, QStringLiteral("repaired service"));
    QTRY_COMPARE(results.size(), std::size_t{3});
    QCOMPARE(service->installs, 2);
    QCOMPARE(service->installedDescription, QStringLiteral("repaired service"));
    manager.requestChange(app::EnhancedModeAction::Disable);
    QTRY_COMPARE(results.size(), std::size_t{4});
    QVERIFY(results.back().status);
    QCOMPARE(results.back().status->state, app::EnhancedModeState::Disabled);
    QCOMPARE(results.back().status->agentState, app::EnhancedModeAgentState::Unobserved);
    QVERIFY(results.back().status->service && results.back().status->service->exists);
    QVERIFY(results.back().status->service->config.startupDisabled);
    QCOMPARE(service->disables, 1);
    QCOMPARE(service->removals, 0);
    manager.requestChange(app::EnhancedModeAction::Remove);
    QTRY_COMPARE(results.size(), std::size_t{5});
    QVERIFY(results.back().status);
    QVERIFY(!results.back().status->hasRemnants());
    QCOMPARE(service->removals, 1);
    QCOMPARE(starts, 5);
    QCOMPARE(statuses.size(), results.size());
    QCOMPARE(service->queries, 5);
    QCOMPARE(workerReads.load(), 5);
  }

  void failuresReopenTheSameAdmissionGate_data() {
    QTest::addColumn<bool>("postChangeQuery");
    QTest::newRow("status-after-change") << true;
    QTest::newRow("service-worker") << false;
  }
  void failuresReopenTheSameAdmissionGate() {
    QFETCH(bool, postChangeQuery);
    auto service = std::make_shared<uwf::simulation::application::MemoryEnhancedModeServiceControl>();
    if (postChangeQuery)
      service->queryFailure = QStringLiteral("controlled status failure");
    else
      service->beforeInstall = [] { throw std::runtime_error("controlled worker failure"); };
    UwfMaintenanceFixture fixture;
    fixture.state->uwfCapability = app::UwfCapability::Unavailable;
    app::EnhancedModeManager manager(service, fixture.repository());
    int finished = 0;
    std::vector<app::EnhancedModeStatus> published;
    app::EnhancedModeChangeResult lastResult;
    std::exception_ptr failure;
    connect(&manager, &app::EnhancedModeActions::statusChanged, this, [&](const auto& status) { published.push_back(status); });
    connect(&manager, &app::EnhancedModeActions::operationFinished, this, [&](const auto, const auto& result, const auto error) {
      ++finished;
      lastResult = result;
      failure = error;
    });
    manager.requestChange(app::EnhancedModeAction::Enable);
    QTRY_COMPARE(finished, 1);
    QCOMPARE(static_cast<bool>(failure), !postChangeQuery);
    if (postChangeQuery) {
      QVERIFY(!lastResult.status);
      QCOMPARE(lastResult.statusReadError, QStringLiteral("controlled status failure"));
    }
    QVERIFY(!manager.operationInProgress());
    QVERIFY(published.empty());
    QCOMPARE(service->installs, postChangeQuery ? 1 : 0);
    service->queryFailure.clear();
    service->beforeInstall = {};
    manager.requestRefresh();
    QTRY_COMPARE(published.size(), std::size_t{1});
    QCOMPARE(published.back().state, postChangeQuery ? app::EnhancedModeState::Enabled : app::EnhancedModeState::Disabled);
    manager.requestChange(postChangeQuery ? app::EnhancedModeAction::Start : app::EnhancedModeAction::Enable);
    QTRY_COMPARE(finished, 2);
    QVERIFY(!failure);
    QVERIFY(!manager.operationInProgress());
    QCOMPARE(published.size(), std::size_t{2});
    QCOMPARE(published.back().state, app::EnhancedModeState::Enabled);
    QCOMPARE(service->installs, 1);
  }

  void workerOwnsItsServiceAfterManagerDestruction() {
    auto gate = std::make_shared<test::WorkerGate>();
    auto service = std::make_shared<uwf::simulation::application::MemoryEnhancedModeServiceControl>();
    service->beforeInstall = [gate] { gate->wait(); };
    std::weak_ptr<uwf::simulation::application::MemoryEnhancedModeServiceControl> lifetime = service;
    UwfMaintenanceFixture fixture;
    fixture.state->uwfCapability = app::UwfCapability::Unavailable;
    auto manager = std::make_unique<app::EnhancedModeManager>(service, fixture.repository());
    const auto releaseWorker = qScopeGuard([gate] { gate->release(); });
    manager->requestChange(app::EnhancedModeAction::Enable);
    QTRY_COMPARE(gate->started.load(), 1);
    service.reset();
    manager.reset();
    QVERIFY(!lifetime.expired());
    QCOMPARE(gate->finished.load(), 0);
    gate->release();
    QTRY_VERIFY(lifetime.expired());
    QCOMPARE(gate->finished.load(), 1);
  }

  void concurrentRefreshRequestsCoalesceIntoSingleQuery() {
    auto gate = std::make_shared<test::WorkerGate>();
    auto service = std::make_shared<uwf::simulation::application::MemoryEnhancedModeServiceControl>();
    service->beforeQuery = [gate] { gate->wait(); };
    UwfMaintenanceFixture fixture;
    fixture.state->uwfCapability = app::UwfCapability::Unavailable;
    app::EnhancedModeManager manager(service, fixture.repository());
    int published = 0;
    connect(&manager, &app::EnhancedModeActions::statusChanged, this, [&] { ++published; });
    const auto releaseWorker = qScopeGuard([gate] { gate->release(); });
    manager.requestRefresh();
    QTRY_COMPARE(gate->started.load(), 1);
    manager.requestRefresh();
    manager.requestRefresh();
    gate->release();
    QTRY_COMPARE(published, 1);
    QCOMPARE(service->queries, 1);
    // Once completed, a subsequent refresh executes normally.
    service->beforeQuery = {};
    manager.requestRefresh();
    QTRY_COMPARE(published, 2);
    QCOMPARE(service->queries, 2);
  }
};
}  // namespace

QTEST_GUILESS_MAIN(EnhancedModeManagerTests)
#include "EnhancedModeManagerTests.moc"
