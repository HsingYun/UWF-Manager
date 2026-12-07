// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#include <QMap>
#include <QRegularExpression>
#include <QTest>
#include <algorithm>
#include <array>
#include <functional>
#include <iterator>
#include <memory>
#include <stdexcept>
#include <stop_token>
#include <string_view>

#include "application/uwf/UwfRequestPrecheck.h"
#include "application/uwf/adapters/UwfCall.h"
#include "application/uwf/adapters/UwfConfigurationRepository.h"
#include "domain/uwf/model/OverlayType.h"
#include "foundation/logging/Log.h"
#include "infrastructure/uwf/routing/FallbackUwf.h"
#include "simulation/uwf/FakeUwfBackend.h"

namespace {
using namespace uwf::compat;
using uwf::simulation::FakeUwfBackend;
constexpr auto volumeId = "11111111-2222-3333-4444-555555555555";

struct Invocation {
  std::string backend;
  Request request;
};
using Invocations = std::shared_ptr<std::vector<Invocation>>;

// Protocol-only backend double; stateful scenarios use uwf::simulation::FakeUwfBackend.
class Endpoint final : public Backend {
 public:
  using Probe = std::function<Capability(const Request&)>;
  using Execute = std::function<Response(const Request&, const Context&)>;
  using Name = std::function<std::string()>;
  using PreferFallback = std::function<bool(const Request&)>;
  Endpoint(std::string label, Invocations calls, Execute execute = {}, Probe probe = {}, Name readName = {}, PreferFallback preferFallback = {})
      : m_name(std::move(label)),
        m_calls(std::move(calls)),
        m_execute(std::move(execute)),
        m_probe(std::move(probe)),
        m_readName(std::move(readName)),
        m_preferFallback(std::move(preferFallback)) {}
  std::string name() const override { return m_readName ? m_readName() : m_name; }
  bool prefersFallback(const Request& request) const noexcept override { return m_preferFallback && m_preferFallback(request); }
  Capability probeImpl(const Request& request) const override {
    return m_probe ? m_probe(request) : Capability{Support::Supported, "test endpoint supports this request"};
  }
  Response dispatch(const Request& request, const Context& context) const override {
    m_calls->push_back({m_name, request});
    return m_execute ? m_execute(request, context) : Response::fail(ErrorKind::Unsupported, "test endpoint has no handler");
  }

