// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
// clang-format off
#include <qt_windows.h>
#include <objbase.h>
// clang-format on

#include <QScopeGuard>
#include <QTest>
#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <exception>
#include <future>
#include <memory>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <stop_token>
#include <string>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>

#include "infrastructure/windows/management/wmi/MtaWmiOperations.h"
#include "support/windows/RecordingWmiOperations.h"
#include "infrastructure/windows/execution/MtaExecutor.h"
#include "infrastructure/windows/management/csp/DmCspTransport.h"

namespace {
using namespace uwf;
using windows::MtaExecutor;
using namespace windows::wmi;
constexpr auto waitLimit = std::chrono::seconds{5};
enum class CallerApartment { Uninitialized, Sta, Mta };
enum class Port { Executor, WmiQuery, CspAvailable, CspProcess };
enum class FailureStage { Factory, Call };
constexpr std::array callers{std::pair{CallerApartment::Uninitialized, "uninitialized"}, std::pair{CallerApartment::Sta, "sta"},
                             std::pair{CallerApartment::Mta, "mta"}};
constexpr std::array ports{std::pair{Port::Executor, "executor"}, std::pair{Port::WmiQuery, "wmi-query"},
                           std::pair{Port::CspAvailable, "csp-available"}, std::pair{Port::CspProcess, "csp-process"}};

struct Apartment {
  HRESULT status;
  APTTYPE type = APTTYPE_CURRENT;
  APTTYPEQUALIFIER qualifier = APTTYPEQUALIFIER_NONE;
};
Apartment apartment() {
  Apartment result{};
  result.status = CoGetApartmentType(&result.type, &result.qualifier);
  return result;
}
struct CallerResult {
  HRESULT initialized = S_OK;
  Apartment before{}, after{};
  DWORD thread = 0;
  std::exception_ptr failure;
};
template <typename Work>
CallerResult callFrom(const CallerApartment requested, Work work) {
  CallerResult result;
  std::jthread caller([&] {
    result.thread = GetCurrentThreadId();
    const bool initialize = requested != CallerApartment::Uninitialized;
    if (initialize) result.initialized = CoInitializeEx(nullptr, requested == CallerApartment::Sta ? COINIT_APARTMENTTHREADED : COINIT_MULTITHREADED);
    const auto cleanup = qScopeGuard([&] {
      if (initialize && SUCCEEDED(result.initialized)) CoUninitialize();
    });
    result.before = apartment();
    try {
      if (FAILED(result.initialized)) throw std::system_error(static_cast<int>(result.initialized), std::system_category(), "initialize test caller COM");
      work();
    } catch (...) {
      result.failure = std::current_exception();
    }
    result.after = apartment();
  });
  caller.join();
  return result;
}

class Gate final {
 public:
  void enter() {
    std::unique_lock lock(m_mutex);
    ++m_active;
    m_changed.notify_all();
    m_changed.wait_for(lock, waitLimit, [&] { return m_released; });
    --m_active;
    m_changed.notify_all();
  }
  bool waitFor(const int count) {
    std::unique_lock lock(m_mutex);
    return m_changed.wait_for(lock, waitLimit, [&] { return m_active >= count; });
  }
  void release() {
    const std::scoped_lock lock(m_mutex);
    m_released = true;
    m_changed.notify_all();
  }

 private:
  std::mutex m_mutex;
  std::condition_variable m_changed;
  int m_active = 0;
  bool m_released = false;
};

struct Event {
  std::string name;
  Apartment com;
  DWORD thread;
  bool ownedWorker;
  bool copiedArguments = true;
};
struct Trace {
  std::mutex mutex;
  std::vector<Event> events;
  std::atomic<const QString*> callerXml{nullptr};
  std::atomic<const QStringList*> callerFilter{nullptr};
  QString receivedXml;
  QStringList receivedFilter;
  std::shared_ptr<Gate> gate;

