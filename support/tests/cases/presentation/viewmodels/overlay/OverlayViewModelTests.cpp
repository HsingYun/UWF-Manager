// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#include <QCoreApplication>
#include <QLocale>
#include <QScopeGuard>
#include <QSignalSpy>
#include <QTest>
#include <QThreadPool>
#include <QTimer>
#include <algorithm>
#include <atomic>
#include <cstddef>
#include <limits>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <vector>

#include "cases/presentation/viewmodels/common/ViewModelStateFixture.h"
#include "presentation/viewmodels/configuration/ConfigurationViewModel.h"
#include "presentation/viewmodels/configuration/GlobalConfigurationViewModel.h"
#include "presentation/viewmodels/overlay/OverlayUsagePresentation.h"
#include "presentation/viewmodels/overlay/OverlayViewModel.h"
#include "support/app/WorkerGate.h"

namespace {
using namespace uwf;
using namespace uwf::test::viewmodels;

class FakeUsageReader final : public app::OverlayUsageReader {
 public:
  app::OverlayUsageState next{app::OverlayUsageDisabled{}};
  mutable int calls = 0;
  bool fail = false;
  app::OverlayUsageState read() const override {
    ++calls;
    if (fail) throw std::runtime_error("incomplete read");
    return next;
  }
};
class ControlledUsageReader final : public app::OverlayUsageReader {
 public:
  struct Read {
    std::shared_ptr<test::WorkerGate> gate;
    app::OverlayUsageState result;
  };
  std::vector<Read> reads;
  mutable std::atomic_int calls{0};
  app::OverlayUsageState read() const override {
    const auto call = calls.fetch_add(1);
    if (call >= static_cast<int>(reads.size())) throw std::logic_error("unexpected usage read");
    const auto& read = reads[static_cast<std::size_t>(call)];
    // Model a synchronous provider which cannot be interrupted by the caller.
    if (read.gate) read.gate->wait({}, false);
    return read.result;
  }
};
app::OverlayUsageState usageWithConsumption(const std::uint32_t used) {
  auto state = snapshot();
  state.runtime.currentConsumptionMb = used;
  return app::OverlayUsageEnabled{state.runtime, state.current.overlay};
}
class OverlayViewModelTests final : public QObject {
  Q_OBJECT
 private slots:
  void currentUsageIsIndependentOfPendingConfiguration();
  void currentUsageUsesObservedCapacity();
  void configurationEditorPublishesFilterAndUsageTogetherWithoutAMonitor();
  void configurationProjectionPreservesTheLatestSampleAndItsObservation();
  void configurationProjectionKeepsAnInFlightPollAndItsLatestConfig();
  void aProjectionWithoutASampleStillHonorsAvailabilityTransitions();
  void overlayPublishesOnlyCompleteSuccessfulReads_data();
  void overlayPublishesOnlyCompleteSuccessfulReads();
  void disabledFilterStopsAutomaticPollingAndRefreshNotifiesAvailability();
  void requestFreshUsageQueuesOneFollowUpReadWhenPollIsInFlight();
  void overlayUsageTimestampUsesFixedSlashFormatAcrossLocales();
  void zeroCapacityAndDisabledOverlayUseCleanPresentation();
};

void OverlayViewModelTests::configurationProjectionPreservesTheLatestSampleAndItsObservation() {
  auto reader = std::make_shared<FakeUsageReader>();
  presentation::OverlayViewModel model(reader);
  auto state = snapshot();
  state.runtime.currentConsumptionMb = 100;
  model.applySnapshot(state);
  reader->next = usageWithConsumption(300);
  model.refreshUsage();
  QTRY_VERIFY(!model.refreshing());
  reader->fail = true;
  model.refreshUsage();
  QTRY_VERIFY(!model.refreshing());
  const auto previous = std::get<app::OverlayUsageEnabled>(model.usage());
  QVERIFY(previous.error && previous.lastSuccess);
  state.current.overlay.warningThresholdMb = 777;
  state.current.overlay.criticalThresholdMb = 999;
  model.applySnapshot(state, false);
  const auto projected = std::get<app::OverlayUsageEnabled>(model.usage());
  QCOMPARE(projected.runtime.currentConsumptionMb, std::uint32_t{300});
  QCOMPARE(projected.config.warningThresholdMb, std::uint32_t{777});
  QCOMPARE(projected.config.criticalThresholdMb, std::uint32_t{999});
  QCOMPARE(projected.lastSuccess, previous.lastSuccess);
  QCOMPARE(projected.error, previous.error);
  QCOMPARE(reader->calls, 2);
}

void OverlayViewModelTests::configurationProjectionKeepsAnInFlightPollAndItsLatestConfig() {
  auto gate = std::make_shared<test::WorkerGate>();
  const auto release = qScopeGuard([gate] { gate->release(); });
  auto reader = std::make_shared<ControlledUsageReader>();
  reader->reads = {{gate, usageWithConsumption(456)}};
  presentation::OverlayViewModel model(reader);
  auto state = snapshot();
  model.applySnapshot(state);
  model.refreshUsage();
  QTRY_COMPARE(gate->started.load(), 1);
  QVERIFY(model.refreshing());
  state.runtime.currentConsumptionMb = 17;
  state.current.overlay.warningThresholdMb = 777;
  state.current.overlay.criticalThresholdMb = 999;
  model.applySnapshot(state, false);
  QVERIFY(model.refreshing());
  QCOMPARE(gate->finished.load(), 0);
  gate->release();
  QTRY_VERIFY(!model.refreshing());
  const auto observed = std::get<app::OverlayUsageEnabled>(model.usage());
  QCOMPARE(observed.runtime.currentConsumptionMb, std::uint32_t{456});
  QCOMPARE(observed.config.warningThresholdMb, std::uint32_t{777});
  QCOMPARE(observed.config.criticalThresholdMb, std::uint32_t{999});
  QVERIFY(observed.lastSuccess && !observed.error);
  QCOMPARE(reader->calls.load(), 1);
}

void OverlayViewModelTests::aProjectionWithoutASampleStillHonorsAvailabilityTransitions() {
  auto reader = std::make_shared<FakeUsageReader>();
  presentation::OverlayViewModel model(reader);
  auto state = snapshot();
  model.applySnapshot(state);
  const auto lastSuccess = app::overlayUsageObservation(model.usage()).lastSuccess;
  state.current.filter.enabled = false;
  model.applySnapshot(state, false);
  QVERIFY(std::holds_alternative<app::OverlayUsageDisabled>(model.usage()));
  QCOMPARE(app::overlayUsageObservation(model.usage()).lastSuccess, lastSuccess);
  state.uwfAvailable = false;
  model.applySnapshot(state, false);
  QVERIFY(std::holds_alternative<app::OverlayUsageUnavailable>(model.usage()));
  QCOMPARE(app::overlayUsageObservation(model.usage()).lastSuccess, lastSuccess);
  presentation::OverlayViewModel initial(reader);
  state.uwfAvailable = true;
  state.current.filter.enabled = true;
  initial.applySnapshot(state, false);
  QVERIFY(std::holds_alternative<app::OverlayUsageUnavailable>(initial.usage()));
  QVERIFY(!app::overlayUsageObservation(initial.usage()).lastSuccess);
  QCOMPARE(reader->calls, 0);
}

void OverlayViewModelTests::currentUsageIsIndependentOfPendingConfiguration() {
  const QLocale previous;
  const auto restoreLocale = qScopeGuard([previous] { QLocale::setDefault(previous); });
  QLocale::setDefault(QLocale(QLocale::German, QLocale::Germany));
  presentation::GlobalConfigurationViewModel model(std::make_shared<app::GlobalConfigurationEditor>(16384));
  auto current = snapshot().current;
  current.overlay = {core::OverlayType::RAM, 8192, 100, 200};
  model.setCurrentSession({.current = current, .next = {}, .runtime = {8000, 192}, .uwfAvailable = true, .unavailableReason = {}});
  model.reset(current);
  QSignalSpy changes(&model, &presentation::GlobalConfigurationViewModel::usageChanged);
  QCOMPARE(model.usage().severity, core::OverlayUsageSeverity::Warning);
  const auto original = model.usage();
  model.editor()->importOverlayWarnMb(400);
  model.editor()->importOverlayCritMb(600);
  model.editor()->finishImport();
  QCOMPARE(model.usage().warningLegend, original.warningLegend);
  QCOMPARE(model.usage().criticalLegend, original.criticalLegend);
  QCOMPARE(model.usage().severity, original.severity);
  const auto pending = model.pendingOverlay();
  model.applyUsageState(app::OverlayUsageEnabled{{7992, 200}, current.overlay});
  QCOMPARE(changes.count(), 1);
  QCOMPARE(model.usage().severity, core::OverlayUsageSeverity::Critical);
  QVERIFY(!model.usage().warningText.isEmpty());
  QCOMPARE(model.pendingOverlay().warningThresholdMb, pending.warningThresholdMb);
  QCOMPARE(model.pendingOverlay().criticalThresholdMb, pending.criticalThresholdMb);
  const auto maximum = std::numeric_limits<uint32_t>::max();
  model.applyUsageState(app::OverlayUsageEnabled{{maximum, maximum}, current.overlay});
  QCOMPARE(model.usage().valueText, QStringLiteral("4.294.967.295 / 8.589.934.590 MB"));
  QCOMPARE(model.usage().percentageText, QStringLiteral("50%"));
  QCOMPARE(model.usage().totalMb, uint64_t{8589934590});
  auto liveConfig = current.overlay;
  liveConfig.warningThresholdMb = 1000;
  liveConfig.criticalThresholdMb = 2000;
  model.applyUsageState(app::OverlayUsageEnabled{{7800, 392}, liveConfig});
  QCOMPARE(model.usage().severity, core::OverlayUsageSeverity::Normal);
  QCOMPARE(model.usage().warningMb, uint32_t{1000});
  QCOMPARE(model.pendingOverlay().warningThresholdMb, pending.warningThresholdMb);
  model.applyUsageState(app::OverlayUsageDisabled{});
  QVERIFY(!model.usage().enabled && model.usage().warningText.isEmpty());
  QCOMPARE(model.pendingOverlay().criticalThresholdMb, pending.criticalThresholdMb);
  current.filter.enabled = false;
  model.setCurrentSession({.current = current, .next = {}, .runtime = {}, .uwfAvailable = true, .unavailableReason = {}});
  QVERIFY(!model.usage().enabled && model.usage().warningText.isEmpty());
  QCOMPARE(model.usage().percentageText, QStringLiteral("—"));
  const auto beforeUnavailable = changes.count();
  model.setAvailable(false);
  QCOMPARE(changes.count(), beforeUnavailable + 1);
  QVERIFY(!model.usage().enabled && model.usage().warningText.isEmpty());
  QCOMPARE(model.usage().valueText, QStringLiteral("Usage unavailable"));
}

void OverlayViewModelTests::configurationEditorPublishesFilterAndUsageTogetherWithoutAMonitor() {
  presentation::ConfigurationViewModel configuration(4096);
  const auto global = configuration.global();
  auto state = snapshot();
  state.uwfAvailable = true;
  state.current.filter.enabled = true;
  configuration.resetSnapshot(state);
  auto sample = usageWithConsumption(91);
  app::observeOverlayUsageFailure(sample, "stale poll");
  global->applyUsageState(sample);
  state.runtime.currentConsumptionMb = 1;
  state.current.overlay.warningThresholdMb = 512;
  bool expectUsage = true;
  int checks = 0;
  const auto check = [&] {
    if (global->draft().baselineOverlay.maximumSizeMb != state.next.overlay.maximumSizeMb) return;
    ++checks;
    QCOMPARE(global->currentFilterEnabled(), state.current.filter.enabled);
    const auto usage = global->usage();
    QCOMPARE(usage.enabled, expectUsage);
    QVERIFY(usage.stale);
    if (expectUsage) {
      QCOMPARE(usage.currentMb, uint32_t{91});
      QCOMPARE(usage.warningMb, uint32_t{512});
    }
  };
  QObject observer;
  connect(global.get(), &presentation::GlobalConfigurationViewModel::stateChanged, &observer, check);
  connect(global.get(), &presentation::GlobalConfigurationViewModel::usageChanged, &observer, check);
  const auto rebase = [&] {
    ++state.next.overlay.maximumSizeMb;
    const auto before = checks;
    configuration.resetSnapshot(state, {}, app::ConfigurationEditSession::SnapshotMode::Rebase, {.sampled = false});
    QVERIFY(checks > before);
    check();
  };
  rebase();
  state.current.filter.enabled = false;
  expectUsage = false;
  rebase();
  state.current.filter.enabled = true;
  rebase();
}

void OverlayViewModelTests::currentUsageUsesObservedCapacity() {
  presentation::GlobalConfigurationViewModel model(std::make_shared<app::GlobalConfigurationEditor>(4096));
  auto current = snapshot().current;
  current.overlay = {core::OverlayType::RAM, 8192, 3000, 3500};
  model.reset(current);
  model.setCurrentSession({.current = current, .next = {}, .runtime = {2048, 2048}, .uwfAvailable = true, .unavailableReason = {}});
  const auto usage = model.usage();
  QCOMPARE(usage.currentMb, uint32_t{2048});
  QCOMPARE(usage.totalMb, uint64_t{4096});
  QCOMPARE(usage.valueText, QStringLiteral("%L1 / %L2 MB").arg(2048).arg(4096));
  QCOMPARE(usage.percentageText, QStringLiteral("50%"));
  QCOMPARE(usage.warningMb, uint32_t{3000});
  QCOMPARE(usage.criticalMb, uint32_t{3500});
}

void OverlayViewModelTests::overlayPublishesOnlyCompleteSuccessfulReads_data() {
  QTest::addColumn<bool>("initialEnabled");
  QTest::newRow("last-observed-enabled") << true;
  QTest::newRow("last-observed-disabled") << false;
}

void OverlayViewModelTests::overlayPublishesOnlyCompleteSuccessfulReads() {
  QFETCH(bool, initialEnabled);
  auto reader = std::make_shared<FakeUsageReader>();
  presentation::OverlayViewModel model(reader);
  model.refreshUsage();
  QTRY_VERIFY(!model.refreshing());
  QCOMPARE(reader->calls, 0);
  auto state = snapshot();
  state.current.filter.enabled = initialEnabled;
  model.applySnapshot(state);
  const auto lastSuccess = app::overlayUsageObservation(model.usage()).lastSuccess;
  QVERIFY(lastSuccess);
  QSignalSpy changes(&model, &presentation::OverlayViewModel::usageChanged);
  reader->fail = true;
  model.refreshUsage();
  QTRY_VERIFY(!model.refreshing());
  QCOMPARE(changes.count(), 1);
  QCOMPARE(std::holds_alternative<app::OverlayUsageEnabled>(model.usage()), initialEnabled);
  if (initialEnabled)
    QCOMPARE(std::get<app::OverlayUsageEnabled>(model.usage()).runtime.currentConsumptionMb, state.runtime.currentConsumptionMb);
  else
    QVERIFY(std::holds_alternative<app::OverlayUsageDisabled>(model.usage()));
  const auto failed = app::overlayUsageObservation(model.usage());
  QVERIFY(failed.stale());
  QCOMPARE(failed.lastSuccess, lastSuccess);
  QCOMPARE(*failed.error, std::string("incomplete read"));
  QVERIFY(presentation::overlayUsageToolTip(model.usage()).contains(QStringLiteral("incomplete read")));
  model.refreshUsage();
  QTRY_VERIFY(!model.refreshing());
  QCOMPARE(changes.count(), 2);
  QCOMPARE(app::overlayUsageObservation(model.usage()).lastSuccess, lastSuccess);
  reader->fail = false;
  auto runtime = state.runtime;
  runtime.currentConsumptionMb = 2048;
  reader->next = app::OverlayUsageEnabled{runtime, state.current.overlay};
  model.refreshUsage();
  QTRY_VERIFY(!model.refreshing());
  QCOMPARE(changes.count(), 3);
  QCOMPARE(std::get<app::OverlayUsageEnabled>(model.usage()).runtime.currentConsumptionMb, uint64_t{2048});
  QVERIFY(!app::overlayUsageObservation(model.usage()).stale());
  QVERIFY(app::overlayUsageObservation(model.usage()).lastSuccess);
  QVERIFY(!presentation::overlayUsageToolTip(model.usage()).contains(QStringLiteral("incomplete read")));
}

void OverlayViewModelTests::disabledFilterStopsAutomaticPollingAndRefreshNotifiesAvailability() {
  constexpr auto period = std::chrono::milliseconds{40};
  auto reader = std::make_shared<FakeUsageReader>();
  presentation::OverlayViewModel model(reader, period);
  auto disabled = snapshot();
  disabled.current.filter.enabled = false;
  model.applySnapshot(disabled);
  QTimer barrier;
  barrier.setSingleShot(true);
  barrier.setTimerType(Qt::PreciseTimer);
  bool elapsed = false;
  connect(&barrier, &QTimer::timeout, &barrier, [&] { elapsed = true; });
  barrier.start(3 * period);
  QTRY_VERIFY_WITH_TIMEOUT(elapsed, 2000);
  QCOMPARE(reader->calls, 0);

  QSignalSpy availability(&model, &presentation::OverlayViewModel::availabilityChanged);
  model.refreshUsage();
  QVERIFY(model.refreshing());
  QVERIFY(availability.count() >= 1);
  QTRY_VERIFY(!model.refreshing());
  QCOMPARE(reader->calls, 1);
  QVERIFY(availability.count() >= 2);
}

void OverlayViewModelTests::requestFreshUsageQueuesOneFollowUpReadWhenPollIsInFlight() {
  auto gate = std::make_shared<test::WorkerGate>();
  const auto release = qScopeGuard([gate] { gate->release(); });
  auto reader = std::make_shared<ControlledUsageReader>();
  reader->reads = {{gate, usageWithConsumption(512)}, {{}, usageWithConsumption(64)}};
  presentation::OverlayViewModel model(reader);
  model.applySnapshot(snapshot());
  QSignalSpy changed(&model, &presentation::OverlayViewModel::usageChanged);

  model.refreshUsage();
  QTRY_COMPARE(gate->started.load(), 1);
  QVERIFY(model.refreshing());

  // Requesting a fresh reading while a poll is already in flight queues one follow-up read.
  model.requestFreshUsage();
  model.requestFreshUsage();
  QCOMPARE(reader->calls.load(), 1);

  gate->release();
  QTRY_COMPARE(changed.count(), 2);
  QTRY_VERIFY(!model.refreshing());
  QCOMPARE(reader->calls.load(), 2);
  QCOMPARE(std::get<app::OverlayUsageEnabled>(model.usage()).runtime.currentConsumptionMb, std::uint32_t{64});
}

void OverlayViewModelTests::overlayUsageTimestampUsesFixedSlashFormatAcrossLocales() {
  const QLocale previous;
  const auto restore = qScopeGuard([previous] { QLocale::setDefault(previous); });
  const auto sampleTime = std::chrono::system_clock::time_point{std::chrono::milliseconds{1700000000000LL}};
  const QString expected = QLocale::c().toString(QDateTime::fromMSecsSinceEpoch(1700000000000LL).toLocalTime(), QStringLiteral("yyyy/MM/dd HH:mm"));
  for (const auto& locale : {QLocale(QLocale::English, QLocale::UnitedStates), QLocale(QLocale::German, QLocale::Germany), QLocale(QLocale::Arabic, QLocale::Egypt)}) {
    QLocale::setDefault(locale);
    auto state = usageWithConsumption(128);
    app::observeOverlayUsageSuccess(state, sampleTime);
    const QString text = presentation::overlayUsageFreshnessText(state);
    QVERIFY2(text.contains(expected), qPrintable(text));
    QVERIFY2(!text.contains(u'T'), qPrintable(text));
  }
}

void OverlayViewModelTests::zeroCapacityAndDisabledOverlayUseCleanPresentation() {
  QCOMPARE(presentation::formatOverlayUsagePercent(0, 0), QStringLiteral("—"));
  QCOMPARE(presentation::formatOverlayUsageValue(0, 0), QStringLiteral("—"));
  const app::OverlayUsageState zeroEnabled{app::OverlayUsageEnabled{core::OverlayRuntime{.availableSpaceMb = 0, .currentConsumptionMb = 0}, {}}};
  QCOMPARE(presentation::overlayUsageToolTip(zeroEnabled), QStringLiteral("UWF Manager\n—"));

  app::OverlayUsageState disabled{app::OverlayUsageDisabled{}};
  app::observeOverlayUsageSuccess(disabled, std::chrono::system_clock::now());
  QVERIFY(presentation::overlayUsageFreshnessText(disabled).isEmpty());
  QCOMPARE(presentation::overlayUsageToolTip(disabled), QStringLiteral("UWF Manager\nUWF: Disabled"));

  presentation::GlobalConfigurationViewModel global(std::make_shared<app::GlobalConfigurationEditor>(8192));
  auto current = snapshot().current;
  current.overlay = {core::OverlayType::RAM, 2048, 0, 0};
  global.reset(current);
  global.setCurrentSession({.current = current, .next = current, .runtime = {0, 0}, .uwfAvailable = true, .unavailableReason = {}});
  const auto usage = global.usage();
  QCOMPARE(usage.valueText, QStringLiteral("—"));
  QCOMPARE(usage.percentageText, QStringLiteral("—"));
  QCOMPARE(usage.warningLegend, QStringLiteral("Warning Off"));
  QCOMPARE(usage.criticalLegend, QStringLiteral("Critical Off"));
}

}  // namespace

QTEST_GUILESS_MAIN(OverlayViewModelTests)
#include "OverlayViewModelTests.moc"