 private:
  std::string m_name;
  Invocations m_calls;
  Execute m_execute;
  Probe m_probe;
  Name m_readName;
  PreferFallback m_preferFallback;
};

QStringList backends(const Invocations& calls, bool writesOnly = false) {
  QStringList result;
  for (const auto& call : *calls)
    if (!writesOnly || isWrite(call.request)) result.push_back(QString::fromStdString(call.backend));
  return result;
}

bool hasDiagnostic(const Response& response, const std::string& backend, std::int64_t code, const std::string& detail) {
  for (const auto& attempt : response.attempts)
    if (attempt.backend == backend && attempt.failure)
      for (const auto& diagnostic : attempt.failure->diagnostics)
        if (diagnostic.code == code && diagnostic.detail.find(detail) != std::string::npos) return true;
  return false;
}

std::size_t writes(const uwf::simulation::FakeUwfBackend& backend) {
  const auto trace = backend.trace();
  return static_cast<std::size_t>(std::ranges::count_if(trace, [](const auto& entry) { return isWrite(entry.request); }));
}

struct VisibleTarget {
  const char* name;
  Request write;
  Request read;
  Value observed;
};

const auto visibleTargets = std::to_array<VisibleTarget>({
    {"filter-lower-filters", SetBoolean{BooleanProperty::FilterEnabled, true}, GetBoolean{BooleanProperty::FilterEnabled, Session::Next}, true},
    {"horm-bcd", SetBoolean{BooleanProperty::HormEnabled, true}, GetBoolean{BooleanProperty::HormEnabled, Session::Next}, true},
    {"servicing-account", SetBoolean{BooleanProperty::ServicingEnabled, true}, GetBoolean{BooleanProperty::ServicingEnabled, Session::Next}, true},
    {"domain-special-exclusions", SetBoolean{BooleanProperty::PersistDomainSecretKey, true}, GetBoolean{BooleanProperty::PersistDomainSecretKey, Session::Next},
     true},
    {"flags-bcd", SetOverlayOption{OverlayOption::Persistent, true}, GetNumber{NumberProperty::OverlayFlags, Session::Next}, flags::persistent},
    {"warning-runtime", SetNumber{NumberProperty::WarningThreshold, 768}, GetNumber{NumberProperty::WarningThreshold, Session::Current}, std::uint32_t{768}},
    {"critical-runtime", SetNumber{NumberProperty::CriticalThreshold, 896}, GetNumber{NumberProperty::CriticalThreshold, Session::Current}, std::uint32_t{896}},
    {"type-overlay-file", SetNumber{NumberProperty::OverlayType, 1}, GetNumber{NumberProperty::OverlayType, Session::Next}, std::uint32_t{1}},
    {"size-overlay-file", SetNumber{NumberProperty::MaximumOverlaySize, 2048}, GetNumber{NumberProperty::MaximumOverlaySize, Session::Next},
     std::uint32_t{2048}},
    {"binding-index", SetVolume{volumeId, VolumeProperty::BindByDriveLetter, true},
     GetVolumeProperty{volumeId, VolumeProperty::BindByDriveLetter, Session::Next}, true},
    {"reset-saved-selector", SetNumber{NumberProperty::ResetPersistentState, static_cast<std::uint32_t>(ResetMode::Saved)},
     GetNumber{NumberProperty::ResetPersistentState, Session::Next}, std::uint32_t{1}},
});

struct RoutingRecord {
  QChar level;
  QMap<QString, QString> fields;
  QString field(const char* name) const { return fields.value(QString::fromLatin1(name)); }
};

std::vector<RoutingRecord> routingRecords() {
  std::vector<RoutingRecord> result;
  const QString category = QStringLiteral(" uwf-routing] ");
  static const QRegularExpression field(QStringLiteral("(?:^| )([a-z_]+)=(\"(?:\\\\.|[^\"\\\\])*\"|[^ ]+)"));
  for (const auto& raw : uwf::recentLogLines()) {
    const auto line = QString::fromStdString(raw);
    const auto marker = line.indexOf(category);
    if (marker < 1) continue;
    RoutingRecord record{line.at(marker - 1), {}};
    auto matches = field.globalMatch(line.mid(marker + category.size()));
    while (matches.hasNext()) {
      const auto match = matches.next();
      auto value = match.captured(2);
      if (value.startsWith(u'"') && value.endsWith(u'"')) value = value.mid(1, value.size() - 2);
      record.fields.insert(match.captured(1), value);
    }
    result.push_back(std::move(record));
  }
  return result;
}

std::vector<RoutingRecord> matchingRecords(const std::vector<RoutingRecord>& records, const char* field, const QString& value) {
  std::vector<RoutingRecord> result;
  std::ranges::copy_if(records, std::back_inserter(result), [&](const auto& record) { return record.field(field) == value; });
  return result;
}

enum class LoggedRoute { Direct, Unsupported, Unavailable, NoEffect, Exhausted, PreCanceled, BackendCanceled, Confirmed, Uncertain, DataUncertain };

class UwfFallbackTests final : public QObject {
  Q_OBJECT
 private slots:
  void failedWritesPreserveReceiptsWithoutReadingOrReplaying_data() {
    QTest::addColumn<int>("effect");
    QTest::newRow("confirmed") << static_cast<int>(Effect::Confirmed);
    QTest::newRow("uncertain") << static_cast<int>(Effect::Uncertain);
  }
  void failedWritesPreserveReceiptsWithoutReadingOrReplaying() {
    QFETCH(int, effect);
    const auto calls = std::make_shared<std::vector<Invocation>>();
    auto first = std::make_shared<Endpoint>("first", calls, [effect](const Request&, const Context&) {
      return Response::fail(ErrorKind::Failed, "original setter failure", static_cast<Effect>(effect), {{"first", "Write", 61, "original setter diagnostic"}});
    });
    auto second = std::make_shared<Endpoint>("second", calls);
    const auto response = FallbackUwf({first, second}).execute(SetBoolean{BooleanProperty::FilterEnabled, true});
    QVERIFY(response.failure);
    QCOMPARE(response.failure->kind, ErrorKind::Failed);
    QCOMPARE(response.effect, static_cast<Effect>(effect));
    QCOMPARE(response.failure->effect, response.effect);
    QCOMPARE(backends(calls), QStringList{"first"});
    QVERIFY(hasDiagnostic(response, "first", 61, "original setter diagnostic"));
  }
  void laterUnavailableProbePreservesExecutedError() {
    const auto calls = std::make_shared<std::vector<Invocation>>();
    auto first = std::make_shared<Endpoint>("first", calls,
                                            [](const Request&, const Context&) { return Response::fail(ErrorKind::AccessDenied, "provider denied access"); });
    auto second = std::make_shared<Endpoint>("second", calls, Endpoint::Execute{},
                                             [](const Request&) { return Capability{Support::Unavailable, "provider unavailable"}; });
    const auto response = FallbackUwf({first, second}).execute(GetBoolean{BooleanProperty::FilterEnabled});
    QVERIFY(response.failure);
    QCOMPARE(response.failure->kind, ErrorKind::AccessDenied);
    QCOMPARE(response.failure->message, std::string{"provider denied access"});
    QCOMPARE(response.attempts.size(), 2u);
    QCOMPARE(backends(calls), QStringList{"first"});
  }
  void exhaustedRoutePreservesConcreteExecutionErrors_data() {
    QTest::addColumn<ErrorKind>("firstKind");
    QTest::addColumn<ErrorKind>("lastKind");
    QTest::addColumn<bool>("reportLast");
    QTest::newRow("unsupported-after-denial") << ErrorKind::AccessDenied << ErrorKind::Unsupported << false;
    QTest::newRow("unavailable-after-missing") << ErrorKind::NotFound << ErrorKind::Unavailable << false;
    QTest::newRow("last-concrete-error") << ErrorKind::NotFound << ErrorKind::AccessDenied << true;
    QTest::newRow("last-unavailable") << ErrorKind::Unavailable << ErrorKind::Unavailable << true;
    QTest::newRow("unsupported-after-unavailable") << ErrorKind::Unavailable << ErrorKind::Unsupported << false;
  }
  void exhaustedRoutePreservesConcreteExecutionErrors() {
    QFETCH(ErrorKind, firstKind);
    QFETCH(ErrorKind, lastKind);
    QFETCH(bool, reportLast);
    const auto calls = std::make_shared<std::vector<Invocation>>();
    const auto endpoint = [&](const std::string& name, ErrorKind kind, std::int64_t code) {
      return std::make_shared<Endpoint>(
          name, calls,
          [=](const Request& request, const Context&) { return Response::fail(kind, name, Effect::None, {{name, operationName(request), code, name}}); },
          [](const Request&) { return Capability{Support::Unknown, "resolved during execution"}; });
    };
    const auto result = FallbackUwf({endpoint("first", firstKind, 401), endpoint("last", lastKind, 402)}).execute(GetBoolean{BooleanProperty::FilterEnabled});
    QVERIFY(result.failure);
    QCOMPARE(result.failure->kind, reportLast ? lastKind : firstKind);
    QCOMPARE(result.failure->message, std::string(reportLast ? "last" : "first"));
    QCOMPARE(result.failure->diagnostics.size(), std::size_t{2});
    QCOMPARE(result.failure->diagnostics.back().code, reportLast ? 402 : 401);
    QCOMPARE(result.effect, Effect::None);
    QCOMPARE(backends(calls), QStringList({"first", "last"}));
    QCOMPARE(result.attempts.size(), std::size_t{2});
    QVERIFY(result.attempts.front().failure && result.attempts.back().failure);
    QCOMPARE(result.attempts.front().failure->kind, firstKind);
    QCOMPARE(result.attempts.back().failure->kind, lastKind);
  }
  void writeReceiptsUseTheIdentityCapturedAtConstruction_data() {
    QTest::addColumn<bool>("nameAvailable");
    QTest::addColumn<Effect>("effect");
    QTest::newRow("named-confirmed") << true << Effect::Confirmed;
    QTest::newRow("unnamed-uncertain") << false << Effect::Uncertain;
  }
  void writeReceiptsUseTheIdentityCapturedAtConstruction() {
    QFETCH(bool, nameAvailable);
    QFETCH(Effect, effect);
    const auto calls = std::make_shared<std::vector<Invocation>>();
    int nameReads = 0;
    auto first = std::make_shared<Endpoint>(
        "first", calls,
        [=](const Request&, const Context&) {
          if (effect == Effect::Confirmed) return Response::success(std::monostate{}, effect);
          return Response::fail(ErrorKind::Failed, "provider write failed", effect, {{"provider", "Write", 61, "write submitted"}});
        },
        [](const Request& request) { return isWrite(request) ? Capability{Support::Supported, {}} : Capability{Support::Unsupported, "read unavailable"}; },
        [&]() -> std::string {
          if (++nameReads > 1 || !nameAvailable) throw std::runtime_error("name unavailable");
          return "first";
        });
    auto second = std::make_shared<Endpoint>("second", calls);
    const FallbackUwf router({first, second});
    QCOMPARE(nameReads, 1);
    Response result;
    QVERIFY_THROWS_NO_EXCEPTION(result = router.execute(SetBoolean{BooleanProperty::FilterEnabled, true}));
    QCOMPARE(result.succeeded(), effect == Effect::Confirmed);
    QCOMPARE(result.effect, effect);
    QCOMPARE(backends(calls), QStringList{"first"});
    QCOMPARE(result.attempts.size(), std::size_t{1});
    const std::string expectedName = nameAvailable ? "first" : "backend#1";
    QCOMPARE(result.attempts.front().backend, expectedName);
    if (result.failure) {
      QCOMPARE(result.failure->message, std::string("provider write failed"));
      QVERIFY(hasDiagnostic(result, expectedName, 61, "write submitted"));
    }
    QCOMPARE(router.probe(GetBoolean{BooleanProperty::FilterEnabled}).support, Support::Supported);
    QCOMPARE(nameReads, 1);
  }
  void probeMutationEvidenceStopsRouting_data() {
    QTest::addColumn<int>("effectValue");
    for (const auto effect : {Effect::Confirmed, Effect::Uncertain})
      QTest::newRow(effect == Effect::Confirmed ? "confirmed" : "uncertain") << static_cast<int>(effect);
  }
  void probeMutationEvidenceStopsRouting() {
    QFETCH(int, effectValue);
    const auto effect = static_cast<Effect>(effectValue);
    const auto calls = std::make_shared<std::vector<Invocation>>();
    int probes = 0;
    auto first = std::make_shared<Endpoint>("first", calls, Endpoint::Execute{}, [=](const Request&) -> Capability {
      throw Error({ErrorKind::Failed, effect, "probe receipt", {{"first", "Probe", 42, "retained probe evidence"}}});
    });
    auto second = std::make_shared<Endpoint>("second", calls, Endpoint::Execute{}, [&](const Request&) {
      ++probes;
      return Capability{Support::Supported, {}};
    });
    const FallbackUwf system({first, second});
    const auto response = system.execute(SetBoolean{BooleanProperty::FilterEnabled, true});
    QVERIFY(response.failure);
    QCOMPARE(response.failure->kind, ErrorKind::Protocol);
    QCOMPARE(response.effect, effect);
    QVERIFY(hasDiagnostic(response, "first", 42, "retained probe evidence"));
    QVERIFY(calls->empty());
    QCOMPARE(probes, 0);
    try {
      (void)system.probe(GetBoolean{BooleanProperty::FilterEnabled});
      QFAIL("A mutating capability observation must not become an ordinary unavailable capability");
    } catch (const Error& error) {
      QCOMPARE(error.failure().kind, ErrorKind::Protocol);
      QCOMPARE(error.failure().effect, effect);
      QCOMPARE(error.failure().diagnostics.front().detail, std::string{"retained probe evidence"});
    }
    QCOMPARE(probes, 0);
  }
  void mutationEvidenceFromAReadNeverBecomesSafeFallback_data() {
    QTest::addColumn<bool>("reportedFailure");
    QTest::addColumn<int>("effectValue");
    for (const bool failure : {false, true})
      for (const auto effect : {Effect::Confirmed, Effect::Uncertain})
        QTest::newRow(qPrintable(QStringLiteral("%1-%2").arg(failure ? "failed-read" : "successful-read").arg(static_cast<int>(effect))))
            << failure << static_cast<int>(effect);
  }
  void mutationEvidenceFromAReadNeverBecomesSafeFallback() {
    QFETCH(bool, reportedFailure);
    QFETCH(int, effectValue);
    const auto effect = static_cast<Effect>(effectValue);
    const auto calls = std::make_shared<std::vector<Invocation>>();
    auto first = std::make_shared<Endpoint>("first", calls, [=](const Request&, const Context&) {
      if (reportedFailure) return Response::fail(ErrorKind::Failed, "original read receipt", effect, {{"first", "Read", 41, "retained native evidence"}});
      return Response::success(true, effect);
    });
    auto second = std::make_shared<Endpoint>("second", calls, [](const Request&, const Context&) { return Response::success(true); });
    const FallbackUwf system({first, second});
    const auto response = system.execute(GetBoolean{BooleanProperty::FilterEnabled});
    QVERIFY(response.failure);
    QCOMPARE(response.failure->kind, ErrorKind::Protocol);
    QCOMPARE(response.effect, effect);
    QCOMPARE(response.failure->effect, effect);
    QCOMPARE(backends(calls), QStringList{"first"});
    if (reportedFailure) QVERIFY(hasDiagnostic(response, "first", 41, "retained native evidence"));
  }
  void invalidIdentityStopsBeforeEveryBackendProbe() {
    auto calls = std::make_shared<std::vector<Invocation>>();
    int probes = 0;
    auto backend = std::make_shared<Endpoint>("must-not-run", calls, Endpoint::Execute{}, [&](const Request&) {
      ++probes;
      return Capability{Support::Supported, {}};
    });
    FallbackUwf router({backend});
    const Request request = CommitFile{std::string(volumeId) + '\0' + "other-object", "\\file"};
    QCOMPARE(router.probe(request).support, Support::Unsupported);
    const auto response = router.execute(request);
    QVERIFY(response.failure);
    QCOMPARE(response.failure->kind, ErrorKind::InvalidArgument);
    QCOMPARE(response.effect, Effect::None);
    QVERIFY(response.attempts.empty());
    std::stop_source stop;
    stop.request_stop();
    const auto canceled = router.execute(request, {stop.get_token()});
    QVERIFY(canceled.failure);
    QCOMPARE(canceled.failure->kind, ErrorKind::Canceled);
    QCOMPARE(canceled.effect, Effect::None);
    QVERIFY(canceled.attempts.empty());
    QCOMPARE(probes, 0);
    QVERIFY(calls->empty());
  }
  void unsupportedUnrelatedGettersDoNotForceCommitFallback() {
    const Request request = CommitFile{volumeId, "\\file"};
    const auto calls = std::make_shared<std::vector<Invocation>>();
    auto first = std::make_shared<Endpoint>(
        "WMI", calls, [](const Request&, const Context&) { return Response::success(std::monostate{}, Effect::Confirmed); },
        [](const Request& candidate) { return Capability{std::holds_alternative<CommitFile>(candidate) ? Support::Supported : Support::Unsupported, {}}; });
    auto second = std::make_shared<Endpoint>("Native", calls);
    const auto response = FallbackUwf({first, second}).execute(request);
    QVERIFY(response.succeeded());
    QCOMPARE(calls->size(), std::size_t{1});
    QCOMPARE(calls->front().backend, std::string("WMI"));
    QCOMPARE(calls->front().request, request);
  }
  void probeLogsConfiguredOrderAndAggregateOutcome_data() {
    QTest::addColumn<Support>("firstSupport");
    QTest::addColumn<QString>("firstResult");
    QTest::addColumn<bool>("secondSupports");
    for (const auto& [support, name] : std::to_array<std::pair<Support, const char*>>(
             {{Support::Supported, "Supported"}, {Support::Unsupported, "Unsupported"}, {Support::Unavailable, "Unavailable"}, {Support::Unknown, "Unknown"}}))
      for (const bool second : {false, true}) {
        if (support == Support::Supported && !second) continue;
        QTest::newRow(qPrintable(QStringLiteral("first-%1/second-supported-%2").arg(QString::fromLatin1(name)).arg(second)))
            << support << QString::fromLatin1(name) << second;
      }
  }
  void probeLogsConfiguredOrderAndAggregateOutcome() {
    QFETCH(Support, firstSupport);
    QFETCH(bool, secondSupports);
    uwf::clearLogLines();
    const auto calls = std::make_shared<std::vector<Invocation>>();
    QStringList probes;
    const std::array rawNames{"Native", "future-cli", "WMI"};
    const QStringList labels{"Native", "future-cli", "WMI"};
    const std::array supports{firstSupport, secondSupports ? Support::Supported : Support::Unsupported, Support::Unsupported};
    std::vector<std::shared_ptr<Backend>> chain;
    for (std::size_t index = 0; index < rawNames.size(); ++index)
      chain.push_back(std::make_shared<Endpoint>(rawNames[index], calls, Endpoint::Execute{}, [&, index](const Request&) {
        probes.append(QString::fromLatin1(rawNames[index]));
        return Capability{supports[index], "probe-reason-" + std::string(rawNames[index])};
      }));
    const FallbackUwf router(std::move(chain));
    const auto response = router.probe(GetBoolean{BooleanProperty::FilterEnabled, Session::Current});
    const bool supported = firstSupport == Support::Supported || secondSupports;
    const int attempted = firstSupport == Support::Supported ? 1 : secondSupports ? 2 : 3;
    QCOMPARE(response.support, supported ? Support::Supported : firstSupport);
    QVERIFY(calls->empty());
    QCOMPARE(probes.size(), attempted);
    for (int index = 0; index < attempted; ++index) QCOMPARE(probes[index], QString::fromLatin1(rawNames[static_cast<std::size_t>(index)]));
    const auto logs = routingRecords();
    QVERIFY(!logs.empty());
    const auto policy = matchingRecords(logs, "event", QStringLiteral("policy"));
    QCOMPARE(policy.size(), std::size_t{1});
    QCOMPARE(policy.front().level, QChar(u'I'));
    QCOMPARE(policy.front().field("policy"), QStringLiteral("ordered-fallback"));
    QVERIFY(!policy.front().field("router").isEmpty());
    QCOMPARE(policy.front().field("order"), labels.join(QStringLiteral(" -> ")));
#if !defined(UWF_DEBUG_LOGGING)
    QCOMPARE(logs.size(), std::size_t{1});
#else
    QFETCH(QString, firstResult);
    const auto starts = matchingRecords(logs, "event", QStringLiteral("started"));
    QCOMPARE(starts.size(), std::size_t{1});
    const auto requestId = starts.front().field("request");
    QVERIFY(!requestId.isEmpty() && requestId != QStringLiteral("0"));
    const auto requestLogs = matchingRecords(logs, "request", requestId);
    QCOMPARE(requestLogs.front().field("event"), QStringLiteral("started"));
    QCOMPARE(requestLogs.back().field("event"), QStringLiteral("completed"));
    for (const auto& record : requestLogs) {
      QCOMPARE(record.level, QChar(u'D'));
      QCOMPARE(record.field("router"), policy.front().field("router"));
      QCOMPARE(record.field("phase"), QStringLiteral("probe"));
      QCOMPARE(record.field("operation"), QStringLiteral("GetFilterEnabled"));
      QCOMPARE(record.field("session"), QStringLiteral("Current"));
    }
    const auto attempts = matchingRecords(requestLogs, "event", QStringLiteral("attempt"));
    QCOMPARE(attempts.size(), static_cast<std::size_t>(attempted * 2));
    for (int index = 0; index < attempted; ++index) {
      const auto& started = attempts[static_cast<std::size_t>(index * 2)];
      const auto& completed = attempts[static_cast<std::size_t>(index * 2 + 1)];
      QCOMPARE(started.field("result"), QStringLiteral("started"));
      for (const auto* record : {&started, &completed}) {
        QCOMPARE(record->field("attempt"), QString::number(index + 1));
        QCOMPARE(record->field("backend"), labels[index]);
        QCOMPARE(record->field("action"), QStringLiteral("probe"));
      }
      const auto expected = index == 0 ? firstResult : index == 1 && secondSupports ? QStringLiteral("Supported") : QStringLiteral("Unsupported");
      QCOMPARE(completed.field("result"), expected);
      QCOMPARE(completed.field("capability"), expected);
      QCOMPARE(completed.field("capability_reason"), QStringLiteral("probe-reason-") + QString::fromLatin1(rawNames[static_cast<std::size_t>(index)]));
    }
    const auto fallbacks = matchingRecords(requestLogs, "event", QStringLiteral("fallback"));
    QCOMPARE(fallbacks.size(), static_cast<std::size_t>(attempted - 1));
    for (std::size_t index = 0; index < fallbacks.size(); ++index) {
      QCOMPARE(fallbacks[index].field("from"), labels[static_cast<int>(index)]);
      QCOMPARE(fallbacks[index].field("to"), labels[static_cast<int>(index + 1)]);
      QVERIFY(!fallbacks[index].field("cause").isEmpty());
      QCOMPARE(fallbacks[index].field("reason"),
               index == 0 && firstSupport == Support::Unknown ? QStringLiteral("probe-inconclusive") : QStringLiteral("capability-rejected"));
    }
    const auto& completed = requestLogs.back();
    QCOMPARE(completed.field("result"), supported ? QStringLiteral("Supported") : firstResult);
    QCOMPARE(completed.field("backend"), supported ? labels[attempted - 1] : QStringLiteral("none"));
    QCOMPARE(completed.field("stop"), supported                        ? QStringLiteral("supported")
                                      : firstSupport == Support::Unknown ? QStringLiteral("inconclusive")
                                                                         : QStringLiteral("exhausted"));
#endif
  }