  void record(std::string name, MtaExecutor* executor, const bool copied = true) {
    Event event{std::move(name), apartment(), GetCurrentThreadId(), executor->isCurrentThread(), copied};
    const std::scoped_lock lock(mutex);
    events.push_back(std::move(event));
  }
  std::vector<Event> snapshot() {
    const std::scoped_lock lock(mutex);
    return events;
  }
};

class MemoryTransport final : public windows::csp::DmCspTransport {
 public:
  MemoryTransport(std::shared_ptr<Trace> trace, MtaExecutor* executor, std::exception_ptr failure = {})
      : m_trace(std::move(trace)), m_executor(executor), m_failure(std::move(failure)) {
    m_trace->record("created", m_executor);
  }
  ~MemoryTransport() override { m_trace->record("destroyed", m_executor); }
  windows::csp::DmCspAvailability availability() const override {
    m_trace->record("available", m_executor);
    if (m_failure) std::rethrow_exception(m_failure);
    return windows::csp::DmCspAvailability::Available;
  }
  windows::csp::DmCspReply process(const QString& xml, const QStringList& allowed) override {
    m_trace->record("process", m_executor, &xml != m_trace->callerXml.load() && &allowed != m_trace->callerFilter.load());
    {
      const std::scoped_lock lock(m_trace->mutex);
      m_trace->receivedXml = xml;
      m_trace->receivedFilter = allowed;
    }
    if (m_trace->gate) m_trace->gate->enter();
    if (m_failure) std::rethrow_exception(m_failure);
    return {0x80070005, xml, QStringLiteral("original transport detail"), true};
  }

