// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#include <QDateTime>
#include <QLocale>
#include <QScopeGuard>
#include <QTest>
#include <QThread>
#include <QThreadPool>
#include <QTimer>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <exception>
#include <limits>
#include <optional>
#include <stdexcept>
#include <stop_token>

#include "application/diagnostics/DiagnosticReportService.h"
#include "presentation/viewmodels/diagnostics/SystemInformationViewModel.h"
#include "support/app/WorkerGate.h"

namespace {
class MemorySystemInformationSource final : public uwf::app::SystemInformationSource {
 public:
  MemorySystemInformationSource() {
    version.family = uwf::app::WindowsFamily::Windows11;
    version.major = 10;
    version.build = 26100;
    version.productName = "Test Windows";
    hardwareInfo.cpuModel = "Injected CPU";
  }
  uint32_t totalRamMb() const override { return 8192; }
  QString systemDriveLetter() const override { return QStringLiteral("X:"); }
  const uwf::app::WindowsVersionInfo& windowsVersion() const override {
    ++versionReads;
    return version;
  }
  uwf::app::SystemHardwareInfo hardware(std::stop_token = {}) const override {
    const auto info = hardwareInfo;
    const auto error = hardwareFailure;
    if (++hardwareReads == 1 && firstHardwareReadGate) firstHardwareReadGate->wait();
    if (error) std::rethrow_exception(error);
    return info;
  }
  uwf::app::SystemDiagnosticFacts diagnostics() const override {
    ++diagnosticReads;
    return facts;
  }
  uwf::app::WindowsVersionInfo version;
  uwf::app::SystemHardwareInfo hardwareInfo;
  uwf::app::SystemDiagnosticFacts facts;
  std::exception_ptr hardwareFailure;
  std::shared_ptr<uwf::test::WorkerGate> firstHardwareReadGate;
  mutable int versionReads = 0;
  mutable int hardwareReads = 0;
  mutable int diagnosticReads = 0;
};
uwf::presentation::DiagnosticReportViewModel collectDocument(uwf::presentation::SystemInformationViewModel& model, uwf::app::DiagnosticReportContext context) {
  std::optional<uwf::presentation::DiagnosticReportViewModel> document;
  QObject receiver;
  QObject::connect(&model, &uwf::presentation::SystemInformationViewModel::diagnosticDocumentReady, &receiver, [&](const auto& result) { document = result; });
  model.loadDiagnosticDocument(std::move(context));
  if (!QTest::qWaitFor([&] { return document.has_value(); })) throw std::runtime_error("No diagnostic report received");
  return std::move(*document);
}
class SystemInformationViewModelTests final : public QObject {
  Q_OBJECT
 private slots:
  void summaryKeepsSystemMemoryAndGraphicsPriority_data() {
    QTest::addColumn<qulonglong>("bytes");
    QTest::addColumn<QString>("gpu");
    QTest::addColumn<QStringList>("expected");
    const QString system = QStringLiteral("Test Windows");
    QTest::newRow("unknown-hardware") << qulonglong{0} << QString{} << QStringList{system};
    QTest::newRow("below-rounding-boundary") << qulonglong{(1ULL << 29) - 1} << QString{} << QStringList{system};
    QTest::newRow("round-up-boundary") << qulonglong{1ULL << 29} << QString{} << QStringList{system, QStringLiteral("1G")};
    QTest::newRow("all-fields") << qulonglong{96ULL << 30} << QStringLiteral("NVIDIA GeForce RTX 5090")
                                << QStringList{system, QStringLiteral("96G"), QStringLiteral("RTX 5090")};
    QTest::newRow("amd") << qulonglong{0} << QStringLiteral("AMD Radeon RX 7900") << QStringList{system, QStringLiteral("RX 7900")};
    QTest::newRow("intel") << qulonglong{0} << QStringLiteral("Intel(R) Arc(TM) A770") << QStringList{system, QStringLiteral("Arc A770")};
    QTest::newRow("literal-adapter") << qulonglong{0} << QStringLiteral("<Custom & GPU>") << QStringList{system, QStringLiteral("<Custom & GPU>")};
    QTest::newRow("capacity-does-not-overflow") << std::numeric_limits<qulonglong>::max() << QString{} << QStringList{system, QStringLiteral("17179869184G")};
  }
  void summaryKeepsSystemMemoryAndGraphicsPriority() {
    QFETCH(qulonglong, bytes);
    QFETCH(QString, gpu);
    QFETCH(QStringList, expected);
    const auto sourceOwner = std::make_shared<MemorySystemInformationSource>();
    auto& source = *sourceOwner;
    source.hardwareInfo.totalMemoryBytes = bytes;
    source.hardwareInfo.graphicsAdapter.name = gpu.toStdString();
    uwf::presentation::SystemInformationViewModel model(sourceOwner);
    model.loadSummary();
    QTRY_COMPARE(model.summaryParts(), expected);
    source.version.productName.clear();
    model.loadSummary();
    QTRY_COMPARE(model.summaryParts().constFirst(), QStringLiteral("Windows"));
  }
  void hardwareReadsKeepTheEventLoopResponsive_data() {
    QTest::addColumn<bool>("report");
    QTest::newRow("startup-summary") << false;
    QTest::newRow("system-information") << true;
  }
  void hardwareReadsKeepTheEventLoopResponsive() {
    QFETCH(bool, report);
    const auto sourceOwner = std::make_shared<MemorySystemInformationSource>();
    auto& source = *sourceOwner;
    uwf::presentation::SystemInformationViewModel model(sourceOwner);
    QCOMPARE(source.hardwareReads, 0);
    QCOMPARE(source.versionReads, 0);
    QCOMPARE(source.diagnosticReads, 0);
    QCOMPARE(model.totalRamMb(), uint32_t{8192});
    QCOMPARE(model.systemDriveLetter(), QStringLiteral("X:"));
    source.firstHardwareReadGate = std::make_shared<uwf::test::WorkerGate>();
    const auto emitter = std::make_shared<std::atomic<QThread*>>(nullptr);
    const auto recordEmitter = [emitter] { emitter->store(QThread::currentThread()); };
    if (report) {
      connect(&model, &uwf::presentation::SystemInformationViewModel::diagnosticDocumentReady, &model, recordEmitter, Qt::DirectConnection);
      model.loadDiagnosticDocument({});
    } else {
      connect(&model, &uwf::presentation::SystemInformationViewModel::summaryChanged, &model, recordEmitter, Qt::DirectConnection);
      model.loadSummary();
    }
    QTRY_COMPARE(source.firstHardwareReadGate->started.load(), 1);
    bool eventDelivered = false;
    QTimer::singleShot(0, &model, [&] { eventDelivered = true; });
    QTRY_VERIFY(eventDelivered);
    QCOMPARE(source.firstHardwareReadGate->finished.load(), 0);
    QVERIFY(!emitter->load());
    QVERIFY(model.summaryParts().isEmpty());
    source.firstHardwareReadGate->release();
    QTRY_VERIFY(emitter->load());
    QCOMPARE(emitter->load(), QThread::currentThread());
    if (!report) QCOMPARE(model.summaryParts(), QStringList{QStringLiteral("Test Windows")});
    QCOMPARE(source.hardwareReads, 1);
    QCOMPARE(source.versionReads, report ? 0 : 1);
    QCOMPARE(source.diagnosticReads, report ? 1 : 0);
  }
  void newerDiagnosticHardwareUpdatesTheSummary_data() {
    QTest::addColumn<bool>("startupPending");
    QTest::newRow("startup-published") << false;
    QTest::newRow("startup-still-reading") << true;
  }
  void newerDiagnosticHardwareUpdatesTheSummary() {
    QFETCH(bool, startupPending);
    auto* pool = QThreadPool::globalInstance();
    const auto previousMaximum = pool->maxThreadCount();
    pool->setMaxThreadCount(std::max(2, previousMaximum));
    const auto restorePool = qScopeGuard([pool, previousMaximum] { pool->setMaxThreadCount(previousMaximum); });
    const auto source = std::make_shared<MemorySystemInformationSource>();
    source->facts.windows = source->version;
    source->firstHardwareReadGate = std::make_shared<uwf::test::WorkerGate>();
    uwf::presentation::SystemInformationViewModel model(source);
    model.loadSummary();
    QTRY_COMPARE(source->firstHardwareReadGate->started.load(), 1);
    if (!startupPending) {
      source->firstHardwareReadGate->release();
      QTRY_COMPARE(model.summaryParts(), QStringList{QStringLiteral("Test Windows")});
    }
    source->hardwareInfo.graphicsAdapter.name = "NVIDIA GeForce RTX 5090";
    const auto document = collectDocument(model, {});
    QVERIFY(document.report().contains(QStringLiteral("gpu.name = NVIDIA GeForce RTX 5090")));
    const QStringList expected{QStringLiteral("Test Windows"), QStringLiteral("RTX 5090")};
    QCOMPARE(model.summaryParts(), expected);
    source->firstHardwareReadGate->release();
    QTRY_VERIFY(pool->waitForDone(0));
    QCoreApplication::processEvents();
    QCOMPARE(model.summaryParts(), expected);
    QCOMPARE(source->hardwareReads, 2);
    source->hardwareFailure = std::make_exception_ptr(std::runtime_error("hardware unavailable"));
    QVERIFY(collectDocument(model, {}).partial());
    QCOMPARE(model.summaryParts(), expected);
  }
  void diagnosticReportUsesInjectedSystemAndApplicationFacts() {
    const auto sourceOwner = std::make_shared<MemorySystemInformationSource>();
    auto& source = *sourceOwner;
    source.facts.windows = source.version;
    source.facts.processId = 123;
    source.facts.uptimeMs = 4000;
    source.facts.architecture = QStringLiteral("test-architecture");
    source.facts.locale = QStringLiteral("test-locale");
    source.facts.timeZone = QStringLiteral("Test Zone (UTC+08:00)");
    source.facts.token.push_back({QStringLiteral("token.test"), QStringLiteral("injected")});
    source.hardwareInfo.totalMemoryBytes = 48ULL << 30;
    source.hardwareInfo.totalMemorySlots = 4;
    source.hardwareInfo.memoryModules = {{32ULL << 30, 6000, uwf::app::SmbiosMemoryType::DDR5}, {16ULL << 30, 0, static_cast<uwf::app::SmbiosMemoryType>(99)}};
    source.hardwareInfo.graphicsAdapter = {"Injected GPU", 12ULL << 30};
    uwf::presentation::SystemInformationViewModel model(sourceOwner);
    uwf::app::DiagnosticReportContext context;
    context.compatibilityMode = true;
    const QString report = collectDocument(model, context).report();
    QVERIFY(report.contains(QStringLiteral("windows.product = Test Windows")));
    QVERIFY(report.contains(QStringLiteral("process.id = 123")));
    QVERIFY(report.contains(QStringLiteral("system.architecture = test-architecture")));
    QVERIFY(report.contains(QStringLiteral("system.time_zone = Test Zone (UTC+08:00)")));
    QVERIFY(report.contains(QStringLiteral("token.test = injected")));
    QVERIFY(report.contains(QStringLiteral("compatibility_mode = yes")));
    for (const auto* field :
         {"cpu.model = Injected CPU", "memory.total_bytes = 51539607552", "memory.slots.total = 4", "memory.modules.count = 2",
          "memory.module.0.capacity_bytes = 34359738368", "memory.module.0.configured_speed_mt_per_second = 6000", "memory.module.0.type_smbios = 34",
          "memory.module.0.type = DDR5", "memory.module.1.capacity_bytes = 17179869184", "memory.module.1.configured_speed_mt_per_second = 0",
          "memory.module.1.type_smbios = 99", "memory.module.1.type = <empty>", "gpu.name = Injected GPU", "gpu.dedicated_memory_bytes = 12884901888"})
      QVERIFY2(report.contains(QString::fromLatin1(field)), field);
    QCOMPARE(source.diagnosticReads, 1);
    QCOMPARE(source.hardwareReads, 1);
  }
  void unobservedMemoryAndEnhancedModeFactsRenderAsUnknown() {
    const auto sourceOwner = std::make_shared<MemorySystemInformationSource>();
    sourceOwner->facts.windows = sourceOwner->version;
    sourceOwner->hardwareInfo.totalMemoryBytes = 16ULL << 30;
    sourceOwner->hardwareInfo.memoryModules.reset();
    sourceOwner->hardwareInfo.totalMemorySlots.reset();
    uwf::presentation::SystemInformationViewModel model(sourceOwner);
    uwf::app::EnhancedModeStatus enhanced;
    enhanced.statusReadError = QStringLiteral("SCM unavailable");
    const auto context = uwf::app::DiagnosticReportService::capture({.enhancedMode = &enhanced});
    const auto document = collectDocument(model, context);
    const QString report = document.report();
    QVERIFY(report.contains(QStringLiteral("capability = unknown")));
    QVERIFY(report.contains(QStringLiteral("memory.total_bytes = 17179869184")));
    QVERIFY(report.contains(QStringLiteral("memory.slots.total = unknown")));
    QVERIFY(report.contains(QStringLiteral("memory.modules.count = unknown")));
    QVERIFY(report.contains(QStringLiteral("state = unknown")));
    QVERIFY(report.contains(QStringLiteral("service.exists = unknown")));
    QVERIFY(report.contains(QStringLiteral("service.running = unknown")));
    QVERIFY(report.contains(QStringLiteral("service.contract_satisfied = unknown")));
    QVERIFY(report.contains(QStringLiteral("status.read_error = SCM unavailable")));
    QCOMPARE(document.sections()[3].fields[0].value, QStringLiteral("Unavailable"));

    // A transient SCM read failure after a confirmed healthy observation keeps
    // the observed state consistent with service.contract_satisfied while
    // recording status.read_error separately.
    auto observed = enhanced;
    auto& svc = observed.service.emplace();
    observed.state = uwf::app::EnhancedModeState::Enabled;
    svc.exists = svc.config.ownProcess = svc.config.automaticStart = svc.config.localSystemAccount = true;
    svc.runtime.running = svc.config.executableMatches = svc.config.preshutdownTimeoutConfigured = svc.config.requiredPrivilegesConfigured =
        svc.runtime.preshutdownAccepted = true;
    const auto observedContext = uwf::app::DiagnosticReportService::capture({.capability = uwf::app::UwfCapability::Available, .enhancedMode = &observed});
    const QString observedReport = collectDocument(model, observedContext).report();
    QVERIFY(observedReport.contains(QStringLiteral("state = enabled")));
    QVERIFY(observedReport.contains(QStringLiteral("service.contract_satisfied = yes")));
    QVERIFY(observedReport.contains(QStringLiteral("status.read_error = SCM unavailable")));
    QVERIFY(!observedReport.contains(QStringLiteral("state = repair-required")));
  }
  void hardwareFailurePreservesOtherDiagnosticFacts_data() {
    QTest::addColumn<bool>("standardException");
    QTest::newRow("standard-exception") << true;
    QTest::newRow("unexpected-exception") << false;
  }
  void hardwareFailurePreservesOtherDiagnosticFacts() {
    QFETCH(bool, standardException);
    const auto source = std::make_shared<MemorySystemInformationSource>();
    source->facts.windows = source->version;
    source->hardwareFailure = standardException ? std::make_exception_ptr(std::runtime_error("hardware source unavailable")) : std::make_exception_ptr(0);
    uwf::presentation::SystemInformationViewModel model(source);
    const auto document = collectDocument(model, {});
    QVERIFY(document.partial());
    const auto expected =
        standardException ? QStringLiteral("hardware source unavailable") : QStringLiteral("Unexpected error while reading hardware information");
    QVERIFY(document.report().contains(QStringLiteral("hardware.error = ") + expected));
    QVERIFY(document.report().contains(QStringLiteral("windows.product = Test Windows")));
    QVERIFY(document.report().contains(QStringLiteral("snapshot.available = no")));
    QVERIFY(document.report().contains(QStringLiteral("--- end log ---")));
    QVERIFY(!document.report().contains(QStringLiteral("cpu.model =")));
    QCOMPARE(source->hardwareReads, 1);
    QCOMPARE(source->diagnosticReads, 1);
    source->hardwareFailure = {};
    const auto refreshed = collectDocument(model, {});
    QVERIFY(!refreshed.partial());
    QVERIFY(refreshed.report().contains(QStringLiteral("cpu.model = Injected CPU")));
  }
  void capturedProtectionUsesPhysicalAddressesAndKeepsUnletteredIdentities_data() {
    QTest::addColumn<bool>("reusedLetterProtected");
    QTest::newRow("reused-letter-is-unprotected") << false;
    QTest::newRow("both-physical-volumes-are-protected") << true;
  }
  void capturedProtectionUsesPhysicalAddressesAndKeepsUnletteredIdentities() {
    QFETCH(bool, reusedLetterProtected);
    uwf::core::UwfSnapshot snapshot;
    snapshot.uwfAvailable = snapshot.elevated = true;
    snapshot.current.filter.enabled = true;
    const std::string first = "Volume{11111111-2222-3333-4444-555555555555}";
    const std::string second = "Volume{66666666-7777-8888-9999-aaaaaaaaaaaa}";
    const std::string unlettered = "Volume{bbbbbbbb-cccc-dddd-eeee-ffffffffffff}";
    snapshot.current.volumes = {{.volumeName = first, .driveLetter = "D:", .isProtected = true, .physicalDriveLetter = "E:"},
                                {.volumeName = second, .driveLetter = "D:", .isProtected = reusedLetterProtected, .physicalDriveLetter = "D:"},
                                {.volumeName = unlettered, .driveLetter = "F:", .isProtected = true, .physicalDriveLetter = std::string{}}};
    const auto context = uwf::app::DiagnosticReportService::capture({.capability = uwf::app::UwfCapability::Available, .snapshot = &snapshot});
    QStringList expected{QStringLiteral("E:")};
    if (reusedLetterProtected) expected.append(QStringLiteral("D:"));
    expected.append(QString::fromStdString(unlettered));
    QVERIFY(context.uwf.snapshot.has_value());
    QCOMPARE(context.uwf.snapshot->protectedVolumes, expected);
    const auto source = std::make_shared<MemorySystemInformationSource>();
    source->facts.windows = source->version;
    uwf::presentation::SystemInformationViewModel model(source);
    const auto document = collectDocument(model, context);
    QCOMPARE(document.sections()[2].fields[2].value, expected.join(QStringLiteral(" · ")));
  }
  void overviewUsesTypedFactsAndKeepsTheFullReport() {
    const auto sourceOwner = std::make_shared<MemorySystemInformationSource>();
    auto& source = *sourceOwner;
    source.version.productName = "<b>Literal system & name</b>";
    source.facts.windows = source.version;
    source.facts.architecture = QStringLiteral("x64");
    uwf::app::DiagnosticReportContext context;
    auto& uwfSnap = context.uwf.snapshot.emplace();
    uwfSnap.uwfAvailable = uwfSnap.elevated = true;
    uwfSnap.current.filterEnabled = true;
    uwfSnap.current.overlayType = QStringLiteral("ram");
    uwfSnap.overlayUsage.consumptionMb = 1024;
    uwfSnap.overlayUsage.availableMb = 3072;
    uwfSnap.protectedVolumes = {QStringLiteral("X:")};
    uwf::app::EnhancedModeStatus enhanced;
    auto& enhancedSvc = enhanced.service.emplace();
    enhancedSvc.exists = enhancedSvc.runtime.running = true;
    enhancedSvc.config.localSystemAccount = true;
    enhanced.agentState = uwf::app::EnhancedModeAgentState::Connected;
    context.enhancedMode = enhanced;
    uwf::presentation::SystemInformationViewModel model(sourceOwner);
    const auto document = collectDocument(model, context);
    QVERIFY(!document.partial());
    QCOMPARE(document.sections().size(), 4);
    QCOMPARE(document.sections()[0].fields[0].value, QStringLiteral("<b>Literal system & name</b>"));
    QCOMPARE(document.sections()[0].fields[2].value, QStringLiteral("8 GB"));
    QCOMPARE(document.sections()[2].fields[1].value, QStringLiteral("%L1 / %L2 MB").arg(1024).arg(4096));
    QCOMPARE(document.sections()[2].fields[2].value, QStringLiteral("X:"));
    QCOMPARE(document.sections()[3].fields[1].value, QStringLiteral("LocalSystem"));
    QVERIFY(document.report().contains(QStringLiteral("current.filter.enabled = yes")));
    QVERIFY(document.report().contains(QStringLiteral("windows.product = <b>Literal system & name</b>")));
    QCOMPARE(source.diagnosticReads, 1);
    source.facts.windows.reset();
    source.facts.windowsError = QStringLiteral("diagnostic source failure");
    const auto partial = collectDocument(model, {});
    QVERIFY(partial.partial());
    QCOMPARE(partial.sections()[0].fields[0].value, QStringLiteral("Unavailable"));
    QVERIFY(partial.report().contains(source.facts.windowsError));
  }
  void unavailableWindowsVersionKeepsTheReportedFailure() {
    const auto sourceOwner = std::make_shared<MemorySystemInformationSource>();
    auto& source = *sourceOwner;
    source.facts.windowsError = QStringLiteral("version access denied");
    uwf::presentation::SystemInformationViewModel model(sourceOwner);
    const QString report = collectDocument(model, {}).report();
    QVERIFY(report.contains(QStringLiteral("windows.error = version access denied")));
    QVERIFY(!report.contains(QStringLiteral("windows.product =")));
    QVERIFY(report.contains(QStringLiteral("snapshot.available = no")));
  }
  void staleOverlayUsageIsReportedAsLastObservedWithTimestampAndError() {
    const auto sourceOwner = std::make_shared<MemorySystemInformationSource>();
    sourceOwner->facts.windows = sourceOwner->version;
    uwf::core::UwfSnapshot snapshot;
    snapshot.uwfAvailable = true;
    snapshot.elevated = true;
    snapshot.current.filter.enabled = true;
    snapshot.current.overlay.type = uwf::core::OverlayType::RAM;
    snapshot.runtime = {.availableSpaceMb = 900, .currentConsumptionMb = 100};
    uwf::app::OverlayUsageState live = uwf::app::OverlayUsageEnabled{{.availableSpaceMb = 580, .currentConsumptionMb = 420}, snapshot.current.overlay};
    uwf::app::observeOverlayUsageSuccess(live, std::chrono::system_clock::time_point{std::chrono::milliseconds{1700000000000LL}});
    uwf::app::observeOverlayUsageFailure(live, "WMI overlay query timed out");

    const auto context =
        uwf::app::DiagnosticReportService::capture({.capability = uwf::app::UwfCapability::Available, .snapshot = &snapshot, .liveUsage = &live});
    QVERIFY(context.uwf.snapshot.has_value());
    QVERIFY(context.uwf.snapshot->overlayUsage.stale);
    QCOMPARE(context.uwf.snapshot->overlayUsage.consumptionMb, std::uint32_t{420});
    QCOMPARE(context.uwf.snapshot->overlayUsage.availableMb, std::uint32_t{580});
    QVERIFY(!context.uwf.snapshot->overlayUsage.lastSuccessUtc.isEmpty());
    QCOMPARE(context.uwf.snapshot->overlayUsage.error, QStringLiteral("WMI overlay query timed out"));

    uwf::presentation::SystemInformationViewModel model(sourceOwner);
    const auto document = collectDocument(model, context);
    QCOMPARE(document.sections()[2].fields[1].label, QStringLiteral("Last observed usage"));
    QVERIFY(document.sections()[2].fields[1].value.startsWith(QStringLiteral("~ ")));
    const QString expectedLocal =
        QLocale::c().toString(QDateTime::fromMSecsSinceEpoch(1700000000000LL).toLocalTime(), QStringLiteral("yyyy/MM/dd HH:mm"));
    QVERIFY2(document.sections()[2].fields[1].value.contains(expectedLocal), qPrintable(document.sections()[2].fields[1].value));
    QVERIFY2(!document.sections()[2].fields[1].value.contains(u'T'), qPrintable(document.sections()[2].fields[1].value));
    QCOMPARE(document.sections()[2].fields.size(), 4);
    QCOMPARE(document.sections()[2].fields[3].label, QStringLiteral("Usage refresh error"));
    QCOMPARE(document.sections()[2].fields[3].value, QStringLiteral("WMI overlay query timed out"));
    QVERIFY(document.report().contains(QStringLiteral("runtime.overlay_usage_stale = yes")));
    QVERIFY(document.report().contains(QStringLiteral("runtime.overlay_usage_last_success_utc = 2023-11-14T22:13:20.000Z")));
    QVERIFY(document.report().contains(QStringLiteral("runtime.overlay_usage_error = WMI overlay query timed out")));
  }
  void overviewUsesCapabilityFallbackAgentStateAndInitialOverlayUsageError() {
    const auto sourceOwner = std::make_shared<MemorySystemInformationSource>();
    sourceOwner->facts.windows = sourceOwner->version;
    uwf::presentation::SystemInformationViewModel model(sourceOwner);

    // 1. Confirmed UWF capability without a complete snapshot and Unobserved UI agent.
    {
      uwf::app::EnhancedModeStatus enhanced;
      enhanced.agentState = uwf::app::EnhancedModeAgentState::Unobserved;
      const auto context = uwf::app::DiagnosticReportService::capture({.capability = uwf::app::UwfCapability::Available, .enhancedMode = &enhanced});
      const auto document = collectDocument(model, context);
      QCOMPARE(document.sections()[1].fields[1].value, QStringLiteral("Available"));
      QCOMPARE(document.sections()[3].fields[2].value, QStringLiteral("Unknown"));
    }
    // 2. Unavailable UWF capability and Disconnected UI agent.
    {
      uwf::app::EnhancedModeStatus enhanced;
      enhanced.agentState = uwf::app::EnhancedModeAgentState::Disconnected;
      const auto context = uwf::app::DiagnosticReportService::capture({.capability = uwf::app::UwfCapability::Unavailable, .enhancedMode = &enhanced});
      const auto document = collectDocument(model, context);
      QCOMPARE(document.sections()[1].fields[1].value, QStringLiteral("Unavailable"));
      QCOMPARE(document.sections()[3].fields[2].value, QStringLiteral("Not connected"));
    }
    // 3. Initial overlay usage failure surfaces Unavailable + Usage refresh error, never 0 / 0 MB.
    {
      uwf::core::UwfSnapshot snapshot;
      snapshot.uwfAvailable = true;
      snapshot.elevated = true;
      snapshot.current.filter.enabled = true;
      snapshot.current.overlay.type = uwf::core::OverlayType::RAM;
      uwf::app::OverlayUsageState live{uwf::app::OverlayUsageUnavailable{}};
      uwf::app::observeOverlayUsageFailure(live, "initial usage read failed");
      const auto context =
        uwf::app::DiagnosticReportService::capture({.capability = uwf::app::UwfCapability::Available, .snapshot = &snapshot, .liveUsage = &live});
      const auto document = collectDocument(model, context);
      QCOMPARE(document.sections()[2].fields[1].label, QStringLiteral("Current usage"));
      QCOMPARE(document.sections()[2].fields[1].value, QStringLiteral("Unavailable"));
      QCOMPARE(document.sections()[2].fields.size(), 4);
      QCOMPARE(document.sections()[2].fields[3].label, QStringLiteral("Usage refresh error"));
      QCOMPARE(document.sections()[2].fields[3].value, QStringLiteral("initial usage read failed"));
    }
    // 4. Disabled filter reports Filter is disabled.
    {
      uwf::core::UwfSnapshot snapshot;
      snapshot.uwfAvailable = true;
      snapshot.elevated = true;
      snapshot.current.filter.enabled = false;
      uwf::app::OverlayUsageState live{uwf::app::OverlayUsageDisabled{}};
      const auto context =
        uwf::app::DiagnosticReportService::capture({.capability = uwf::app::UwfCapability::Available, .snapshot = &snapshot, .liveUsage = &live});
      const auto document = collectDocument(model, context);
      QCOMPARE(document.sections()[2].fields[1].value, QStringLiteral("Filter is disabled"));
    }
  }
  void reportIncludesRefreshFailureNextVolumesRuntimeThresholdsAndVisibleMemory() {
    const auto sourceOwner = std::make_shared<MemorySystemInformationSource>();
    sourceOwner->facts.windows = sourceOwner->version;
    sourceOwner->hardwareInfo.totalMemoryBytes = 32ULL << 30;
    sourceOwner->hardwareInfo.visibleMemoryBytes = 31ULL << 30;
    uwf::presentation::SystemInformationViewModel model(sourceOwner);

    uwf::core::UwfSnapshot snap;
    snap.uwfAvailable = true;
    snap.elevated = true;
    snap.current.filter.enabled = true;
    snap.current.overlay = {uwf::core::OverlayType::RAM, 2048, 512, 1024};
    snap.next.filter.enabled = true;
    snap.next.overlay = snap.current.overlay;
    snap.next.volumes = {{"Volume{1}", "C:", true, uwf::core::VolumeBinding::DriveLetter, std::string{"C:"}},
                         {"Volume{2}", "D:", true, uwf::core::VolumeBinding::DriveLetter, std::string{"D:"}}};
    const auto context = uwf::app::DiagnosticReportService::capture(
        {.capability = uwf::app::UwfCapability::Available, .snapshot = &snap, .refreshFailure = QStringLiteral("WMI timeout during refresh")});
    const auto document = collectDocument(model, context);
    const QString report = document.report();
    QVERIFY(report.contains(QStringLiteral("memory.visible_bytes = 33285996544")));
    QVERIFY(report.contains(QStringLiteral("runtime.overlay_warning_mb = 512")));
    QVERIFY(report.contains(QStringLiteral("runtime.overlay_critical_mb = 1024")));
    QVERIFY(report.contains(QStringLiteral("next.protected_volumes = C:, D:")));
    QVERIFY(report.contains(QStringLiteral("refresh.failure = WMI timeout during refresh")));
    bool sawRefreshFailureField = false;
    for (const auto& field : document.sections()[2].fields) {
      if (field.label == QStringLiteral("Last refresh error") && field.value == QStringLiteral("WMI timeout during refresh")) sawRefreshFailureField = true;
    }
    QVERIFY(sawRefreshFailureField);
  }
};
}  // namespace
QTEST_GUILESS_MAIN(SystemInformationViewModelTests)
#include "SystemInformationViewModelTests.moc"