  void executionLogsRoutingDecisions_data() {
    QTest::addColumn<LoggedRoute>("route");
    for (const auto& [route, name] :
         std::to_array<std::pair<LoggedRoute, const char*>>({{LoggedRoute::Direct, "direct-success"},
                                                             {LoggedRoute::Unsupported, "unsupported-fallback"},
                                                             {LoggedRoute::Unavailable, "unavailable-fallback"},
                                                             {LoggedRoute::NoEffect, "no-effect-fallback"},
                                                             {LoggedRoute::Exhausted, "exhausted"},
                                                             {LoggedRoute::PreCanceled, "pre-canceled"},
                                                             {LoggedRoute::BackendCanceled, "backend-canceled"},
                                                             {LoggedRoute::Confirmed, "confirmed-write-stop"},
                                                             {LoggedRoute::Uncertain, "uncertain-write-stop"},
                                                             {LoggedRoute::DataUncertain, "uncertain-data-write-without-readback"}}))
      QTest::newRow(name) << route;
  }
  void executionLogsRoutingDecisions() {
    QFETCH(LoggedRoute, route);
    uwf::clearLogLines();
    const bool writeEffect = route == LoggedRoute::Confirmed || route == LoggedRoute::Uncertain || route == LoggedRoute::DataUncertain;
    const bool writing = writeEffect || route == LoggedRoute::NoEffect;
    const auto calls = std::make_shared<std::vector<Invocation>>();
    const auto probes = std::make_shared<std::vector<Invocation>>();
    const std::array rawNames{"WMI", "CSP", "Native"};
    const QStringList labels{"WMI", "CSP", "Native"};
    std::vector<std::shared_ptr<Backend>> chain;
    for (std::size_t index = 0; index < rawNames.size(); ++index)
      chain.push_back(std::make_shared<Endpoint>(
          rawNames[index], calls,
          [&, index](const Request& request, const Context&) {
            if (route == LoggedRoute::Exhausted) return Response::fail(ErrorKind::Failed, "read-failed-" + std::string(rawNames[index]));
            if (index == 0) {
              if (route == LoggedRoute::BackendCanceled) return Response::fail(ErrorKind::Canceled, "backend-canceled");
              if (route == LoggedRoute::NoEffect)
                return Response::fail(ErrorKind::Unavailable, "before-dispatch", Effect::None,
                                      {{"WMI", "SetFilterEnabled", 0x800706BA, "original provider detail"}});
              if (writeEffect && isWrite(request))
                return Response::fail(ErrorKind::Failed, "write-receipt-lost", route == LoggedRoute::Confirmed ? Effect::Confirmed : Effect::Uncertain);
            }
            return isWrite(request) ? Response::success(std::monostate{}, Effect::Confirmed) : Response::success(true);
          },
          [&, index](const Request& request) {
            probes->push_back({rawNames[index], request});
            if (index == 0) {
              if (route == LoggedRoute::Unsupported) return Capability{Support::Unsupported, "entry-not-provided"};
              if (route == LoggedRoute::Unavailable) return Capability{Support::Unavailable, "transport-unavailable"};
            }
            return Capability{Support::Supported, "probe-ready"};
          }));
    const FallbackUwf router(std::move(chain));
    std::stop_source stop;
    if (route == LoggedRoute::PreCanceled) stop.request_stop();
    const Request request = route == LoggedRoute::DataUncertain ? Request{CommitFile{volumeId, "\\file"}}
                            : writing                           ? Request{SetBoolean{BooleanProperty::FilterEnabled, true}}
                                                                : Request{GetBoolean{BooleanProperty::FilterEnabled, Session::Current}};
    const auto response = router.execute(request, {stop.get_token()});
    const bool skipped = route == LoggedRoute::Unsupported || route == LoggedRoute::Unavailable;
    const bool success = route == LoggedRoute::Direct || skipped || route == LoggedRoute::NoEffect;
    QCOMPARE(response.succeeded(), success);
    QCOMPARE(response.effect, writeEffect ? (route == LoggedRoute::Confirmed ? Effect::Confirmed : Effect::Uncertain)
                              : writing   ? Effect::Confirmed
                                          : Effect::None);
    const QStringList expectedExecutions = route == LoggedRoute::PreCanceled ? QStringList{}
                                           : route == LoggedRoute::Exhausted ? QStringList{"WMI", "CSP", "Native"}
                                           : skipped                         ? QStringList{"CSP"}
                                           : route == LoggedRoute::NoEffect  ? QStringList{"WMI", "CSP"}
                                                                             : QStringList{"WMI"};
    QCOMPARE(backends(calls), expectedExecutions);
    const QStringList expectedProbes = route == LoggedRoute::PreCanceled           ? QStringList{}
                                       : route == LoggedRoute::Exhausted           ? QStringList{"WMI", "CSP", "Native"}
                                       : skipped || route == LoggedRoute::NoEffect ? QStringList{"WMI", "CSP"}
                                                                                   : QStringList{"WMI"};
    QCOMPARE(backends(probes), expectedProbes);
    QCOMPARE(backends(calls, true), writing ? (route == LoggedRoute::NoEffect ? QStringList{"WMI", "CSP"} : QStringList{"WMI"}) : QStringList{});
    const auto logs = routingRecords();
    QVERIFY(!logs.empty());
    for (const auto& record : logs) {
      const auto event = record.field("event");
#if defined(UWF_DEBUG_LOGGING)
      const bool info = event == QStringLiteral("policy") || event == QStringLiteral("fallback") || event == QStringLiteral("completed");
      QCOMPARE(record.level, info ? QChar(u'I') : QChar(u'D'));
#else
      QCOMPARE(record.level, QChar(u'I'));
      QVERIFY(event == QStringLiteral("policy") || event == QStringLiteral("fallback") || event == QStringLiteral("completed"));
#endif
    }
    const auto policies = matchingRecords(logs, "event", QStringLiteral("policy"));
    QCOMPARE(policies.size(), std::size_t{1});
    QCOMPARE(policies.front().field("policy"), QStringLiteral("ordered-fallback"));
    QVERIFY(!policies.front().field("router").isEmpty());
    QCOMPARE(policies.front().field("order"), labels.join(QStringLiteral(" -> ")));
    const auto completions = matchingRecords(logs, "event", QStringLiteral("completed"));
    QCOMPARE(completions.size(), std::size_t{1});
    const auto requestId = completions.back().field("request");
    QVERIFY(!requestId.isEmpty() && requestId != QStringLiteral("0"));
    const auto requestLogs = matchingRecords(logs, "request", requestId);
    for (const auto& record : logs) {
      if (record.field("event") == QStringLiteral("policy")) continue;
      QCOMPARE(record.field("router"), policies.front().field("router"));
      QCOMPARE(record.field("phase"), QStringLiteral("execute"));
      QCOMPARE(record.field("request"), requestId);
      QCOMPARE(record.field("operation"), route == LoggedRoute::DataUncertain ? QStringLiteral("CommitFile")
                                          : writing                           ? QStringLiteral("SetFilterEnabled")
                                                                              : QStringLiteral("GetFilterEnabled"));
      QCOMPARE(record.field("session"), writing ? QStringLiteral("implicit") : QStringLiteral("Current"));
    }
#if defined(UWF_DEBUG_LOGGING)
    const auto starts = matchingRecords(logs, "event", QStringLiteral("started"));
    QCOMPARE(starts.size(), std::size_t{1});
    QCOMPARE(starts.front().field("request"), requestId);
    const auto attempts = matchingRecords(logs, "event", QStringLiteral("attempt"));
    const auto probeAttempts = matchingRecords(attempts, "action", QStringLiteral("probe"));
    const auto executionAttempts = matchingRecords(attempts, "action", QStringLiteral("execute"));
    QCOMPARE(probeAttempts.size(), probes->size() * 2);
    QCOMPARE(executionAttempts.size(), calls->size() * 2);
    for (std::size_t index = 0; index < probes->size(); ++index) {
      const auto& call = probes->at(index);
      const auto label = QString::fromStdString(call.backend);
      const auto& started = probeAttempts[index * 2];
      const auto& finished = probeAttempts[index * 2 + 1];
      for (const auto* record : {&started, &finished}) {
        QCOMPARE(record->field("backend"), label);
        QCOMPARE(record->field("attempt"), QString::number(labels.indexOf(label) + 1));
      }
      QCOMPARE(started.field("result"), QStringLiteral("started"));
      const auto capability = route == LoggedRoute::Unavailable && call.backend == "WMI"   ? QStringLiteral("Unavailable")
                              : route == LoggedRoute::Unsupported && call.backend == "WMI" ? QStringLiteral("Unsupported")
                                                                                           : QStringLiteral("Supported");
      QCOMPARE(finished.field("result"), capability);
      QCOMPARE(finished.field("capability"), capability);
      QVERIFY(!finished.field("capability_reason").isEmpty());
    }
    for (std::size_t index = 0; index < calls->size(); ++index) {
      const auto& call = calls->at(index);
      const auto label = QString::fromStdString(call.backend);
      const auto& started = executionAttempts[index * 2];
      const auto& finished = executionAttempts[index * 2 + 1];
      for (const auto* record : {&started, &finished}) {
        QCOMPARE(record->field("backend"), label);
        QCOMPARE(record->field("attempt"), QString::number(labels.indexOf(label) + 1));
        QCOMPARE(record->field("capability"), QStringLiteral("Supported"));
      }
      QCOMPARE(started.field("result"), QStringLiteral("started"));
      const bool failed = route == LoggedRoute::Exhausted || route == LoggedRoute::BackendCanceled ||
                          (call.backend == "WMI" && (route == LoggedRoute::NoEffect || (writeEffect && isWrite(call.request))));
      QCOMPARE(finished.field("result"), failed ? QStringLiteral("failed") : QStringLiteral("success"));
      if (failed) {
        QCOMPARE(finished.field("kind"), route == LoggedRoute::BackendCanceled ? QStringLiteral("Canceled")
                                         : route == LoggedRoute::NoEffect      ? QStringLiteral("Unavailable")
                                                                               : QStringLiteral("Failed"));
        QVERIFY(!finished.field("reason").isEmpty());
      }
    }
    QCOMPARE(requestLogs.front().field("event"), QStringLiteral("started"));
#else
    QVERIFY(matchingRecords(logs, "event", QStringLiteral("started")).empty());
    QVERIFY(matchingRecords(logs, "event", QStringLiteral("attempt")).empty());
#endif
    QCOMPARE(requestLogs.back().field("event"), QStringLiteral("completed"));
    const auto& completed = requestLogs.back();
    QCOMPARE(completed.field("result"), success ? QStringLiteral("success") : QStringLiteral("failed"));
    const auto selected = route == LoggedRoute::PreCanceled || route == LoggedRoute::Exhausted ? QStringLiteral("none")
                          : skipped || route == LoggedRoute::NoEffect                          ? QStringLiteral("CSP")
                                                                                               : QStringLiteral("WMI");
    QCOMPARE(completed.field("backend"), selected);
    QCOMPARE(completed.field("executed_backend"), route == LoggedRoute::Exhausted ? QStringLiteral("Native") : selected);
    QCOMPARE(completed.field("stop"), success                           ? QStringLiteral("success")
                                      : writeEffect                     ? QStringLiteral("write-effect")
                                      : route == LoggedRoute::Exhausted ? QStringLiteral("exhausted")
                                                                        : QStringLiteral("canceled"));
    QCOMPARE(completed.field("effect"), writeEffect ? (route == LoggedRoute::Confirmed ? QStringLiteral("Confirmed") : QStringLiteral("Uncertain"))
                                        : writing   ? QStringLiteral("Confirmed")
                                                    : QStringLiteral("None"));
    if (!success) {
      QVERIFY(response.failure);
      QCOMPARE(completed.field("kind"),
               route == LoggedRoute::PreCanceled || route == LoggedRoute::BackendCanceled ? QStringLiteral("Canceled") : QStringLiteral("Failed"));
      QCOMPARE(completed.field("reason"), QString::fromStdString(response.failure->message));
    }
    const auto fallbacks = matchingRecords(requestLogs, "event", QStringLiteral("fallback"));
    QCOMPARE(fallbacks.size(), skipped || route == LoggedRoute::NoEffect ? std::size_t{1}
                                   : route == LoggedRoute::Exhausted         ? std::size_t{2}
                                                                             : std::size_t{0});
    for (std::size_t index = 0; index < fallbacks.size(); ++index) {
      QCOMPARE(fallbacks[index].field("attempt"), QString::number(index + 1));
      QCOMPARE(fallbacks[index].field("from"), labels[static_cast<int>(index)]);
      QCOMPARE(fallbacks[index].field("to"), labels[static_cast<int>(index + 1)]);
      QVERIFY(!fallbacks[index].field("cause").isEmpty());
      QCOMPARE(fallbacks[index].field("reason"), skipped ? QStringLiteral("capability-rejected") : QStringLiteral("execution-failed"));
      if (route == LoggedRoute::NoEffect) {
        QCOMPARE(fallbacks[index].level, QChar(u'I'));
        QCOMPARE(fallbacks[index].field("kind"), QStringLiteral("Unavailable"));
        QCOMPARE(fallbacks[index].field("effect"), QStringLiteral("None"));
        QCOMPARE(fallbacks[index].field("diagnostic_backend"), QStringLiteral("WMI"));
        QCOMPARE(fallbacks[index].field("diagnostic_operation"), QStringLiteral("SetFilterEnabled"));
        QCOMPARE(fallbacks[index].field("code"), QStringLiteral("0x800706BA"));
        QCOMPARE(fallbacks[index].field("detail"), QStringLiteral("original provider detail"));
      }
    }
  }