 private:
  std::shared_ptr<Trace> m_trace;
  MtaExecutor* m_executor;
  std::exception_ptr m_failure;
};

struct PortResult {
  int value = 0;
  bool available = false;
  windows::csp::DmCspReply reply;
};
PortResult usePort(const Port port, const std::shared_ptr<MtaExecutor>& executor, const std::shared_ptr<Trace>& trace,
                   const std::optional<FailureStage> stage = {}, const std::exception_ptr failure = {}) {
  PortResult result;
  const auto callFailure = stage == FailureStage::Call ? failure : std::exception_ptr{};
  if (port == Port::Executor) {
    result.value = executor->invoke([&] {
      trace->record("invoke", executor.get());
      if (callFailure) std::rethrow_exception(callFailure);
      return 42;
    });
  } else if (port == Port::WmiQuery) {
    test::native::RecordingWmiOperations session;
    session.queryResults.push_back({});
    session.queryFailure = callFailure;
    session.workerAccessObserver = [&] {
      trace->record("session", executor.get());
      if (stage == FailureStage::Factory) std::rethrow_exception(failure);
    };
    const std::stop_source callerStop;
    session.queryObserver = [&](std::stop_token stop) {
      if (stop != callerStop.get_token()) throw std::logic_error("MTA query lost its caller's cancellation token");
      trace->record("query", executor.get());
    };
    const auto transport = mtaWmiOperations(session.threadAccessor(), executor);
    (void)transport->queryInstances("SELECT * FROM UWF_Volume", callerStop.get_token());
  } else {
    auto transport = windows::csp::createMtaDmCspTransport(
        [&] {
          trace->record("factory", executor.get());
          if (stage == FailureStage::Factory) std::rethrow_exception(failure);
          return std::make_unique<MemoryTransport>(trace, executor.get(), callFailure);
        },
        executor);
    const QString xml = QStringLiteral("<memory-request value='owned'/>");
    const QStringList filters{QStringLiteral("UnifiedWriteFilter"), QStringLiteral("memory-filter")};
    trace->callerXml = &xml;
    trace->callerFilter = &filters;
    if (port == Port::CspAvailable)
      result.available = transport->available();
    else
      result.reply = transport->process(xml, filters);
  }
  return result;
}

void checkCaller(const CallerResult& caller, const CallerApartment requested) {
  QVERIFY(SUCCEEDED(caller.initialized));
  if (requested != CallerApartment::Uninitialized) QCOMPARE(caller.before.status, S_OK);
  if (requested == CallerApartment::Sta) QVERIFY(caller.before.type == APTTYPE_STA || caller.before.type == APTTYPE_MAINSTA);
  if (requested == CallerApartment::Mta) QCOMPARE(caller.before.type, APTTYPE_MTA);
  QCOMPARE(caller.after.status, caller.before.status);
  QCOMPARE(caller.after.type, caller.before.type);
  QCOMPARE(caller.after.qualifier, caller.before.qualifier);
}
void checkWorkers(const std::vector<Event>& events, const DWORD callerThread = 0) {
  QVERIFY(!events.empty());
  for (const auto& event : events) {
    QCOMPARE(event.com.status, S_OK);
    QCOMPARE(event.com.type, APTTYPE_MTA);
    QVERIFY(event.ownedWorker);
    QVERIFY(event.copiedArguments);
    if (callerThread) QVERIFY(event.thread != callerThread);
  }
}
std::size_t countEvents(const std::vector<Event>& events, const std::string& name) {
  return static_cast<std::size_t>(std::ranges::count(events, name, &Event::name));
}

void verifyPreservedException(const std::exception_ptr& observed, const std::exception_ptr& original) {
  QVERIFY(observed != nullptr);
#if !defined(_MSC_VER)
  // Itanium ABI reference-counts exception_ptr across rethrow_exception.
  QVERIFY(observed == original);
#endif
  // Verify exact dynamic type, error_code, and message survive across the MTA
  // boundary on every ABI (MSVC vcruntime copies the SEH record on rethrow).
  struct Signature {
    std::string type;
    std::optional<std::error_code> code;
    std::string what;
    bool operator==(const Signature&) const = default;
  };
  const auto describe = [](const std::exception_ptr& error) -> Signature {
    try {
      std::rethrow_exception(error);
    } catch (const std::system_error& e) {
      return {typeid(e).name(), e.code(), e.what()};
    } catch (const std::exception& e) {
      return {typeid(e).name(), std::nullopt, e.what()};
    }
  };
  QVERIFY(describe(observed) == describe(original));
}

class MtaExecutionTests final : public QObject {
  Q_OBJECT
 private slots:
  void publicPortsPreserveCallerApartmentsAndOwnTheirResources_data() {
    QTest::addColumn<CallerApartment>("caller");
    QTest::addColumn<Port>("port");
    for (const auto& [caller, callerName] : callers)
      for (const auto& [port, portName] : ports) QTest::newRow(qPrintable(QStringLiteral("%1/%2").arg(callerName, portName))) << caller << port;
  }
  void publicPortsPreserveCallerApartmentsAndOwnTheirResources() {
    QFETCH(CallerApartment, caller);
    QFETCH(Port, port);
    auto executor = std::make_shared<MtaExecutor>(2);
    auto trace = std::make_shared<Trace>();
    PortResult result;
    const auto observed = callFrom(caller, [&] { result = usePort(port, executor, trace); });
    checkCaller(observed, caller);
    QVERIFY(!observed.failure);
    const auto events = trace->snapshot();
    checkWorkers(events, observed.thread);
    const bool csp = port == Port::CspAvailable || port == Port::CspProcess;
    QCOMPARE(events.size(), csp ? std::size_t{4} : port == Port::WmiQuery ? std::size_t{2} : std::size_t{1});
    QCOMPARE(countEvents(events, "created"), std::size_t(csp));
    QCOMPARE(countEvents(events, "destroyed"), std::size_t(csp));
    if (port == Port::WmiQuery) QCOMPARE(countEvents(events, "query"), std::size_t{1});
    if (port == Port::Executor) QCOMPARE(result.value, 42);
    if (port == Port::CspAvailable) QVERIFY(result.available);
    if (port == Port::CspProcess) {
      QCOMPARE(trace->receivedXml, QStringLiteral("<memory-request value='owned'/>"));
      QCOMPARE(trace->receivedFilter, QStringList({QStringLiteral("UnifiedWriteFilter"), QStringLiteral("memory-filter")}));
      QCOMPARE(result.reply.xml, trace->receivedXml);
      QCOMPARE(result.reply.hresult, std::uint32_t{0x80070005});
      QCOMPARE(result.reply.extendedError, QStringLiteral("original transport detail"));
      QVERIFY(result.reply.invoked);
    }
  }

