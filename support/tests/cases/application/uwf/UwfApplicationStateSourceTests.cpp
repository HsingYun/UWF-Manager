// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#include <QScopeGuard>
#include <QTest>
#include <future>

#include "application/operations/contracts/OperationError.h"
#include "application/uwf/UwfRequestPrecheck.h"
#include "application/uwf/adapters/UwfApplicationStateSource.h"
#include "application/uwf/adapters/UwfReadState.h"
#include "infrastructure/uwf/routing/FallbackUwf.h"
#include "simulation/app/SimulatedUwf.h"
#include "simulation/uwf/FakeUwfBackend.h"

namespace {
using namespace uwf;
void expectReadFailure(const app::ApplicationStateSource::ReadOperation& read, app::OperationFailureKind kind, std::stop_token stop = {}, int diagnostic = 0) {
  try {
    (void)read(stop);
    QFAIL("The state read unexpectedly succeeded");
  } catch (const app::OperationError& error) {
    QCOMPARE(error.failureKind(), kind);
    QCOMPARE(error.writeEffect(), app::WriteEffect::None);
    QCOMPARE(error.diagnostic().code, diagnostic);
  }
}

class RecordingVolumes final : public app::VolumeRepository {
 public:
  std::vector<core::VolumeInfo> read(std::stop_token) const override {
    ++reads;
    return seeded;
  }
  std::string driveForPath(const std::string&) const override {
    ++resolutions;
    return "Z:";
  }
  std::vector<std::string> mountedLetters(const std::string&) const override { return {"Z:"}; }
  std::vector<std::string> mountedPaths(const std::string&) const override { return {"Z:\\"}; }
  std::string systemDrive() const override {
    ++systemDrives;
    return "Z:";
  }
  mutable int reads = 0;
  mutable int resolutions = 0;
  mutable int systemDrives = 0;
  std::vector<core::VolumeInfo> seeded;
};
class UwfApplicationStateSourceTests final : public QObject {
  Q_OBJECT
 private slots:
  void failedGlobalRefreshCannotPublishAnOlderCompleteSnapshot() {
    auto raw = std::make_shared<uwf::simulation::FakeUwfBackend>();
    const auto system = simulation::makeSimulatedUwf(raw);
    QVERIFY(!system->state().refreshFailure);
    raw->inject({.request = compat::GetVolumes{compat::Session::Current},
                 .operation = {},
                 .kind = compat::ErrorKind::AccessDenied,
                 .message = "Configuration refresh denied",
                 .code = 5});
    const auto volumes = std::make_shared<RecordingVolumes>();
    const auto source = app::uwfApplicationStateSource(system, volumes, true);
    const auto read = source->readOperation();
    expectReadFailure(read, app::OperationFailureKind::AccessDenied, {}, 5);
    QCOMPARE(volumes->reads, 1);
    QVERIFY(system->state().refreshFailure.has_value());
    raw->clearTrace();
    const auto published = source->publishedOperation();
    expectReadFailure(published, app::OperationFailureKind::AccessDenied, {}, 5);
    QVERIFY(raw->trace().empty());
    QCOMPARE(volumes->reads, 1);
    const auto recovered = read({});
    QVERIFY(recovered.snapshot.uwfAvailable);
    QVERIFY(!system->state().refreshFailure);
    QCOMPARE(volumes->reads, 2);
    QVERIFY(recovered.overlayUsageSampled);
    raw->clearTrace();
    QVERIFY(published({}).snapshot.uwfAvailable);
    QVERIFY(!published({}).overlayUsageSampled);
    QVERIFY(raw->trace().empty());
    QCOMPARE(volumes->reads, 2);
  }
  void publishedApplicationStateDoesNotWaitForAnInFlightUwfOperation() {
    using namespace std::chrono_literals;
    auto raw = std::make_shared<uwf::simulation::FakeUwfBackend>();
    const auto system = simulation::makeSimulatedUwf(raw);
    const auto volumes = std::make_shared<RecordingVolumes>();
    const auto source = app::uwfApplicationStateSource(system, volumes, true);
    QVERIFY(source->readOperation()({}).snapshot.uwfAvailable);
    const auto published = source->publishedOperation();
    raw->clearTrace();
    std::promise<void> entered, release;
    auto enteredFuture = entered.get_future();
    auto releaseFuture = release.get_future().share();
    std::future<void> writer;
    std::future<app::ApplicationState> reader;
    bool released = false;
    const auto finish = qScopeGuard([&] {
      if (!released) release.set_value();
      if (writer.valid()) writer.wait();
      if (reader.valid()) reader.wait();
    });
    writer = std::async(std::launch::async, [&] {
      system->synchronize([&] {
        entered.set_value();
        releaseFuture.wait();
      });
    });
    QVERIFY(enteredFuture.wait_for(2s) == std::future_status::ready);
    reader = std::async(std::launch::async, [&] { return published({}); });
    const auto ready = reader.wait_for(2s);
    release.set_value();
    released = true;
    QVERIFY(ready == std::future_status::ready);
    QVERIFY(reader.get().snapshot.uwfAvailable);
    writer.get();
    QCOMPARE(volumes->reads, 1);
    QVERIFY(raw->trace().empty());
  }
  void unavailableUwfDoesNotRunConfigurationRefresh() {
    auto raw = std::make_shared<uwf::simulation::FakeUwfBackend>();
    raw->setCapability(compat::GetBoolean{compat::BooleanProperty::FilterEnabled, compat::Session::Current}, {compat::Support::Unsupported, "UWF absent"});
    const auto system = std::make_shared<app::PrecheckedUwf>(raw);
    raw->clearTrace();
    const auto volumes = std::make_shared<RecordingVolumes>();
    const auto source = app::uwfApplicationStateSource(system, volumes, true);
    const auto state = source->readOperation()({});
    QVERIFY(!state.snapshot.uwfAvailable);
    QCOMPARE(source->uwfCapability(), app::UwfCapability::Unavailable);
    QVERIFY(raw->trace().empty());
    QCOMPARE(volumes->reads, 1);
  }
  void preparedReadsOwnTheirDependenciesAndHonorCancellation() {
    auto backend = std::make_shared<uwf::simulation::FakeUwfBackend>();
    const auto system = uwf::simulation::makeSimulatedUwf(backend);
    auto volumes = std::make_shared<RecordingVolumes>();
    auto source = app::uwfApplicationStateSource(system, volumes, true);
    const auto read = source->readOperation();
    const auto published = source->publishedOperation();
    source.reset();
    expectReadFailure(published, app::OperationFailureKind::Unavailable);
    QVERIFY(read({}).snapshot.uwfAvailable);
    backend->clearTrace();
    std::stop_source stop;
    stop.request_stop();
    expectReadFailure(read, app::OperationFailureKind::Canceled, stop.get_token());
    expectReadFailure(published, app::OperationFailureKind::Canceled, stop.get_token());
    QCOMPARE(volumes->reads, 1);
    QVERIFY(backend->trace().empty());
  }
  void startupPrimeConsumesCachedReadOnceBeforeSubsequentReadsRefresh() {
    auto backend = std::make_shared<uwf::simulation::FakeUwfBackend>();
    const auto system = uwf::simulation::makeSimulatedUwf(backend);
    const auto volumes = std::make_shared<RecordingVolumes>();
    const auto source = app::uwfApplicationStateSource(system, volumes, true);
    source->primeStartup({});
    QCOMPARE(volumes->reads, 1);
    backend->clearTrace();
    const auto first = source->readOperation()({});
    QVERIFY(first.snapshot.uwfAvailable);
    QVERIFY(first.overlayUsageSampled);
    QCOMPARE(volumes->reads, 1);
    QVERIFY(backend->trace().empty());
    const auto second = source->readOperation()({});
    QVERIFY(second.snapshot.uwfAvailable);
    QCOMPARE(volumes->reads, 2);
  }
  void uninstalledUwfWithInconclusiveCspProbeDeliversPhysicalVolumesWhileTransientFailureStillThrows() {
    class StubBackend final : public compat::Backend {
     public:
      StubBackend(std::string name, compat::Support support, compat::ErrorKind failureKind)
          : m_name(std::move(name)), m_support(support), m_failureKind(failureKind) {}
      std::string name() const override { return m_name; }
      compat::Capability probeImpl(const compat::Request&) const override { return {m_support, m_name + " probe"}; }
      compat::Response dispatch(const compat::Request&, const compat::Context&) const override {
        return compat::Response::fail(m_failureKind, m_name + " failed", compat::Effect::None);
      }

     private:
      std::string m_name;
      compat::Support m_support;
      compat::ErrorKind m_failureKind;
    };

    core::VolumeInfo cDrive;
    cDrive.driveLetter = "C:";
    cDrive.volumeName = R"(\\?\Volume{11111111-2222-3333-4444-555555555555}\)";
    cDrive.fileSystem = "NTFS";
    cDrive.support = core::VolumeSupport::Supported;
    cDrive.physical = {true, true};

    // Uninstalled UWF on Windows 10/11: WMI namespace missing (Unsupported),
    // CSP DLL exists (Unknown) and reports NotFound/Unsupported on activation,
    // Native UWF backend missing (Unsupported).
    for (const auto cspError : {compat::ErrorKind::Unsupported, compat::ErrorKind::NotFound}) {
      auto router = std::make_shared<compat::FallbackUwf>(std::vector<std::shared_ptr<compat::Backend>>{
          std::make_shared<StubBackend>("WMI", compat::Support::Unsupported, compat::ErrorKind::Unsupported),
          std::make_shared<StubBackend>("CSP", compat::Support::Unknown, cspError),
          std::make_shared<StubBackend>("Native", compat::Support::Unsupported, compat::ErrorKind::Unsupported),
      });
      auto system = std::make_shared<app::PrecheckedUwf>(std::move(router));
      QCOMPARE(app::resolveUwfCapability(*system, true), app::UwfCapability::Available);
      auto volumes = std::make_shared<RecordingVolumes>();
      volumes->seeded = {cDrive};
      const auto source = app::uwfApplicationStateSource(system, volumes, true);
      const auto state = source->readOperation()({});
      QVERIFY(!state.snapshot.uwfAvailable);
      QCOMPARE(source->uwfCapability(), app::UwfCapability::Unavailable);
      QCOMPARE(state.snapshot.unavailableReason, std::string("UWF is not registered"));
      QCOMPARE(state.volumes.size(), std::size_t{1});
      QCOMPARE(state.volumes.front().driveLetter, std::string("C:"));
      const auto republished = source->publishedOperation()({});
      QVERIFY(!republished.snapshot.uwfAvailable);
      QCOMPARE(republished.volumes.size(), std::size_t{1});
    }

    // Transient communication failures (whether WMI RPC Unavailable, Native
    // Unavailable, or CSP RPC Unavailable while WMI reports Unsupported) must
    // still fail instead of pretending UWF is not installed.
    for (const auto wmiSupport : {compat::Support::Unavailable, compat::Support::Unsupported}) {
      auto transientRouter = std::make_shared<compat::FallbackUwf>(std::vector<std::shared_ptr<compat::Backend>>{
          std::make_shared<StubBackend>("WMI", wmiSupport,
                                        wmiSupport == compat::Support::Unsupported ? compat::ErrorKind::Unsupported : compat::ErrorKind::Unavailable),
          std::make_shared<StubBackend>("CSP", compat::Support::Unknown, compat::ErrorKind::Unavailable),
          std::make_shared<StubBackend>("Native", compat::Support::Unsupported, compat::ErrorKind::Unsupported),
      });
      auto transientSystem = std::make_shared<app::PrecheckedUwf>(std::move(transientRouter));
      auto volumes = std::make_shared<RecordingVolumes>();
      volumes->seeded = {cDrive};
      const auto source = app::uwfApplicationStateSource(transientSystem, volumes, true);
      expectReadFailure(source->readOperation(), app::OperationFailureKind::Unavailable);
      QCOMPARE(source->uwfCapability(), app::UwfCapability::Available);
    }

    // After a refresh detects host-absent UWF, a subsequent readOperation must
    // still re-probe and recover if the component becomes available (no permanent latch).
    {
      auto backend = std::make_shared<uwf::simulation::FakeUwfBackend>();
      backend->setCapability(compat::GetBoolean{compat::BooleanProperty::FilterEnabled, compat::Session::Current},
                             {compat::Support::Unknown, "deferred"});
      backend->inject({.request = compat::GetBoolean{compat::BooleanProperty::FilterEnabled, compat::Session::Current},
                       .operation = {},
                       .kind = compat::ErrorKind::Unsupported,
                       .message = "UWF provider absent"});
      auto system = std::make_shared<app::PrecheckedUwf>(backend);
      auto volumes = std::make_shared<RecordingVolumes>();
      volumes->seeded = {cDrive};
      const auto source = app::uwfApplicationStateSource(system, volumes, true);
      const auto unavailable = source->readOperation()({});
      QVERIFY(!unavailable.snapshot.uwfAvailable);
      QCOMPARE(source->uwfCapability(), app::UwfCapability::Unavailable);

      backend->setCapability(compat::GetBoolean{compat::BooleanProperty::FilterEnabled, compat::Session::Current},
                             {compat::Support::Supported, {}});
      const auto recovered = source->readOperation()({});
      QVERIFY(recovered.snapshot.uwfAvailable);
      QCOMPARE(source->uwfCapability(), app::UwfCapability::Available);
    }
  }
  void filterReadableWithUnsupportedVolumesDoesNotDowngradeHostAvailability() {
    auto backend = std::make_shared<uwf::simulation::FakeUwfBackend>();
    const compat::Capability unsupported{compat::Support::Unsupported, "volume inventory unsupported"};
    backend->setCapability(compat::GetVolumes{compat::Session::Current}, unsupported);
    backend->setCapability(compat::GetVolumes{compat::Session::Next}, unsupported);
    auto system = std::make_shared<app::PrecheckedUwf>(backend);
    auto volumes = std::make_shared<RecordingVolumes>();
    const auto source = app::uwfApplicationStateSource(system, volumes, true);
    backend->clearTrace();
    QCOMPARE(source->observedUwfCapability(), std::nullopt);
    QVERIFY(backend->trace().empty());

    expectReadFailure(source->readOperation(), app::OperationFailureKind::Unsupported);
    QCOMPARE(system->state().componentAvailable, std::optional<bool>{true});
    QCOMPARE(source->observedUwfCapability(), std::optional{app::UwfCapability::Available});
    QCOMPARE(source->uwfCapability(), app::UwfCapability::Available);
  }
  void publishedOperationNeverProbesBackend() {
    class ProbeCountingBackend final : public compat::Backend {
     public:
      mutable int probes = 0;
      mutable int dispatches = 0;
      std::string name() const override { return "Counting"; }
      compat::Capability probeImpl(const compat::Request&) const override {
        ++probes;
        return {compat::Support::Supported, {}};
      }
      compat::Response dispatch(const compat::Request&, const compat::Context&) const override {
        ++dispatches;
        return compat::Response::fail(compat::ErrorKind::Unavailable, "unexpected dispatch");
      }
    };
    auto backend = std::make_shared<ProbeCountingBackend>();
    auto system = std::make_shared<app::PrecheckedUwf>(backend);
    auto volumes = std::make_shared<RecordingVolumes>();
    const auto source = app::uwfApplicationStateSource(system, volumes, true);
    // Even before any refresh settles (componentAvailable unknown), publishedOperation
    // must project strictly from memory without probing or dispatching to the backend.
    expectReadFailure(source->publishedOperation(), app::OperationFailureKind::Unavailable);
    QCOMPARE(backend->probes, 0);
    QCOMPARE(backend->dispatches, 0);
  }
  void overlayUsageSamplingFailureStillPublishesConfigurationWhileCancellationStillThrows() {
    auto backend = std::make_shared<uwf::simulation::FakeUwfBackend>();
    auto seeded = backend->snapshot();
    seeded.current.filterEnabled = true;
    seeded.runtime.diagnostics.usageOverride = compat::OverlayUsage{.consumptionMb = 256, .availableMb = 768};
    backend->seed(std::move(seeded));
    const auto system = uwf::simulation::makeSimulatedUwf(backend);
    const auto volumes = std::make_shared<RecordingVolumes>();
    const auto source = app::uwfApplicationStateSource(system, volumes, true);

    // First refresh fails only on GetOverlayUsage: configuration still publishes,
    // overlayUsageSampled is false, and overlayUsageError preserves the error.
    backend->inject({.request = compat::GetOverlayUsage{},
                     .operation = {},
                     .kind = compat::ErrorKind::Unavailable,
                     .message = "Overlay usage WMI query timed out"});
    source->primeStartup({});
    const auto primed = source->readOperation()({});
    QVERIFY(primed.snapshot.uwfAvailable);
    QVERIFY(!primed.overlayUsageSampled);
    QVERIFY(primed.overlayUsageError.has_value());
    QVERIFY(primed.overlayUsageError->find("Overlay usage WMI query timed out") != std::string::npos);

    // Subsequent successful refresh recovers live usage sampling.
    const auto healthy = source->readOperation()({});
    QVERIFY(healthy.snapshot.uwfAvailable);
    QVERIFY(healthy.overlayUsageSampled);
    QVERIFY(!healthy.overlayUsageError.has_value());
    QCOMPARE(healthy.snapshot.runtime.currentConsumptionMb, std::uint32_t{256});

    // A later GetOverlayUsage failure retains prior usage numbers in snapshot,
    // keeps overlayUsageSampled false, and records the new failure.
    backend->inject({.request = compat::GetOverlayUsage{},
                     .operation = {},
                     .kind = compat::ErrorKind::Unavailable,
                     .message = "Transient overlay RPC failure"});
    const auto degraded = source->readOperation()({});
    QVERIFY(degraded.snapshot.uwfAvailable);
    QVERIFY(!degraded.overlayUsageSampled);
    QVERIFY(degraded.overlayUsageError.has_value());
    QVERIFY(degraded.overlayUsageError->find("Transient overlay RPC failure") != std::string::npos);
    QCOMPARE(degraded.snapshot.runtime.currentConsumptionMb, std::uint32_t{256});

    // Cancellation during GetOverlayUsage must still throw Canceled.
    backend->inject({.request = compat::GetOverlayUsage{},
                     .operation = {},
                     .kind = compat::ErrorKind::Canceled,
                     .message = "Overlay usage read canceled"});
    expectReadFailure(source->readOperation(), app::OperationFailureKind::Canceled);
  }
};
}  // namespace
QTEST_APPLESS_MAIN(UwfApplicationStateSourceTests)
#include "UwfApplicationStateSourceTests.moc"