  void successfulWritesDoNotReadConfirmation_data() {
    QTest::addColumn<int>("setting");
    QTest::newRow("overlay-type") << 0;
    QTest::newRow("maximum-size") << 1;
    QTest::newRow("warning-threshold") << 2;
    QTest::newRow("registry-persistence") << 3;
    QTest::newRow("servicing-transition") << 4;
    QTest::newRow("saved-reset-policy") << 5;
  }
  void successfulWritesDoNotReadConfirmation() {
    QFETCH(int, setting);
    struct Setting {
      Request write;
      Request observe;
      Value expected;
    };
    const auto settings = std::to_array<Setting>({
        {SetNumber{NumberProperty::OverlayType, static_cast<std::uint32_t>(uwf::core::OverlayType::Disk)}, GetNumber{NumberProperty::OverlayType, Session::Next},
         static_cast<std::uint32_t>(uwf::core::OverlayType::Disk)},
        {SetNumber{NumberProperty::MaximumOverlaySize, 2048}, GetNumber{NumberProperty::MaximumOverlaySize, Session::Next}, std::uint32_t{2048}},
        {SetNumber{NumberProperty::WarningThreshold, 640}, GetNumber{NumberProperty::WarningThreshold, Session::Current}, std::uint32_t{640}},
        {SetBoolean{BooleanProperty::PersistTscal, true}, GetBoolean{BooleanProperty::PersistTscal, Session::Next}, true},
        {SetBoolean{BooleanProperty::ServicingEnabled, true}, GetBoolean{BooleanProperty::ServicingEnabled, Session::Next}, true},
        {SetNumber{NumberProperty::ResetPersistentStateSavedMode, static_cast<std::uint32_t>(ResetMode::Clear)},
         GetNumber{NumberProperty::ResetPersistentStateSavedMode, Session::Next}, static_cast<std::uint32_t>(ResetMode::Clear)},
    });
    const auto& scenario = settings.at(static_cast<std::size_t>(setting));
    uwf::simulation::FakeUwfBackend::State initial;
    initial.next.filterEnabled = true;
    const auto system = uwf::simulation::FakeUwfBackend::createSystem(initial);
    auto first = std::make_shared<uwf::simulation::FakeUwfBackend>(system, "first");
    auto second = std::make_shared<uwf::simulation::FakeUwfBackend>(system, "second");
    constexpr std::int64_t confirmationError = 408;
    first->inject({.request = scenario.observe,
                   .operation = {},
                   .timing = uwf::simulation::FakeUwfBackend::FaultTiming::Before,
                   .kind = ErrorKind::Unavailable,
                   .message = "confirmation read failed after the setting was applied",
                   .code = confirmationError});
    const auto result = FallbackUwf({first, second}).execute(scenario.write);
    QVERIFY(result.succeeded());
    QCOMPARE(result.effect, Effect::Confirmed);
    QCOMPARE(writes(*first), std::size_t{1});
    QVERIFY(second->trace().empty());
    const auto failedRead = first->execute(scenario.observe);
    QVERIFY(!failedRead.succeeded());
    QCOMPARE(failedRead.failure->kind, ErrorKind::Unavailable);
    const auto observed = first->execute(scenario.observe);
    QVERIFY(observed.succeeded());
    QVERIFY(observed.value == scenario.expected);
    if (setting == 0) QVERIFY((first->snapshot().next.overlayFlags & flags::passthrough) != 0);
    if (setting == 4) QVERIFY(!first->snapshot().next.filterEnabled);
  }

  void anUncertainSuccessIsAFailureAndNeverReplayed() {
    for (const bool matches : {false, true}) {
      const auto calls = std::make_shared<std::vector<Invocation>>();
      auto first = std::make_shared<Endpoint>("WMI", calls, [matches](const Request& request, const Context&) {
        if (isWrite(request)) return Response::success(std::monostate{}, Effect::Uncertain);
        return Response::success(matches);
      });
      auto fallback =
          std::make_shared<Endpoint>("CSP", calls, [](const Request&, const Context&) { return Response::success(std::monostate{}, Effect::Confirmed); });
      const SetBoolean request{BooleanProperty::FilterEnabled, true};
      const auto response = FallbackUwf({first, fallback}).execute(request);
      QVERIFY(!response.succeeded());
      QCOMPARE(response.effect, Effect::Uncertain);
      QCOMPARE(backends(calls, true), QStringList({"WMI"}));
      QCOMPARE(calls->size(), std::size_t{1});
      QVERIFY(calls->back().request == Request{request});
      try {
        (void)call(*first, request);
        QFAIL("Direct typed calls must also reject uncertain success");
      } catch (const Error& error) {
        QCOMPARE(error.failure().effect, Effect::Uncertain);
      }
      try {
        (void)uwf::app::callUwfWrite(uwf::app::PrecheckedUwf(first), request);
        QFAIL("Application writes must not accept an uncertain receipt");
      } catch (const uwf::app::OperationError& error) {
        QCOMPARE(error.writeEffect(), uwf::app::WriteEffect::Uncertain);
      }
    }
  }

  void applicationFailureKindsDoNotInferMeaningFromOpaqueNativeCodes() {
    using uwf::app::OperationFailureKind;
    const auto kinds = std::to_array<std::pair<ErrorKind, OperationFailureKind>>({{ErrorKind::Unsupported, OperationFailureKind::Unsupported},
                                                                                  {ErrorKind::Unavailable, OperationFailureKind::Unavailable},
                                                                                  {ErrorKind::AccessDenied, OperationFailureKind::AccessDenied},
                                                                                  {ErrorKind::NotFound, OperationFailureKind::NotFound},
                                                                                  {ErrorKind::InvalidArgument, OperationFailureKind::InvalidArgument},
                                                                                  {ErrorKind::Canceled, OperationFailureKind::Canceled},
                                                                                  {ErrorKind::ResourceExhausted, OperationFailureKind::ResourceExhausted},
                                                                                  {ErrorKind::Conflict, OperationFailureKind::Conflict},
                                                                                  {ErrorKind::Protocol, OperationFailureKind::Protocol},
                                                                                  {ErrorKind::Failed, OperationFailureKind::Failed}});
    for (const auto& [kind, expected] : kinds) {
      try {
        uwf::app::throwUwfOperationError(Error({kind, Effect::Uncertain, "original failure", {{"test-backend", "write", 0x80010105, "opaque native detail"}}}));
      } catch (const uwf::app::OperationError& error) {
        QCOMPARE(error.failureKind(), expected);
        QCOMPARE(error.writeEffect(), uwf::app::WriteEffect::Uncertain);
        QVERIFY(QString::fromUtf8(error.what()).contains(u"opaque native detail"));
        QCOMPARE(static_cast<std::uint32_t>(error.diagnostic().code), std::uint32_t{0x80010105});
      }
    }
  }

  void knownNoEffectFailuresFollowConfiguredPriorityAndPreserveDiagnostics() {
    const auto calls = std::make_shared<std::vector<Invocation>>();
    std::vector<std::shared_ptr<Backend>> chain;
    for (const auto name : {"WMI", "CSP", "Native"}) {
      chain.push_back(std::make_shared<Endpoint>(name, calls, [name](const Request& request, const Context&) {
        if (std::string_view(name) == "Native") return Response::success(std::monostate{}, Effect::Confirmed);
        return Response::fail(ErrorKind::Unavailable, std::string(name) + " unavailable before execution", Effect::None,
                              {{name, operationName(request), std::string_view(name) == "WMI" ? 101 : 102, std::string(name) + " condition detail"}});
      }));
    }
    const auto result = FallbackUwf(std::move(chain)).execute(SetBoolean{BooleanProperty::FilterEnabled, true});
    QVERIFY(result.succeeded());
    QCOMPARE(backends(calls), QStringList({"WMI", "CSP", "Native"}));
    QCOMPARE(result.attempts.size(), std::size_t{3});
    QVERIFY(hasDiagnostic(result, "WMI", 101, "WMI condition detail"));
    QVERIFY(hasDiagnostic(result, "CSP", 102, "CSP condition detail"));
    QCOMPARE(result.effect, Effect::Confirmed);
  }

  void capabilityFailuresSkipExecution_data() {
    QTest::addColumn<int>("failure");
    QTest::newRow("unsupported") << 0;
    QTest::newRow("unavailable") << 1;
    QTest::newRow("probe-exception") << 2;
  }
  void capabilityFailuresSkipExecution() {
    QFETCH(int, failure);
    const auto calls = std::make_shared<std::vector<Invocation>>();
    auto first = std::make_shared<Endpoint>("WMI", calls, Endpoint::Execute{}, [failure](const Request&) -> Capability {
      if (failure == 2) throw std::runtime_error("probe metadata failed");
      return {failure == 0 ? Support::Unsupported : Support::Unavailable, "required entry is absent"};
    });
    auto second = std::make_shared<Endpoint>("CSP", calls, [](const Request&, const Context&) { return Response::success(true); });
    FallbackUwf router({first, second});
    QCOMPARE(router.probe(GetBoolean{BooleanProperty::FilterEnabled}).support, Support::Supported);
    QVERIFY(calls->empty());
    const auto result = router.execute(GetBoolean{BooleanProperty::FilterEnabled});
    QVERIFY(result.succeeded());
    QVERIFY(std::get<bool>(result.value));
    QCOMPARE(backends(calls), QStringList{"CSP"});
    QCOMPARE(result.attempts.size(), std::size_t{2});
    QCOMPARE(result.attempts.front().backend, std::string("WMI"));
    QVERIFY(!result.attempts.front().capability.reason.empty());
  }

  void explicitNoEffectExceptionsCanFallBack() {
    const auto calls = std::make_shared<std::vector<Invocation>>();
    auto first = std::make_shared<Endpoint>("WMI", calls, [](const Request& request, const Context&) -> Response {
      throw Error({ErrorKind::Unsupported, Effect::None, "method rejected before invocation", {{"WMI", operationName(request), 201, "missing method"}}});
    });
    auto second =
        std::make_shared<Endpoint>("CSP", calls, [](const Request&, const Context&) { return Response::success(std::monostate{}, Effect::Confirmed); });
    const auto result = FallbackUwf({first, second}).execute(SetBoolean{BooleanProperty::FilterEnabled, true});
    QVERIFY(result.succeeded());
    QCOMPARE(backends(calls, true), QStringList({"WMI", "CSP"}));
    QVERIFY(hasDiagnostic(result, "WMI", 201, "missing method"));
  }

  void readFailuresAndMalformedResultsFallBack_data() {
    QTest::addColumn<int>("failure");
    QTest::newRow("provider-failure") << 0;
    QTest::newRow("standard-exception") << 1;
    QTest::newRow("wrong-result-type") << 2;
  }
  void readFailuresAndMalformedResultsFallBack() {
    QFETCH(int, failure);
    const auto calls = std::make_shared<std::vector<Invocation>>();
    auto first = std::make_shared<Endpoint>("WMI", calls, [failure](const Request&, const Context&) {
      if (failure == 1) throw std::runtime_error("read transport failed");
      if (failure == 2) return Response::success(false);  // GetNumber requires uint32, never bool.
      return Response::fail(ErrorKind::Failed, "provider read failed");
    });
    auto second = std::make_shared<Endpoint>("CSP", calls, [](const Request&, const Context&) { return Response::success(std::uint32_t{4096}); });
    const auto result = FallbackUwf({first, second}).execute(GetNumber{NumberProperty::MaximumOverlaySize});
    QVERIFY(result.succeeded());
    QCOMPARE(std::get<std::uint32_t>(result.value), std::uint32_t{4096});
    QCOMPARE(backends(calls), QStringList({"WMI", "CSP"}));
    QVERIFY(result.attempts.front().failure.has_value());
    QCOMPARE(result.attempts.front().failure->effect, Effect::None);
    if (failure == 2) QCOMPARE(result.attempts.front().failure->kind, ErrorKind::Protocol);
  }

  void afterEffectFailureRemainsUnknownAfterAnotherBackendObservesTheTarget() {
    const auto shared = uwf::simulation::FakeUwfBackend::createSystem();
    auto wmi = std::make_shared<uwf::simulation::FakeUwfBackend>(shared, "WMI");
    auto csp = std::make_shared<uwf::simulation::FakeUwfBackend>(shared, "CSP");
    auto native = std::make_shared<uwf::simulation::FakeUwfBackend>(shared, "Native");
    const Request write = SetBoolean{BooleanProperty::FilterEnabled, true};
    wmi->inject({.request = write,
                 .operation = {},
                 .timing = uwf::simulation::FakeUwfBackend::FaultTiming::AfterEffect,
                 .kind = ErrorKind::Failed,
                 .message = "reply was lost after the write",
                 .code = 301});
    const auto calls = std::make_shared<std::vector<Invocation>>();
    auto first = std::make_shared<Endpoint>(
        "WMI", calls,
        [wmi, write](const Request& request, const Context& context) {
          auto response = wmi->execute(request, context);
          // The command itself needs the Next value for its CLI precheck.
          // Lose the observation entry point only after that command ran.
          if (request == write)
            wmi->setCapability(GetBoolean{BooleanProperty::FilterEnabled, Session::Next}, {Support::Unavailable, "WMI readback unavailable"});
          return response;
        },
        [wmi](const Request& request) { return wmi->probe(request); });
    const auto result = FallbackUwf({first, csp, native}).execute(write);
    QVERIFY(!result.succeeded());
    QCOMPARE(result.effect, Effect::Uncertain);
    QVERIFY(csp->snapshot().next.filterEnabled);
    QCOMPARE(writes(*wmi), std::size_t{1});
    QCOMPARE(writes(*csp), std::size_t{0});
    QCOMPARE(writes(*native), std::size_t{0});
    QVERIFY(csp->trace().empty());
    QVERIFY(hasDiagnostic(result, "WMI", 301, "reply was lost"));
  }