  void factoryAndCallExceptionsRetainIdentityWithoutReplay_data() {
    QTest::addColumn<CallerApartment>("caller");
    QTest::addColumn<Port>("port");
    QTest::addColumn<FailureStage>("stage");
    for (const auto& [caller, callerName] : callers)
      for (const auto& [port, portName] : ports)
        for (const auto stage : {FailureStage::Factory, FailureStage::Call}) {
          if (stage == FailureStage::Factory && port != Port::WmiQuery && port != Port::CspProcess) continue;
          QTest::newRow(qPrintable(QStringLiteral("%1/%2/%3").arg(callerName, portName, stage == FailureStage::Factory ? "factory" : "call")))
              << caller << port << stage;
        }
  }
  void factoryAndCallExceptionsRetainIdentityWithoutReplay() {
    QFETCH(CallerApartment, caller);
    QFETCH(Port, port);
    QFETCH(FailureStage, stage);
    auto executor = std::make_shared<MtaExecutor>(2);
    auto trace = std::make_shared<Trace>();
    const auto original = std::make_exception_ptr(std::system_error(std::make_error_code(std::errc::permission_denied), "original-memory-failure"));
    const auto observed = callFrom(caller, [&] { static_cast<void>(usePort(port, executor, trace, stage, original)); });
    checkCaller(observed, caller);
    verifyPreservedException(observed.failure, original);
    const auto events = trace->snapshot();
    checkWorkers(events, observed.thread);
    const bool created = stage == FailureStage::Call && (port == Port::CspAvailable || port == Port::CspProcess);
    QCOMPARE(countEvents(events, "created"), created ? std::size_t{1} : std::size_t{0});
    QCOMPARE(countEvents(events, "destroyed"), created ? std::size_t{1} : std::size_t{0});
    QCOMPARE(events.size(), stage == FailureStage::Factory || port == Port::Executor ? std::size_t{1} : port == Port::WmiQuery ? std::size_t{2} : std::size_t{4});
  }

  void cancelingAWmiReadReachesTheAlreadyDispatchedOperation() {
    auto executor = std::make_shared<MtaExecutor>(1);
    auto state = std::make_shared<test::native::RecordingWmiState>();
    test::native::RecordingWmiOperations session(state);
    state->readResults.push_back({});
    std::stop_source stop;
    Gate gate;
    const auto release = qScopeGuard([&] { gate.release(); });
    int calls = 0;
    bool canceled = false;
    state->readOnceObserver = [&](const std::stop_token received) {
      ++calls;
      gate.enter();
      canceled = executor->isCurrentThread() && received == stop.get_token() && received.stop_requested();
    };
    const auto transport = mtaWmiOperations(session.threadAccessor(), executor);
    auto pending = std::async(std::launch::async, [&] { return transport->callMethodReadOnce("overlay", "GetOverlayFiles", {}, stop.get_token()); });
    const auto entered = gate.waitFor(1);
    stop.request_stop();
    gate.release();
    QVERIFY(entered);
    (void)pending.get();
    QCOMPARE(calls, 1);
    QVERIFY(canceled);
  }

  void independentCallsEnterTheSamePoolConcurrently_data() {
    QTest::addColumn<Port>("port");
    for (const auto& [port, name] : ports)
      if (port == Port::Executor || port == Port::CspProcess) QTest::newRow(name) << port;
  }
  void independentCallsEnterTheSamePoolConcurrently() {
    QFETCH(Port, port);
    auto executor = std::make_shared<MtaExecutor>(2);
    auto trace = std::make_shared<Trace>();
    trace->gate = std::make_shared<Gate>();
    const auto release = qScopeGuard([&] { trace->gate->release(); });
    {
      std::shared_ptr<windows::csp::DmCspTransport> transport;
      if (port == Port::CspProcess)
        transport = windows::csp::createMtaDmCspTransport([&] { return std::make_unique<MemoryTransport>(trace, executor.get()); }, executor);
      const auto call = [&](const int value) {
        if (port == Port::Executor)
          return executor->invoke([&] {
            trace->record("invoke", executor.get());
            trace->gate->enter();
            return value;
          });
        const auto reply = transport->process(QString::number(value), {QStringLiteral("memory-filter")});
        if (reply.xml != QString::number(value)) throw std::runtime_error("concurrent transport reply changed callers");
        return value;
      };
      auto first = std::async(std::launch::async, [&] { return call(1); });
      auto second = std::async(std::launch::async, [&] { return call(2); });
      const bool overlapped = trace->gate->waitFor(2);
      trace->gate->release();
      QVERIFY(overlapped);
      QCOMPARE(first.wait_for(waitLimit), std::future_status::ready);
      QCOMPARE(second.wait_for(waitLimit), std::future_status::ready);
      QCOMPARE(first.get(), 1);
      QCOMPARE(second.get(), 2);
    }
    const auto events = trace->snapshot();
    checkWorkers(events);
    QCOMPARE(countEvents(events, port == Port::Executor ? "invoke" : "process"), std::size_t{2});
  }