  void exclusionReadbackDelegatesNameIdentityToTheProvider_data() {
    QTest::addColumn<bool>("registry");
    QTest::addColumn<int>("action");
    QTest::addColumn<bool>("observedPresent");
    QTest::addColumn<bool>("targetMatches");
    for (const bool registry : {false, true}) {
      const auto prefix = registry ? QStringLiteral("registry-") : QStringLiteral("file-");
      QTest::newRow(qPrintable(prefix + u"add-normalized-case")) << registry << static_cast<int>(ExclusionAction::Add) << true << true;
      QTest::newRow(qPrintable(prefix + u"remove-absent")) << registry << static_cast<int>(ExclusionAction::Remove) << false << true;
      QTest::newRow(qPrintable(prefix + u"remove-still-present-normalized-case")) << registry << static_cast<int>(ExclusionAction::Remove) << true << false;
      QTest::newRow(qPrintable(prefix + u"clear-empty-list")) << registry << static_cast<int>(ExclusionAction::Clear) << false << true;
    }
  }

  void visibleTargetNeverReplacesAFailedCompositeApi_data() {
    QTest::addColumn<int>("index");
    for (std::size_t index = 0; index < visibleTargets.size(); ++index) QTest::newRow(visibleTargets[index].name) << static_cast<int>(index);
  }
  void visibleTargetNeverReplacesAFailedCompositeApi() {
    QFETCH(int, index);
    const auto& test = visibleTargets.at(static_cast<std::size_t>(index));
    const auto calls = std::make_shared<std::vector<Invocation>>();
    auto first = std::make_shared<Endpoint>("WMI", calls, [&test](const Request& request, const Context&) {
      if (isWrite(request)) return Response::fail(ErrorKind::Failed, "a later API step failed after changing visible state", Effect::Uncertain);
      if (request != test.read) return Response::fail(ErrorKind::Protocol, "unexpected observation");
      Response response;
      response.value = test.observed;
      return response;
    });
    auto second = std::make_shared<Endpoint>("CSP", calls);
    const auto result = FallbackUwf({first, second}).execute(test.write);
    QVERIFY(!result.succeeded());
    QCOMPARE(result.failure->message, std::string("a later API step failed after changing visible state"));
    QCOMPARE(result.effect, Effect::Uncertain);
    QCOMPARE(calls->size(), std::size_t{1});
    QVERIFY(calls->back().request == test.write);
    QCOMPARE(backends(calls, true), QStringList{"WMI"});
    QVERIFY(std::ranges::none_of(result.failure->diagnostics, [](const auto& item) { return item.detail.find("Readback") != std::string::npos; }));
  }
  void exclusionReadbackDelegatesNameIdentityToTheProvider() {
    QFETCH(bool, registry);
    QFETCH(int, action);
    QFETCH(bool, observedPresent);
    QFETCH(bool, targetMatches);
    const auto edit = static_cast<ExclusionAction>(action);
    const std::string volume = "11111111-2222-3333-4444-555555555555";
    const std::string requested = registry ? "HKEY_LOCAL_MACHINE\\software\\case" : "\\data\\cache";
    const std::string canonical = registry ? "HKEY_LOCAL_MACHINE\\SOFTWARE\\Case" : "\\Data\\Cache";
    const Request request = registry ? Request{EditRegistryExclusion{requested, edit}} : Request{EditFileExclusion{volume, requested, edit}};
    const auto calls = std::make_shared<std::vector<Invocation>>();
    auto first = std::make_shared<Endpoint>("WMI", calls, [observedPresent, canonical](const Request& readback, const Context&) {
      if (isWrite(readback)) return Response::fail(ErrorKind::Failed, "write acknowledgement was lost", Effect::Uncertain);
      if (std::holds_alternative<FindFileExclusion>(readback) || std::holds_alternative<FindRegistryExclusion>(readback))
        return Response::success(observedPresent);
      return Response::success(observedPresent ? std::vector<std::string>{canonical} : std::vector<std::string>{});
    });
    auto second =
        std::make_shared<Endpoint>("CSP", calls, [](const Request&, const Context&) { return Response::success(std::monostate{}, Effect::Confirmed); });
    const auto result = FallbackUwf({first, second}).execute(request);
    QVERIFY(!result.succeeded());
    QCOMPARE(result.effect, Effect::Uncertain);
    (void)targetMatches;
    QCOMPARE(backends(calls), QStringList{"WMI"});
    QCOMPARE(calls->size(), std::size_t{1});
  }

  void unresolvedWritesNeverReachLowerPriorityWriters_data() {
    QTest::addColumn<int>("failure");
    QTest::newRow("readback-mismatch") << 0;
    QTest::newRow("readback-unavailable") << 1;
    QTest::newRow("write-standard-exception") << 2;
    QTest::newRow("write-malformed-result") << 3;
  }
  void unresolvedWritesNeverReachLowerPriorityWriters() {
    QFETCH(int, failure);
    const auto calls = std::make_shared<std::vector<Invocation>>();
    auto first = std::make_shared<Endpoint>("WMI", calls, [failure](const Request& request, const Context&) {
      if (!isWrite(request)) return failure == 1 ? Response::fail(ErrorKind::Unavailable, "readback unavailable") : Response::success(false);
      if (failure == 2) throw std::runtime_error("write may have reached the provider");
      if (failure == 3) return Response::success(true, Effect::Confirmed);  // SetBoolean requires monostate.
      return Response::fail(ErrorKind::Failed, "write result is unknown", Effect::Uncertain);
    });
    auto second = std::make_shared<Endpoint>("CSP", calls, [failure](const Request& request, const Context&) {
      if (isWrite(request)) return Response::success(std::monostate{}, Effect::Confirmed);
      return failure == 1 ? Response::fail(ErrorKind::Unavailable, "second readback unavailable") : Response::success(false);
    });
    const auto result = FallbackUwf({first, second}).execute(SetBoolean{BooleanProperty::FilterEnabled, true});
    QVERIFY(!result.succeeded());
    QCOMPARE(result.effect, Effect::Uncertain);
    QCOMPARE(backends(calls, true), QStringList{"WMI"});
    if (failure == 3) QCOMPARE(result.failure->kind, ErrorKind::Protocol);
  }

  void operationsWithoutAuthoritativeReadbackCannotBeReplayed() {
    const std::vector<Request> requests{CommitFile{volumeId, "\\file"},
                                        CommitFileDeletion{volumeId, "\\file"},
                                        CommitRegistry{"HKEY_LOCAL_MACHINE\\Software\\Test", "Value"},
                                        CommitRegistryDeletion{"HKEY_LOCAL_MACHINE\\Software\\Test", {}},
                                        Power{PowerAction::Shutdown},
                                        Power{PowerAction::Restart},
                                        ResetSettings{},
                                        UpdateWindows{}};
    for (const auto& request : requests) {
      const auto calls = std::make_shared<std::vector<Invocation>>();
      auto first = std::make_shared<Endpoint>("WMI", calls, [](const Request&, const Context&) {
        return Response::fail(ErrorKind::Failed, "operation may already have happened", Effect::Uncertain);
      });
      auto second =
          std::make_shared<Endpoint>("CSP", calls, [](const Request&, const Context&) { return Response::success(std::monostate{}, Effect::Confirmed); });
      const auto result = FallbackUwf({first, second}).execute(request);
      QVERIFY2(!result.succeeded(), operationName(request).c_str());
      QCOMPARE(result.effect, Effect::Uncertain);
      QCOMPARE(backends(calls), QStringList{"WMI"});
    }
  }

  void terminalFailureRetainsEveryAttemptDiagnostic() {
    const auto calls = std::make_shared<std::vector<Invocation>>();
    std::vector<std::shared_ptr<Backend>> chain;
    std::int64_t code = 400;
    for (const auto name : {"WMI", "CSP", "Native"}) {
      ++code;
      chain.push_back(std::make_shared<Endpoint>(name, calls, [name, code](const Request& request, const Context&) {
        return Response::fail(ErrorKind::Failed, "read failed", Effect::None, {{name, operationName(request), code, std::string(name) + " native detail"}});
      }));
    }
    const auto result = FallbackUwf(std::move(chain)).execute(GetBoolean{BooleanProperty::FilterEnabled});
    QVERIFY(!result.succeeded());
    QCOMPARE(result.attempts.size(), std::size_t{3});
    QCOMPARE(backends(calls), QStringList({"WMI", "CSP", "Native"}));
    QVERIFY(hasDiagnostic(result, "WMI", 401, "WMI native detail"));
    QVERIFY(hasDiagnostic(result, "CSP", 402, "CSP native detail"));
    QVERIFY(hasDiagnostic(result, "Native", 403, "Native native detail"));
    QCOMPARE(result.failure->diagnostics.size(), std::size_t{3});
    QCOMPARE(result.failure->diagnostics.back().code, std::int64_t{403});
    const auto formatted = QString::fromStdString(uwf::app::uwfDiagnostics(Error(*result.failure, result.attempts)));
    QCOMPARE(formatted.count(QStringLiteral("WMI native detail")), 1);
    QCOMPARE(formatted.count(QStringLiteral("CSP native detail")), 1);
    QCOMPARE(formatted.count(QStringLiteral("Native native detail")), 1);
  }

  void nestedAttemptsSurviveAnExceptionOrMalformedResponse_data() {
    QTest::addColumn<int>("failure");
    QTest::newRow("returned-failure") << 0;
    QTest::newRow("thrown-failure") << 1;
    QTest::newRow("malformed-response") << 2;
    QTest::newRow("probe-exception") << 3;
  }
  void nestedAttemptsSurviveAnExceptionOrMalformedResponse() {
    QFETCH(int, failure);
    const auto calls = std::make_shared<std::vector<Invocation>>();
    const std::vector<Attempt> nested{{"inner",
                                       {Support::Supported, "nested provider"},
                                       Failure{ErrorKind::Failed, Effect::None, "nested read failed", {{"inner", "Read", 501, "nested native detail"}}}}};
    const auto execute = [failure, nested](const Request&, const Context&) -> Response {
      auto response = failure == 2 ? Response::success(false) : Response::fail(ErrorKind::Failed, "wrapper read failed");
      response.attempts = nested;
      if (failure == 1) throw Error(*response.failure, response.attempts);
      return response;
    };
    const auto probe = [failure, nested](const Request&) -> Capability {
      if (failure == 3) throw Error({ErrorKind::Failed, Effect::None, "nested probe failed", {}}, nested);
      return {Support::Supported, "wrapper supports this request"};
    };
    auto first = std::make_shared<Endpoint>("wrapper", calls, execute, probe);
    auto second = std::make_shared<Endpoint>("CSP", calls, [](const Request&, const Context&) { return Response::success(std::uint32_t{2048}); });
    const auto result = FallbackUwf({first, second}).execute(GetNumber{NumberProperty::MaximumOverlaySize});
    QVERIFY(result.succeeded());
    QVERIFY(hasDiagnostic(result, "inner", 501, "nested native detail"));
    QCOMPARE(std::ranges::count(result.attempts, std::string("inner"), &Attempt::backend), 1);
  }

  void typedCallPreservesMalformedWriteUncertaintyAndNestedAttempts() {
    const auto calls = std::make_shared<std::vector<Invocation>>();
    const Endpoint backend("wrapper", calls, [](const Request&, const Context&) {
      auto response = Response::success(true);  // A setter must return monostate.
      response.attempts.push_back({"inner", {Support::Supported, "nested provider"}, {}});
      return response;
    });
    try {
      static_cast<void>(call(backend, SetBoolean{BooleanProperty::FilterEnabled, true}));
      QFAIL("A malformed write response was accepted");
    } catch (const Error& error) {
      QCOMPARE(error.failure().kind, ErrorKind::Protocol);
      QCOMPARE(error.failure().effect, Effect::Uncertain);
      QCOMPARE(error.attempts().size(), std::size_t{1});
      QCOMPARE(error.attempts().front().backend, std::string("inner"));
    }
  }

  void formattingKeepsTheFinalCancellationReasonWithoutRepeatingNativeEvidence() {
    const Error error(
        {ErrorKind::Canceled, Effect::None, "canceled before the next backend", {}},
        {{"WMI", {Support::Supported, "available"}, Failure{ErrorKind::Failed, Effect::None, "first read failed", {{"WMI", "Read", 502, "native evidence"}}}}});
    const auto formatted = QString::fromStdString(uwf::app::uwfDiagnostics(error));
    QVERIFY(formatted.contains(u"canceled before the next backend"));
    QCOMPARE(formatted.count(QStringLiteral("native evidence")), 1);
  }

  void ordinaryExceptionsKeepTheirOriginalMessageAtTheApplicationBoundary() {
    const std::string message = "original runtime failure\n原始错误详情";
    const Failure failure{ErrorKind::Failed, Effect::None, message, {{"WMI", "Read", 0, message}}};
    const Error error(failure, {{"WMI", {Support::Unknown, "entry point discovered at runtime"}, failure}});
    try {
      uwf::app::throwUwfOperationError(error);
    } catch (const uwf::app::OperationError& operation) {
      QCOMPARE(std::string(operation.what()), message);
      QCOMPARE(operation.failureKind(), uwf::app::OperationFailureKind::Failed);
    }
  }

  void anAfterEffectCancellationStillUsesAvailableReadback() {
    const auto shared = uwf::simulation::FakeUwfBackend::createSystem();
    auto first = std::make_shared<uwf::simulation::FakeUwfBackend>(shared, "WMI");
    auto second = std::make_shared<uwf::simulation::FakeUwfBackend>(shared, "CSP");
    const Request request = SetBoolean{BooleanProperty::FilterEnabled, true};
    first->inject({.request = request,
                   .operation = {},
                   .timing = uwf::simulation::FakeUwfBackend::FaultTiming::AfterEffect,
                   .kind = ErrorKind::Canceled,
                   .message = "cancellation reported after submission",
                   .code = 503});
    const auto result = FallbackUwf({first, second}).execute(request);
    QVERIFY(!result.succeeded());
    QCOMPARE(result.failure->kind, ErrorKind::Canceled);
    QCOMPARE(result.effect, Effect::Uncertain);
    QCOMPARE(writes(*first), std::size_t{1});
    QCOMPARE(writes(*second), std::size_t{0});
  }

  void expensiveReadCompletionControlsAutomaticFallback_data() {
    QTest::addColumn<int>("completionValue");
    QTest::addColumn<int>("kindValue");
    for (const auto completion : {ReadCompletion::NotDispatched, ReadCompletion::ProviderCompleted, ReadCompletion::Unknown})
      for (const auto kind : {ErrorKind::Unavailable, ErrorKind::Unsupported, ErrorKind::Protocol, ErrorKind::ResourceExhausted})
        QTest::newRow(qPrintable(QStringLiteral("completion-%1/kind-%2").arg(int(completion)).arg(int(kind)))) << int(completion) << int(kind);
  }
  void expensiveReadCompletionControlsAutomaticFallback() {
    QFETCH(int, completionValue);
    QFETCH(int, kindValue);
    const auto completion = static_cast<ReadCompletion>(completionValue);
    const auto calls = std::make_shared<std::vector<Invocation>>();
    auto first = std::make_shared<Endpoint>("first", calls, [=](const Request&, const Context&) {
      return Response::fail(static_cast<ErrorKind>(kindValue), "single read failed", Effect::None, {}, completion);
    });
    auto second = std::make_shared<Endpoint>("second", calls, [](const Request&, const Context&) { return Response::success(std::vector<OverlayFile>{}); });
    const auto result = FallbackUwf({first, second}).execute(GetOverlayFiles{volumeId});
    if (completion == ReadCompletion::NotDispatched) {
      QVERIFY(result.succeeded());
      QCOMPARE(backends(calls), (QStringList{"first", "second"}));
    } else {
      QVERIFY(result.failure);
      QCOMPARE(result.failure->readCompletion, completion);
      QCOMPARE(backends(calls), QStringList{"first"});
      QCOMPARE(result.attempts.size(), std::size_t{1});
      QCOMPARE(result.attempts.front().failure->readCompletion, completion);
    }
  }
  void anUntypedEnumerationFailureCannotStartAnotherProvider() {
    const auto calls = std::make_shared<std::vector<Invocation>>();
    auto first = std::make_shared<Endpoint>("first", calls, [](const Request&, const Context&) -> Response { throw std::runtime_error("lost response"); });
    auto second = std::make_shared<Endpoint>("second", calls);
    const auto result = FallbackUwf({first, second}).execute(GetOverlayFiles{volumeId});
    QVERIFY(result.failure);
    QCOMPARE(result.failure->readCompletion, ReadCompletion::Unknown);
    QCOMPARE(backends(calls), QStringList{"first"});
  }
  void aMalformedEnumerationResponseRemainsACompletedRead() {
    const auto calls = std::make_shared<std::vector<Invocation>>();
    auto first = std::make_shared<Endpoint>("first", calls, [](const Request&, const Context&) { return Response::success(true); });
    auto second = std::make_shared<Endpoint>("second", calls);
    const auto result = FallbackUwf({first, second}).execute(GetOverlayFiles{volumeId});
    QVERIFY(result.failure);
    QCOMPARE(result.failure->kind, ErrorKind::Protocol);
    QCOMPARE(result.failure->readCompletion, ReadCompletion::ProviderCompleted);
    QCOMPARE(backends(calls), QStringList{"first"});
  }
  void cancellationStopsBeforeTheNextBackend_data() {
    QTest::addColumn<bool>("preCanceled");
    QTest::newRow("already-canceled") << true;
    QTest::newRow("backend-canceled") << false;
  }
  void cancellationStopsBeforeTheNextBackend() {
    QFETCH(bool, preCanceled);
    const auto calls = std::make_shared<std::vector<Invocation>>();
    auto first = std::make_shared<Endpoint>("WMI", calls, [](const Request&, const Context&) { return Response::fail(ErrorKind::Canceled, "canceled"); });
    auto second = std::make_shared<Endpoint>("CSP", calls, [](const Request&, const Context&) { return Response::success(true); });
    std::stop_source stop;
    if (preCanceled) stop.request_stop();
    const auto result = FallbackUwf({first, second}).execute(GetBoolean{BooleanProperty::FilterEnabled}, {stop.get_token()});
    QVERIFY(!result.succeeded());
    QCOMPARE(result.failure->kind, ErrorKind::Canceled);
    QCOMPARE(result.effect, Effect::None);
    QCOMPARE(backends(calls), preCanceled ? QStringList{} : QStringList{"WMI"});
  }

  void backendPluginsAreOrderedDataRatherThanFixedProtocolCases() {
    const auto calls = std::make_shared<std::vector<Invocation>>();
    std::vector<std::shared_ptr<Backend>> chain;
    for (const auto name : {"WMI", "CSP", "Native"})
      chain.push_back(
          std::make_shared<Endpoint>(name, calls, Endpoint::Execute{}, [](const Request&) { return Capability{Support::Unsupported, "not provided"}; }));
    chain.push_back(std::make_shared<Endpoint>("future-cli", calls, [](const Request&, const Context&) { return Response::success(std::uint32_t{8192}); }));
    const auto result = FallbackUwf(std::move(chain)).execute(GetNumber{NumberProperty::MaximumOverlaySize});
    QVERIFY(result.succeeded());
    QCOMPARE(std::get<std::uint32_t>(result.value), std::uint32_t{8192});
    QCOMPARE(backends(calls), QStringList{"future-cli"});
    QCOMPARE(result.attempts.size(), std::size_t{4});
    QCOMPARE(result.attempts.back().backend, std::string("future-cli"));
  }

  void routerPassesOverlayIntentThroughWithoutItsOwnReadModifyWrite() {
    const auto calls = std::make_shared<std::vector<Invocation>>();
    const SetOverlayOption requested{OverlayOption::Persistent, true};
    auto first = std::make_shared<Endpoint>("WMI", calls, [](const Request&, const Context&) { return Response::fail(ErrorKind::Unsupported, "no entry"); });
    auto second =
        std::make_shared<Endpoint>("CSP", calls, [](const Request&, const Context&) { return Response::success(std::monostate{}, Effect::Confirmed); });
    const auto result = FallbackUwf({first, second}).execute(requested);
    QVERIFY(result.succeeded());
    QCOMPARE(calls->size(), std::size_t{2});
    for (const auto& call : *calls) QVERIFY(call.request == Request{requested});
  }

  void backendPreservesUnknownBitsForApplicationIntentAcrossFallback() {
    uwf::simulation::FakeUwfBackend::State initial;
    initial.current.overlayType = initial.next.overlayType = static_cast<std::uint32_t>(uwf::core::OverlayType::Disk);
    initial.next.filterEnabled = true;
    constexpr std::uint32_t unknownFlags = 0x80000000U;
    initial.current.overlayFlags = initial.next.overlayFlags = unknownFlags | flags::persistent;
    const auto shared = uwf::simulation::FakeUwfBackend::createSystem(initial);
    auto wmi = std::make_shared<uwf::simulation::FakeUwfBackend>(shared, "WMI");
    auto csp = std::make_shared<uwf::simulation::FakeUwfBackend>(shared, "CSP");
    auto native = std::make_shared<uwf::simulation::FakeUwfBackend>(shared, "Native");
    wmi->setCapability(GetNumber{NumberProperty::OverlayFlags, Session::Current}, {Support::Unsupported, "no overlay-flags property"});
    wmi->setCapability(GetNumber{NumberProperty::OverlayFlags, Session::Next}, {Support::Unsupported, "no overlay-flags property"});
    wmi->setCapability(SetNumber{NumberProperty::OverlayFlags, unknownFlags | flags::persistent | flags::passthrough},
                       {Support::Unsupported, "no overlay-flags setter"});
    auto router = std::make_shared<FallbackUwf>(std::vector<std::shared_ptr<Backend>>{wmi, csp, native});
    auto operations = std::make_shared<uwf::app::PrecheckedUwf>(router);
    QVERIFY(operations->refreshState().succeeded());
    const auto repository = uwf::app::uwfConfigurationRepository(operations);
    const auto baseline = repository->publishedOverlayPolicy();
    uwf::app::OverlayPolicyDelta changes;
    changes.passthrough = true;
    const auto result = repository->applyOverlayPolicy(changes, baseline);
    QVERIFY(!result.failed());
    QCOMPARE(csp->snapshot().next.overlayFlags, unknownFlags | flags::persistent | flags::passthrough);
    QCOMPARE(csp->snapshot().current.overlayFlags, initial.current.overlayFlags);
    QCOMPARE(writes(*wmi), std::size_t{0});
    QCOMPARE(writes(*csp), std::size_t{1});
    QCOMPARE(writes(*native), std::size_t{0});
  }

  void authoritativePreDispatchWriteFailuresStopWithoutUncertainty_data() {
    QTest::addColumn<ErrorKind>("kind");
    QTest::newRow("not-found") << ErrorKind::NotFound;
    QTest::newRow("conflict") << ErrorKind::Conflict;
    QTest::newRow("invalid-argument") << ErrorKind::InvalidArgument;
    QTest::newRow("access-denied") << ErrorKind::AccessDenied;
  }
  void authoritativePreDispatchWriteFailuresStopWithoutUncertainty() {
    QFETCH(ErrorKind, kind);
    const auto calls = std::make_shared<std::vector<Invocation>>();
    auto first = std::make_shared<Endpoint>("WMI", calls, [kind](const Request& request, const Context&) {
      return Response::fail(kind, "authoritative pre-dispatch write rejection", Effect::None, {{"WMI", operationName(request), 701, "authoritative"}});
    });
    auto second = std::make_shared<Endpoint>("CSP", calls, [](const Request&, const Context&) {
      return Response::fail(ErrorKind::Failed, "CSP should not be dispatched", Effect::Uncertain);
    });
    const auto result = FallbackUwf({first, second}).execute(SetVolume{volumeId, VolumeProperty::Protected, true});
    QVERIFY(result.failure);
    QCOMPARE(result.failure->kind, kind);
    QCOMPARE(result.effect, Effect::None);
    QCOMPARE(result.failure->effect, Effect::None);
    QCOMPARE(backends(calls), QStringList{"WMI"});
    QCOMPARE(result.attempts.size(), std::size_t{1});
    QVERIFY(hasDiagnostic(result, "WMI", 701, "authoritative"));
  }