  void workerReentryRunsInline_data() {
    QTest::addColumn<Port>("port");
    for (const auto& [port, name] : ports) QTest::newRow(name) << port;
  }
  void workerReentryRunsInline() {
    QFETCH(Port, port);
    auto executor = std::make_shared<MtaExecutor>(2);
    auto trace = std::make_shared<Trace>();
    auto pending = executor->submit([&] {
      const auto thread = GetCurrentThreadId();
      static_cast<void>(usePort(port, executor, trace));
      return thread;
    });
    QCOMPARE(pending.wait_for(waitLimit), std::future_status::ready);
    const auto thread = pending.get();
    const auto events = trace->snapshot();
    checkWorkers(events);
    for (const auto& event : events) QCOMPARE(event.thread, thread);
  }

  void shutdownDrainsAcceptedWorkAndReleasesCapturesBeforeFutures() {
    auto executor = std::make_unique<MtaExecutor>(2);
    auto* worker = executor.get();
    auto trace = std::make_shared<Trace>();
    auto gate = std::make_shared<Gate>();
    const auto release = qScopeGuard([&] { gate->release(); });
    struct Capture {
      std::shared_ptr<Trace> trace;
      MtaExecutor* executor;
      Capture(std::shared_ptr<Trace> value, MtaExecutor* owner) : trace(std::move(value)), executor(owner) {}
      ~Capture() { trace->record("capture-released", executor); }
    };
    const auto original = std::make_exception_ptr(std::runtime_error("accepted-work-failure"));
    constexpr int accepted = 6;
    std::vector<std::future<int>> pending;
    for (int value = 0; value < accepted; ++value) {
      auto capture = std::make_unique<Capture>(trace, worker);
      pending.push_back(executor->submit([capture = std::move(capture), value, gate, trace, worker, original] {
        trace->record("accepted", worker);
        gate->enter();
        if (value == 1) std::rethrow_exception(original);
        return value;
      }));
    }
    const bool started = gate->waitFor(2);
    auto shutdown = std::async(std::launch::async, [owner = std::move(executor)]() mutable { owner.reset(); });
    gate->release();
    QVERIFY(started);
    QCOMPARE(shutdown.wait_for(waitLimit), std::future_status::ready);
    shutdown.get();
    const auto events = trace->snapshot();
    checkWorkers(events);
    QCOMPARE(countEvents(events, "accepted"), static_cast<std::size_t>(accepted));
    QCOMPARE(countEvents(events, "capture-released"), static_cast<std::size_t>(accepted));
    for (int value = 0; value < accepted; ++value) {
      auto& result = pending[static_cast<std::size_t>(value)];
      QCOMPARE(result.wait_for(waitLimit), std::future_status::ready);
      if (value == 1) {
        std::exception_ptr observed;
        try {
          static_cast<void>(result.get());
        } catch (...) {
          observed = std::current_exception();
        }
        verifyPreservedException(observed, original);
      } else {
        QCOMPARE(result.get(), value);
      }
    }
  }

  void findObjectRoutesEmptyAndPresentResultsThroughMtaWorker() {
    auto executor = std::make_shared<MtaExecutor>(1);
    auto trace = std::make_shared<Trace>();
    test::native::RecordingWmiOperations session;
    session.findObjectResults.push_back(std::nullopt);
    session.findObjectResults.push_back(WmiRow{{"Volume", WmiValue::fromString("C:")}});
    session.workerAccessObserver = [&] { trace->record("findObject", executor.get()); };
    const auto transport = mtaWmiOperations(session.threadAccessor(), executor);

    std::optional<WmiRow> missing;
    std::optional<WmiRow> present;
    const auto observed = callFrom(CallerApartment::Sta, [&] {
      missing = transport->findObject("UWF_Volume.DriveLetter=\"X:\"");
      present = transport->findObject("UWF_Volume.DriveLetter=\"C:\"");
    });
    checkCaller(observed, CallerApartment::Sta);
    QVERIFY(!observed.failure);
    QVERIFY(!missing.has_value());
    QVERIFY(present.has_value());
    QCOMPARE(present->at("Volume").toString(), std::string("C:"));
    const auto events = trace->snapshot();
    checkWorkers(events, observed.thread);
    QCOMPARE(countEvents(events, "findObject"), std::size_t{2});
  }

  void workerExitRunsAfterItsWorkAndBeforeComUninitialization() {
    static thread_local Apartment* observation = nullptr;
    Apartment atExit{E_UNEXPECTED};
    {
      MtaExecutor executor(1, []() noexcept {
        if (observation) *observation = apartment();
      });
      executor.invoke([&] { observation = &atExit; });
      QCOMPARE(atExit.status, E_UNEXPECTED);
    }
    QCOMPARE(atExit.status, S_OK);
    QCOMPARE(atExit.type, APTTYPE_MTA);
    QCOMPARE(atExit.qualifier, APTTYPEQUALIFIER_NONE);
  }