  void optionalCapabilitiesDegradePerFieldWhileMissingCoreInventoryBlocksWrites() {
    uwf::simulation::FakeUwfBackend::State initial;
    initial.current.filterEnabled = true;
    initial.next.filterEnabled = true;
    initial.current.overlayType = initial.next.overlayType = static_cast<std::uint32_t>(uwf::core::OverlayType::RAM);
    initial.current.maximumOverlaySize = initial.next.maximumOverlaySize = 2048;
    initial.current.warningThreshold = initial.next.warningThreshold = 512;
    initial.current.criticalThreshold = initial.next.criticalThreshold = 1024;
    initial.current.volumes[volumeId].volume = {volumeId, "C:", true, false, {}};
    initial.next = initial.current;
    const auto shared = uwf::simulation::FakeUwfBackend::createSystem(initial);
    auto provider = std::make_shared<uwf::simulation::FakeUwfBackend>(shared, "Primary");
    const Capability unsupported{Support::Unsupported, "Provider does not expose this property"};
    provider->setCapability(GetNumber{NumberProperty::OverlayFlags, Session::Current}, unsupported);
    provider->setCapability(GetNumber{NumberProperty::OverlayFlags, Session::Next}, unsupported);
    provider->setCapability(GetNumber{NumberProperty::ResetPersistentState}, unsupported);
    provider->setCapability(GetBoolean{BooleanProperty::OverlayCommit}, unsupported);

    const auto calls = std::make_shared<std::vector<Invocation>>();
    const auto probeUnavailable = [](const Request&) { return Capability{Support::Unavailable, "transport absent on host"}; };
    auto absentCsp = std::make_shared<Endpoint>("CSP", calls, Endpoint::Execute{}, probeUnavailable);
    auto absentNative = std::make_shared<Endpoint>("Native", calls, Endpoint::Execute{}, probeUnavailable);
    auto completeCoreRouter = std::make_shared<FallbackUwf>(std::vector<std::shared_ptr<Backend>>{provider, absentCsp, absentNative});
    auto completeCoreSystem = std::make_shared<uwf::app::PrecheckedUwf>(completeCoreRouter);
    const auto refreshed = completeCoreSystem->refreshState();
    QVERIFY2(refreshed.succeeded(), refreshed.failure ? refreshed.failure->message.c_str() : "");
    QVERIFY(!completeCoreSystem->state().refreshFailure.has_value());
    const auto write = completeCoreSystem->execute(SetNumber{NumberProperty::WarningThreshold, 768});
    QVERIFY2(write.succeeded(), write.failure ? write.failure->message.c_str() : "");
    QCOMPARE(provider->snapshot().next.warningThreshold, std::uint32_t{768});

    // If a supporting Native backend fails Next.OverlayFlags at runtime while
    // offline configuration writes are otherwise admitted, refresh records the
    // field failure without blocking unrelated writes; operations requiring
    // complete Next.OverlayFlags (SetOverlayOption) reject with that failure.
    auto offlineShared = uwf::simulation::FakeUwfBackend::createSystem(initial);
    {
      auto offlineState = initial;
      offlineState.current.filterEnabled = false;
      offlineShared = uwf::simulation::FakeUwfBackend::createSystem(offlineState);
    }
    auto offlineProvider = std::make_shared<uwf::simulation::FakeUwfBackend>(offlineShared, "Primary");
    offlineProvider->setCapability(GetNumber{NumberProperty::OverlayFlags, Session::Next}, unsupported);
    auto failingNative = std::make_shared<Endpoint>(
        "Native", calls,
        [](const Request&, const Context&) { return Response::fail(ErrorKind::Unavailable, "native runtime read failed"); },
        [](const Request& req) {
          const auto* num = std::get_if<GetNumber>(&req);
          if (num && num->property == NumberProperty::OverlayFlags && num->session == Session::Next) return Capability{Support::Supported, {}};
          return Capability{Support::Unavailable, "absent"};
        });
    auto partialFailureRouter = std::make_shared<FallbackUwf>(std::vector<std::shared_ptr<Backend>>{offlineProvider, absentCsp, failingNative});
    auto partialFailureSystem = std::make_shared<uwf::app::PrecheckedUwf>(partialFailureRouter);
    const auto partialRefresh = partialFailureSystem->refreshState();
    QVERIFY2(partialRefresh.succeeded(), partialRefresh.failure ? partialRefresh.failure->message.c_str() : "");
    QVERIFY(!partialFailureSystem->state().refreshFailure.has_value());
    QVERIFY(partialFailureSystem->state().next.overlayFlags.isFailed());
    const auto rejectedFlagWrite = partialFailureSystem->execute(SetOverlayOption{uwf::core::OverlayOption::Passthrough, true});
    QVERIFY(rejectedFlagWrite.failure.has_value());
    QCOMPARE(rejectedFlagWrite.failure->kind, ErrorKind::Unavailable);
    const auto unrelatedWrite = partialFailureSystem->execute(SetNumber{NumberProperty::WarningThreshold, 640});
    QVERIFY2(unrelatedWrite.succeeded(), unrelatedWrite.failure ? unrelatedWrite.failure->message.c_str() : "");

    // When no backend provides GetVolumes at all, refresh still fails and
    // blocks writes until a volume inventory is available.
    auto noVolumes = std::make_shared<uwf::simulation::FakeUwfBackend>(shared, "NoVolumes");
    noVolumes->setCapability(GetVolumes{Session::Current}, unsupported);
    noVolumes->setCapability(GetVolumes{Session::Next}, unsupported);
    noVolumes->setCapability(GetNumber{NumberProperty::OverlayFlags, Session::Current}, unsupported);
    noVolumes->setCapability(GetNumber{NumberProperty::OverlayFlags, Session::Next}, unsupported);
    noVolumes->setCapability(GetNumber{NumberProperty::ResetPersistentState}, unsupported);
    noVolumes->setCapability(GetBoolean{BooleanProperty::OverlayCommit}, unsupported);
    auto noVolumesRouter = std::make_shared<FallbackUwf>(std::vector<std::shared_ptr<Backend>>{noVolumes, absentCsp, absentNative});
    auto noVolumesSystem = std::make_shared<uwf::app::PrecheckedUwf>(noVolumesRouter);
    const auto noVolumesRefresh = noVolumesSystem->refreshState();
    QVERIFY(noVolumesRefresh.failure.has_value());
    QVERIFY(noVolumesSystem->state().refreshFailure.has_value());
    const auto blockedWrite = noVolumesSystem->execute(SetNumber{NumberProperty::WarningThreshold, 512});
    QVERIFY(blockedWrite.failure.has_value());
  }

  void fallbackPreferenceDefersBehindPrimaryAndPreservesFifoOrder() {
    const auto preferFallbackVolumes = [](const Request& request) { return std::holds_alternative<GetVolumes>(request); };
    const VolumeInventory wmiVolumes{{{volumeId, "C:", true, false, std::nullopt}}, false};
    const VolumeInventory cspVolumes{{{volumeId, "C:", true, true, std::nullopt}}, true};
    const VolumeInventory nativeVolumes{{{volumeId, "C:", false, true, std::nullopt}}, true};

    // 1. Default [Fallback(WMI), Primary(CSP), Primary(Native)]: CSP handles GetVolumes
    // directly without probing WMI or emitting any fallback event.
    {
      uwf::clearLogLines();
      const auto calls = std::make_shared<std::vector<Invocation>>();
      const auto probes = std::make_shared<std::vector<Invocation>>();
      auto wmi = std::make_shared<Endpoint>(
          "WMI", calls, [&](const Request&, const Context&) { return Response::success(wmiVolumes); },
          [probes](const Request& request) {
            probes->push_back({"WMI", request});
            return Capability{Support::Unknown, "best-effort"};
          },
          Endpoint::Name{}, preferFallbackVolumes);
      auto csp = std::make_shared<Endpoint>(
          "CSP", calls, [&](const Request&, const Context&) { return Response::success(cspVolumes); },
          [probes](const Request& request) {
            probes->push_back({"CSP", request});
            return Capability{Support::Unknown, "csp"};
          });
      auto native = std::make_shared<Endpoint>(
          "Native", calls, [&](const Request&, const Context&) { return Response::success(nativeVolumes); },
          [probes](const Request& request) {
            probes->push_back({"Native", request});
            return Capability{Support::Supported, "native"};
          });
      const FallbackUwf router({wmi, csp, native});
      QCOMPARE(router.probe(GetVolumes{Session::Current}).support, Support::Supported);
      // probeImpl short-circuits before probing Fallback once a Primary returns Supported.
      QCOMPARE(backends(probes), (QStringList{"CSP", "Native"}));
      probes->clear();
      uwf::clearLogLines();
      const auto result = router.execute(GetVolumes{Session::Current});
      QVERIFY(result.succeeded());
      QCOMPARE(std::get<VolumeInventory>(result.value), cspVolumes);
      QCOMPARE(backends(probes), QStringList{"CSP"});
      QCOMPARE(backends(calls), QStringList{"CSP"});
      QVERIFY(matchingRecords(routingRecords(), "event", QStringLiteral("fallback")).empty());
    }

    // 2. [Primary(CSP fails), Fallback(WMI), Primary(Native)]: WMI is never probed
    // and fallback transitions cleanly from CSP (attempt 1) to Native (attempt 2).
    {
      uwf::clearLogLines();
      const auto calls = std::make_shared<std::vector<Invocation>>();
      const auto probes = std::make_shared<std::vector<Invocation>>();
      auto csp = std::make_shared<Endpoint>(
          "CSP", calls, [](const Request&, const Context&) { return Response::fail(ErrorKind::Unavailable, "csp rpc down"); },
          [probes](const Request& request) {
            probes->push_back({"CSP", request});
            return Capability{Support::Unknown, "csp"};
          });
      auto wmi = std::make_shared<Endpoint>(
          "WMI", calls, [&](const Request&, const Context&) { return Response::success(wmiVolumes); },
          [probes](const Request& request) {
            probes->push_back({"WMI", request});
            return Capability{Support::Unknown, "best-effort"};
          },
          Endpoint::Name{}, preferFallbackVolumes);
      auto native = std::make_shared<Endpoint>(
          "Native", calls, [&](const Request&, const Context&) { return Response::success(nativeVolumes); },
          [probes](const Request& request) {
            probes->push_back({"Native", request});
            return Capability{Support::Supported, "native"};
          });
      const FallbackUwf router({csp, wmi, native});
      const auto result = router.execute(GetVolumes{Session::Current});
      QVERIFY(result.succeeded());
      QCOMPARE(std::get<VolumeInventory>(result.value), nativeVolumes);
      QCOMPARE(backends(probes), (QStringList{"CSP", "Native"}));
      QCOMPARE(backends(calls), (QStringList{"CSP", "Native"}));
      const auto fallbacks = matchingRecords(routingRecords(), "event", QStringLiteral("fallback"));
      QCOMPARE(fallbacks.size(), std::size_t{1});
      QCOMPARE(fallbacks.front().field("attempt"), QStringLiteral("1"));
      QCOMPARE(fallbacks.front().field("from"), QStringLiteral("CSP"));
      QCOMPARE(fallbacks.front().field("to"), QStringLiteral("Native"));
    }

    // 3. [Fallback(WMI), Primary(CSP fails), Primary(Native absent)]: falls back in exact
    // scheduled order CSP -> Native -> WMI with truthful sequential attempt numbers.
    {
      uwf::clearLogLines();
      const auto calls = std::make_shared<std::vector<Invocation>>();
      const auto probes = std::make_shared<std::vector<Invocation>>();
      auto wmi = std::make_shared<Endpoint>(
          "WMI", calls, [&](const Request&, const Context&) { return Response::success(wmiVolumes); },
          [probes](const Request& request) {
            probes->push_back({"WMI", request});
            return Capability{Support::Unknown, "best-effort"};
          },
          Endpoint::Name{}, preferFallbackVolumes);
      auto csp = std::make_shared<Endpoint>(
          "CSP", calls, [](const Request&, const Context&) { return Response::fail(ErrorKind::Unavailable, "csp rpc down"); },
          [probes](const Request& request) {
            probes->push_back({"CSP", request});
            return Capability{Support::Unknown, "csp"};
          });
      auto native = std::make_shared<Endpoint>(
          "Native", calls, Endpoint::Execute{}, [probes](const Request& request) {
            probes->push_back({"Native", request});
            return Capability{Support::Unsupported, "native absent"};
          });
      const FallbackUwf router({wmi, csp, native});
      QCOMPARE(router.probe(GetVolumes{Session::Current}).support, Support::Unknown);
      // probeImpl stopped before WMI because Primary CSP already established Unknown.
      QCOMPARE(backends(probes), (QStringList{"CSP", "Native"}));
      probes->clear();
      uwf::clearLogLines();
      const auto result = router.execute(GetVolumes{Session::Current});
      QVERIFY(result.succeeded());
      QCOMPARE(std::get<VolumeInventory>(result.value), wmiVolumes);
      QCOMPARE(backends(probes), (QStringList{"CSP", "Native", "WMI"}));
      QCOMPARE(backends(calls), (QStringList{"CSP", "WMI"}));
      QCOMPARE(result.attempts.size(), std::size_t{3});
      QCOMPARE(result.attempts[0].backend, std::string("CSP"));
      QCOMPARE(result.attempts[1].backend, std::string("Native"));
      QCOMPARE(result.attempts[2].backend, std::string("WMI"));
      const auto fallbacks = matchingRecords(routingRecords(), "event", QStringLiteral("fallback"));
      QCOMPARE(fallbacks.size(), std::size_t{2});
      QCOMPARE(fallbacks[0].field("attempt"), QStringLiteral("1"));
      QCOMPARE(fallbacks[0].field("from"), QStringLiteral("CSP"));
      QCOMPARE(fallbacks[0].field("to"), QStringLiteral("Native"));
      QCOMPARE(fallbacks[1].field("attempt"), QStringLiteral("2"));
      QCOMPARE(fallbacks[1].field("from"), QStringLiteral("Native"));
      QCOMPARE(fallbacks[1].field("to"), QStringLiteral("WMI"));
      const auto completed = matchingRecords(matchingRecords(routingRecords(), "event", QStringLiteral("completed")), "phase", QStringLiteral("execute"));
      QCOMPARE(completed.size(), std::size_t{1});
      QCOMPARE(completed.front().field("backend"), QStringLiteral("WMI"));
      QCOMPARE(completed.front().field("executed_backend"), QStringLiteral("WMI"));
      QCOMPARE(completed.front().field("stop"), QStringLiteral("success"));
    }

    // 4. Multiple Fallback backends preserve declared FIFO order and log accurate transitions.
    {
      uwf::clearLogLines();
      const auto calls = std::make_shared<std::vector<Invocation>>();
      auto first = std::make_shared<Endpoint>(
          "FirstFallback", calls, [](const Request&, const Context&) { return Response::fail(ErrorKind::Unavailable, "first down"); },
          [](const Request&) { return Capability{Support::Unknown, "first"}; }, Endpoint::Name{}, preferFallbackVolumes);
      auto second = std::make_shared<Endpoint>(
          "SecondFallback", calls, [&](const Request&, const Context&) { return Response::success(cspVolumes); },
          [](const Request&) { return Capability{Support::Unknown, "second"}; }, Endpoint::Name{}, preferFallbackVolumes);
      const FallbackUwf router({first, second});
      const auto result = router.execute(GetVolumes{Session::Current});
      QVERIFY(result.succeeded());
      QCOMPARE(std::get<VolumeInventory>(result.value), cspVolumes);
      QCOMPARE(backends(calls), (QStringList{"FirstFallback", "SecondFallback"}));
      const auto fallbacks = matchingRecords(routingRecords(), "event", QStringLiteral("fallback"));
      QCOMPARE(fallbacks.size(), std::size_t{1});
      QCOMPARE(fallbacks.front().field("attempt"), QStringLiteral("1"));
      QCOMPARE(fallbacks.front().field("from"), QStringLiteral("FirstFallback"));
      QCOMPARE(fallbacks.front().field("to"), QStringLiteral("SecondFallback"));
    }

    // 5. Sole Fallback backend executes directly with zero fallback log events.
    {
      uwf::clearLogLines();
      const auto calls = std::make_shared<std::vector<Invocation>>();
      auto sole = std::make_shared<Endpoint>(
          "WMI", calls, [&](const Request&, const Context&) { return Response::success(wmiVolumes); },
          [](const Request&) { return Capability{Support::Unknown, "best-effort"}; }, Endpoint::Name{}, preferFallbackVolumes);
      const FallbackUwf router({sole});
      QCOMPARE(router.probe(GetVolumes{Session::Current}).support, Support::Unknown);
      const auto result = router.execute(GetVolumes{Session::Current});
      QVERIFY(result.succeeded());
      QCOMPARE(backends(calls), QStringList{"WMI"});
      QVERIFY(matchingRecords(routingRecords(), "event", QStringLiteral("fallback")).empty());
    }

    // 6. probeImpl retains accumulated Primary+Fallback reasons and logs stop=inconclusive
    // when the best probe outcome is Unknown.
    {
      uwf::clearLogLines();
      const auto calls = std::make_shared<std::vector<Invocation>>();
      auto wmi = std::make_shared<Endpoint>(
          "WMI", calls, Endpoint::Execute{}, [](const Request&) { return Capability{Support::Unknown, "best-effort-wmi"}; }, Endpoint::Name{},
          preferFallbackVolumes);
      auto native = std::make_shared<Endpoint>(
          "Native", calls, Endpoint::Execute{}, [](const Request&) { return Capability{Support::Unavailable, "native-dll-missing"}; });
      const FallbackUwf router({wmi, native});
      const auto cap = router.probe(GetVolumes{Session::Current});
      QCOMPARE(cap.support, Support::Unknown);
      QVERIFY(cap.reason.find("native-dll-missing") != std::string::npos);
      QVERIFY(cap.reason.find("best-effort-wmi") != std::string::npos);
#if defined(UWF_DEBUG_LOGGING)
      const auto completed = matchingRecords(matchingRecords(routingRecords(), "event", QStringLiteral("completed")), "phase", QStringLiteral("probe"));
      QCOMPARE(completed.size(), std::size_t{1});
      QCOMPARE(completed.front().field("stop"), QStringLiteral("inconclusive"));
#endif
    }

    // 7. ReadBatch (makeReadView) preserves router priority scheduling.
    {
      const auto calls = std::make_shared<std::vector<Invocation>>();
      const auto probes = std::make_shared<std::vector<Invocation>>();
      auto wmi = std::make_shared<Endpoint>(
          "WMI", calls, [&](const Request&, const Context&) { return Response::success(wmiVolumes); },
          [probes](const Request& request) {
            probes->push_back({"WMI", request});
            return Capability{Support::Unknown, "wmi"};
          },
          Endpoint::Name{}, preferFallbackVolumes);
      auto csp = std::make_shared<Endpoint>(
          "CSP", calls, [&](const Request&, const Context&) { return Response::success(cspVolumes); },
          [probes](const Request& request) {
            probes->push_back({"CSP", request});
            return Capability{Support::Unknown, "csp"};
          });
      const FallbackUwf router({wmi, csp});
      UwfTransport::ReadBatch batch(router);
      const auto result = batch.read(GetVolumes{Session::Current});
      QVERIFY(result.succeeded());
      QCOMPARE(std::get<VolumeInventory>(result.value), cspVolumes);
      QCOMPARE(backends(probes), QStringList{"CSP"});
      QCOMPARE(backends(calls), QStringList{"CSP"});
    }

    // 8. Authoritative write failure and cancellation stop before invoking Fallback.
    {
      const auto preferFallbackWrite = [](const Request& request) { return std::holds_alternative<SetBoolean>(request); };
      const auto calls = std::make_shared<std::vector<Invocation>>();
      auto fallbackBackend = std::make_shared<Endpoint>(
          "Fallback", calls, [](const Request&, const Context&) { return Response::success(std::monostate{}, Effect::Confirmed); },
          [](const Request&) { return Capability{Support::Supported, "fallback"}; }, Endpoint::Name{}, preferFallbackWrite);
      auto primaryBackend = std::make_shared<Endpoint>(
          "Primary", calls, [](const Request&, const Context&) { return Response::fail(ErrorKind::AccessDenied, "admin required", Effect::None); },
          [](const Request&) { return Capability{Support::Supported, "primary"}; });
      const FallbackUwf router({fallbackBackend, primaryBackend});
      const auto denied = router.execute(SetBoolean{BooleanProperty::FilterEnabled, true});
      QVERIFY(denied.failure.has_value());
      QCOMPARE(denied.failure->kind, ErrorKind::AccessDenied);
      QCOMPARE(backends(calls), QStringList{"Primary"});

      calls->clear();
      std::stop_source stop;
      auto cancelingPrimary = std::make_shared<Endpoint>(
          "Primary", calls,
          [&](const Request&, const Context&) {
            stop.request_stop();
            return Response::fail(ErrorKind::Unavailable, "transient", Effect::None);
          },
          [](const Request&) { return Capability{Support::Supported, "primary"}; });
      const FallbackUwf cancelRouter({fallbackBackend, cancelingPrimary});
      const auto canceled = cancelRouter.execute(SetBoolean{BooleanProperty::FilterEnabled, true}, {stop.get_token()});
      QVERIFY(canceled.failure.has_value());
      QCOMPARE(canceled.failure->kind, ErrorKind::Canceled);
      QCOMPARE(backends(calls), QStringList{"Primary"});
    }
  }