  void serialCallsReuseTheWarmestWorkerThread() {
    MtaExecutor executor(4);
    DWORD firstThread = 0;
    for (int index = 0; index < 64; ++index) {
      const DWORD current = executor.invoke([] { return GetCurrentThreadId(); });
      if (index == 0)
        firstThread = current;
      else
        QCOMPARE(current, firstThread);
    }
    QVERIFY(firstThread != 0);
  }

  void singleDispatchExecutorAcquisitionFailureReportsNotDispatched() {
    auto fast = std::make_shared<MtaExecutor>(1);
    auto slow = std::make_shared<MtaExecutor>(1);
    auto state = std::make_shared<test::native::RecordingWmiState>();
    test::native::RecordingWmiOperations session(state);
    state->readResults.push_back({});
    int attempts = 0;
    const auto transport = mtaWmiOperations(session.threadAccessor(), fast, [&]() -> std::shared_ptr<MtaExecutor> {
      if (++attempts == 1) throw std::system_error(static_cast<int>(E_OUTOFMEMORY), std::system_category(), "Initialize MTA executor COM apartment");
      return slow;
    });

    try {
      (void)transport->callMethodReadOnce("overlay", "GetOverlayFiles", {}, {});
      QFAIL("expected pre-dispatch executor creation failure");
    } catch (const windows::wmi::WmiInfrastructureError& error) {
      QCOMPARE(error.readCompletion(), windows::wmi::ReadCompletion::NotDispatched);
      QCOMPARE(error.diagnostic().code, static_cast<int32_t>(E_OUTOFMEMORY));
    } catch (...) {
      QFAIL("pre-dispatch executor creation failure must preserve NotDispatched WmiException");
    }
    QCOMPARE(attempts, 1);

    // Once the executor becomes available, the next single-dispatch call succeeds normally.
    (void)transport->callMethodReadOnce("overlay", "GetOverlayFiles", {}, {});
    QCOMPARE(attempts, 2);
  }

  void singleDispatchExecutorIsolatesSlowReadsFromSharedPool() {
    auto fast = std::make_shared<MtaExecutor>(1);
    auto slow = std::make_shared<MtaExecutor>(1);
    std::atomic_int slowResolves{0};
    auto state = std::make_shared<test::native::RecordingWmiState>();
    test::native::RecordingWmiOperations session(state);
    state->queryResults.push_back({{{"Marker", WmiValue::fromString("ok")}}});
    state->readResults.push_back({});
    Gate gate;
    const auto release = qScopeGuard([&] { gate.release(); });
    DWORD slowThread = 0;
    state->readOnceObserver = [&](std::stop_token) {
      slowThread = GetCurrentThreadId();
      gate.enter();
    };
    const auto transport = mtaWmiOperations(session.threadAccessor(), fast, [&] {
      ++slowResolves;
      return slow;
    });
    QCOMPARE(slowResolves.load(), 0);

    auto pendingSlow = std::async(std::launch::async, [&] { return transport->callMethodReadOnce("overlay", "GetOverlayFiles", {}, {}); });
    QVERIFY(gate.waitFor(1));
    QCOMPARE(slowResolves.load(), 1);

    DWORD fastThread = 0;
    auto fastQuery = std::async(std::launch::async, [&] {
      const auto rows = transport->query("SELECT Marker FROM FastPath");
      fastThread = fast->invoke([] { return GetCurrentThreadId(); });
      return rows;
    });
    QCOMPARE(fastQuery.wait_for(waitLimit), std::future_status::ready);
    const auto rows = fastQuery.get();
    QCOMPARE(rows.size(), std::size_t{1});
    QCOMPARE(rows.front().at("Marker").toString(), std::string("ok"));
    QVERIFY(slowThread != 0 && fastThread != 0 && slowThread != fastThread);

    gate.release();
    QCOMPARE(pendingSlow.wait_for(waitLimit), std::future_status::ready);
    (void)pendingSlow.get();
  }
};
}  // namespace

QTEST_APPLESS_MAIN(MtaExecutionTests)
#include "MtaExecutionTests.moc"