  void probeUnavailableTakesPriorityOverExecutionUnsupported() {
    const auto calls = std::make_shared<std::vector<Invocation>>();
    auto primary = std::make_shared<Endpoint>(
        "WMI", calls, Endpoint::Execute{}, [](const Request&) { return Capability{Support::Unavailable, "WMI transport temporarily unavailable"}; });
    auto secondary = std::make_shared<Endpoint>(
        "CSP", calls,
        [](const Request&, const Context&) {
          return Response::fail(ErrorKind::Unsupported, "CSP node does not support this operation", Effect::None);
        },
        [](const Request&) { return Capability{Support::Unknown, "resolved during execution"}; });
    const auto result = FallbackUwf({primary, secondary}).execute(GetNumber{NumberProperty::OverlayFlags});
    QVERIFY(result.failure.has_value());
    QCOMPARE(result.failure->kind, ErrorKind::Unavailable);
    QCOMPARE(result.effect, Effect::None);
    QCOMPARE(result.attempts.size(), std::size_t{2});
    QCOMPARE(result.attempts[0].capability.support, Support::Unavailable);
    QCOMPARE(result.attempts[1].failure->kind, ErrorKind::Unsupported);
  }

  void periodicUsageTelemetryLoggingSuppressesSteadyStateSuccessAndTracksElapsedTime() {
    uwf::clearLogLines();
    const auto calls = std::make_shared<std::vector<Invocation>>();
    bool failPrimary = false;
    bool fallbackToSecondary = false;
    auto primary = std::make_shared<Endpoint>(
        "WMI", calls,
        [&](const Request&, const Context&) {
          if (failPrimary) return Response::fail(ErrorKind::Unavailable, "wmi busy", Effect::None, {{"WMI", "GetOverlayUsage", 0x80041004, "provider busy"}});
          return Response::success(OverlayUsage{100, 900});
        },
        [&](const Request&) {
          if (fallbackToSecondary) return Capability{Support::Unavailable, "wmi unavailable"};
          return Capability{Support::Supported, "ready"};
        });
    auto secondary = std::make_shared<Endpoint>("CSP", calls, [&](const Request&, const Context&) {
      if (failPrimary) return Response::fail(ErrorKind::Unavailable, "csp busy");
      return Response::success(OverlayUsage{100, 900});
    });
    const FallbackUwf router({primary, secondary});

    // Probe must not create gaps in execute request numbering.
    (void)router.probe(GetBoolean{BooleanProperty::FilterEnabled, Session::Current});
    const auto firstExecute = router.execute(GetBoolean{BooleanProperty::FilterEnabled, Session::Current});
    QVERIFY(firstExecute.succeeded() || firstExecute.failure.has_value());
    (void)router.probe(GetOverlayUsage{});
    const auto steadyUsage = router.execute(GetOverlayUsage{});
    QVERIFY(steadyUsage.succeeded());

    fallbackToSecondary = true;
    const auto fallbackUsage = router.execute(GetOverlayUsage{});
    QVERIFY(fallbackUsage.succeeded());

    fallbackToSecondary = false;
    failPrimary = true;
    const auto failedUsage = router.execute(GetOverlayUsage{});
    QVERIFY(failedUsage.failure.has_value());

    const auto logs = routingRecords();
    const auto completedUsage = matchingRecords(matchingRecords(logs, "event", QStringLiteral("completed")), "operation", QStringLiteral("GetOverlayUsage"));
    const auto infoUsage = [&] {
      std::vector<RoutingRecord> out;
      std::ranges::copy_if(completedUsage, std::back_inserter(out), [](const auto& r) { return r.level == QChar(u'I') && r.field("phase") == QStringLiteral("execute"); });
      return out;
    }();
    // Only fallback success and failed usage emit INFO; steady-state direct success stays DEBUG.
    QCOMPARE(infoUsage.size(), std::size_t{2});
    QCOMPARE(infoUsage[0].field("result"), QStringLiteral("success"));
    QCOMPARE(infoUsage[0].field("backend"), QStringLiteral("CSP"));
    QCOMPARE(infoUsage[1].field("result"), QStringLiteral("failed"));
    for (const auto& record : infoUsage) {
      bool ok = false;
      const auto elapsed = record.field("elapsed_ms").toLongLong(&ok);
      QVERIFY(ok && elapsed >= 0);
    }

    // Execute request IDs are strictly consecutive despite interleaved probe calls.
    const auto completedExec = matchingRecords(matchingRecords(logs, "event", QStringLiteral("completed")), "phase", QStringLiteral("execute"));
    QVERIFY(completedExec.size() >= 3);
    const auto id1 = completedExec[0].field("request").toULongLong();
    const auto idLast = completedExec.back().field("request").toULongLong();
    // 4 execute calls total: id1, id1+1 (steady usage), id1+2 (fallback usage), id1+3 (failed usage).
    QCOMPARE(idLast, id1 + 3);
  }

  void uwfDiagnosticsAvoidsDuplicatingIdenticalOperationMessageWithCode() {
    const Failure failure{ErrorKind::Unavailable,
                          Effect::None,
                          "invoke single-dispatch WMI method GetOverlayFiles: RPC_E_SERVERFAULT",
                          {{"WMI", "invoke single-dispatch WMI method GetOverlayFiles", static_cast<std::int64_t>(0x80010105u), "RPC_E_SERVERFAULT"}}};
    const auto formatted = QString::fromStdString(uwf::app::uwfDiagnostics(Error(failure, {{"WMI", {Support::Unknown, "runtime"}, failure}})));
    QCOMPARE(formatted.count(QStringLiteral("RPC_E_SERVERFAULT")), 1);
    QVERIFY(formatted.contains(QStringLiteral("WMI: invoke single-dispatch WMI method GetOverlayFiles (code=0x80010105)")));
  }

  void unregisteredUnknownNotFoundNeverMasksPrimaryFailureOrMarksVolumeAbsent() {
    for (const auto primaryKind : {ErrorKind::Unavailable, ErrorKind::AccessDenied}) {
      const auto calls = std::make_shared<std::vector<Invocation>>();
      auto wmi = std::make_shared<Endpoint>("WMI", calls, [primaryKind](const Request&, const Context&) {
        return Response::fail(primaryKind, "WMI query failed");
      });
      auto csp = std::make_shared<Endpoint>(
          "CSP", calls, [](const Request&, const Context&) { return Response::fail(ErrorKind::NotFound, "CSP_E_NODE_NOT_FOUND"); },
          [](const Request&) { return Capability{Support::Unknown, "DM runtime present"}; });
      auto native = std::make_shared<Endpoint>(
          "Native", calls, Endpoint::Execute{}, [](const Request&) { return Capability{Support::Unsupported, "DLL absent"}; });
      const auto response = FallbackUwf({wmi, csp, native}).execute(GetVolume{volumeId, Session::Current});
      QVERIFY(response.failure.has_value());
      QCOMPARE(response.failure->kind, primaryKind);
      QVERIFY(!isAuthoritativeVolumeAbsence(response));
    }

    // Conversely, when WMI and Native are Unsupported and a working CSP-only host
    // returns NotFound, the absence verdict IS authoritative.
    const auto calls = std::make_shared<std::vector<Invocation>>();
    auto wmi = std::make_shared<Endpoint>(
        "WMI", calls, Endpoint::Execute{}, [](const Request&) { return Capability{Support::Unsupported, "WMI absent"}; });
    auto csp = std::make_shared<Endpoint>(
        "CSP", calls, [](const Request&, const Context&) { return Response::fail(ErrorKind::NotFound, "Volume missing in CSP"); },
        [](const Request&) { return Capability{Support::Unknown, "DM runtime present"}; });
    const auto response = FallbackUwf({wmi, csp}).execute(GetVolume{volumeId, Session::Current});
    QVERIFY(response.failure.has_value());
    QCOMPARE(response.failure->kind, ErrorKind::NotFound);
    QVERIFY(isAuthoritativeVolumeAbsence(response));
  }
};
}  // namespace

QTEST_APPLESS_MAIN(UwfFallbackTests)
#include "UwfFallbackTests.moc"
