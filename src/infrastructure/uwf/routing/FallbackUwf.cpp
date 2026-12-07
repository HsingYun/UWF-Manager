// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#include "infrastructure/uwf/routing/FallbackUwf.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <format>
#include <iterator>
#include <utility>

#include "foundation/logging/Log.h"

namespace uwf::compat {
namespace {
std::uint64_t nextRouterId() noexcept {
  static std::atomic<std::uint64_t> next{0};
  return next.fetch_add(1, std::memory_order_relaxed) + 1;
}
std::uint64_t nextProbeRequestId() noexcept {
  static std::atomic<std::uint64_t> next{0};
  return next.fetch_add(1, std::memory_order_relaxed) + 1;
}
std::uint64_t nextExecuteRequestId() noexcept {
  static std::atomic<std::uint64_t> next{0};
  return next.fetch_add(1, std::memory_order_relaxed) + 1;
}
bool isRoutinePeriodicRead(const Request& request) noexcept { return std::holds_alternative<GetOverlayUsage>(request); }

std::string_view supportName(const Support support) noexcept {
  switch (support) {
    case Support::Supported:
      return "Supported";
    case Support::Unsupported:
      return "Unsupported";
    case Support::Unavailable:
      return "Unavailable";
    case Support::Unknown:
      return "Unknown";
  }
  return "Invalid";
}
std::string_view effectName(const Effect effect) noexcept {
  switch (effect) {
    case Effect::None:
      return "None";
    case Effect::Confirmed:
      return "Confirmed";
    case Effect::Uncertain:
      return "Uncertain";
  }
  return "Invalid";
}
std::string_view failureName(const ErrorKind kind) noexcept {
  switch (kind) {
    case ErrorKind::Unsupported:
      return "Unsupported";
    case ErrorKind::Unavailable:
      return "Unavailable";
    case ErrorKind::AccessDenied:
      return "AccessDenied";
    case ErrorKind::NotFound:
      return "NotFound";
    case ErrorKind::InvalidArgument:
      return "InvalidArgument";
    case ErrorKind::Canceled:
      return "Canceled";
    case ErrorKind::ResourceExhausted:
      return "ResourceExhausted";
    case ErrorKind::Conflict:
      return "Conflict";
    case ErrorKind::Protocol:
      return "Protocol";
    case ErrorKind::Failed:
      return "Failed";
  }
  return "Invalid";
}

void logFailure(LogStream& log, const Failure& failure, const std::string_view messageField = "reason") {
  log << " kind=" << failureName(failure.kind) << " effect=" << effectName(failure.effect) << ' ' << messageField << '=';
  logQuoted(log, failure.message);
  for (const auto& diagnostic : failure.diagnostics) {
    log << " diagnostic_backend=";
    logQuoted(log, diagnostic.backend);
    log << " diagnostic_operation=";
    logQuoted(log, diagnostic.operation);
    log << " code=" << std::format("0x{:08X}", static_cast<std::uint32_t>(diagnostic.code)) << " detail=";
    logQuoted(log, diagnostic.detail);
  }
}

void logPolicy(const std::uint64_t router, const std::vector<std::string>& names) noexcept {
  try {
    std::string order;
    for (const auto& name : names) {
      if (!order.empty()) order += " -> ";
      order += name;
    }
    LogStream log('I', "uwf-routing");
    log << "event=policy router=" << router << " policy=ordered-fallback backends=" << names.size() << " order=";
    logQuoted(log, order);
  } catch (...) {
  }
}

// Logging failures are isolated from backend calls and routing decisions.
class RoutingLog final {
 public:
  RoutingLog(const std::uint64_t router, const std::vector<std::string>& names, const Request& request, const std::string_view phase) noexcept
      : m_router(router),
        m_names(names),
        m_request(request),
        m_phase(phase),
        m_id(phase == "probe" ? nextProbeRequestId() : nextExecuteRequestId()),
        m_startedAt(std::chrono::steady_clock::now()) {
    event("started", [](LogStream&) {});
  }
  template <typename Details>
  void event(const std::string_view name, Details&& details, const char level = 'D') const noexcept {
#if !defined(UWF_DEBUG_LOGGING)
    if (level == 'D') return;
#endif
    LogStream log(level, "uwf-routing");
    try {
      log << "event=" << name << " router=" << m_router << " request=" << m_id << " phase=" << m_phase << " operation=" << operationName(m_request)
          << " session=";
      std::visit(
          [&](const auto& request) {
            if constexpr (requires { request.session; })
              log << (request.session == Session::Current ? "Current" : "Next");
            else
              log << "implicit";
          },
          m_request);
      std::forward<Details>(details)(log);
    } catch (...) {
      log.discard();
    }
  }
  void attempt(const std::size_t attemptNumber, const std::size_t index, const std::string_view action, const std::string_view result,
               const Capability* capability = nullptr, const Failure* failure = nullptr, const Effect effect = Effect::None) const noexcept {
    event("attempt", [&](LogStream& log) {
      log << " attempt=" << attemptNumber << " backend=";
      logQuoted(log, m_names[index]);
      log << " action=" << action << " result=" << result;
      if (capability) {
        log << " capability=" << supportName(capability->support) << " capability_reason=";
        logQuoted(log, capability->reason);
      }
      if (failure)
        logFailure(log, *failure);
      else
        log << " effect=" << effectName(effect);
    });
  }
  void executing(const std::size_t attemptNumber, const std::size_t index, const Capability& capability) noexcept {
    m_executed = index;
    attempt(attemptNumber, index, "execute", "started", &capability);
  }
  void fallbackTo(const std::size_t attemptNumber, const std::size_t fromIndex, const std::size_t toIndex, const std::string_view reason,
                  const std::string_view cause, const Failure* failure = nullptr) noexcept {
    if (fromIndex >= m_names.size() || toIndex >= m_names.size()) return;
    m_fellBack = true;
    event(
        "fallback",
        [&](LogStream& log) {
          log << " attempt=" << attemptNumber << " from=";
          logQuoted(log, m_names[fromIndex]);
          log << " to=";
          logQuoted(log, m_names[toIndex]);
          log << " reason=";
          logQuoted(log, reason);
          if (failure)
            logFailure(log, *failure, "cause");
          else {
            log << " cause=";
            logQuoted(log, cause);
          }
        },
        m_phase == "probe" ? 'D' : 'I');
  }
  void completed(const Capability& capability, const std::optional<std::size_t> selected = {}, const std::string_view stop = {}) const noexcept {
    const auto elapsedMs = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - m_startedAt).count();
    event("completed", [&](LogStream& log) {
      log << " result=" << supportName(capability.support) << " backend=";
      if (selected)
        logQuoted(log, m_names[*selected]);
      else
        logQuoted(log, "none");
      log << " stop=" << (!stop.empty() ? stop : selected ? "supported" : "exhausted") << " reason=";
      logQuoted(log, capability.reason);
      log << " elapsed_ms=" << elapsedMs;
    });
  }
  void completed(const Response& response, const std::string_view stop, const std::optional<std::size_t> selected = {}) const noexcept {
    const auto elapsedMs = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - m_startedAt).count();
    // Steady-state periodic telemetry reads stay at debug level unless they fail
    // or fall back, keeping the in-memory ring buffer focused on state changes and faults.
    const char level = isRoutinePeriodicRead(m_request) && response.succeeded() && !m_fellBack ? 'D' : 'I';
    event(
        "completed",
        [&](LogStream& log) {
          log << " result=" << (response.succeeded() ? "success" : "failed") << " backend=";
          if (selected)
            logQuoted(log, m_names[*selected]);
          else
            logQuoted(log, "none");
          log << " executed_backend=";
          if (m_executed)
            logQuoted(log, m_names[*m_executed]);
          else
            logQuoted(log, "none");
          log << " stop=" << stop;
          if (response.failure)
            logFailure(log, *response.failure);
          else
            log << " effect=" << effectName(response.effect);
          log << " elapsed_ms=" << elapsedMs;
        },
        level);
  }

 private:
  std::uint64_t m_router;
  const std::vector<std::string>& m_names;
  const Request& m_request;
  std::string_view m_phase;
  std::uint64_t m_id;
  std::chrono::steady_clock::time_point m_startedAt;
  std::optional<std::size_t> m_executed;
  bool m_fellBack = false;
};

Response exceptionFailure(const Effect unknownEffect, const ReadCompletion unknownCompletion = ReadCompletion::NotDispatched) {
  try {
    throw;
  } catch (const Error& error) {
    return {{}, error.failure(), error.failure().effect, error.attempts(), {}};
  } catch (const std::exception& error) {
    return Response::fail(ErrorKind::Failed, error.what(), unknownEffect, {}, unknownCompletion);
  } catch (...) {
    return Response::fail(ErrorKind::Failed, "Unknown UWF backend exception", unknownEffect, {}, unknownCompletion);
  }
}
Response stopped() { return Response::fail(ErrorKind::Canceled, "UWF operation canceled before dispatch"); }
Response finish(Response response, std::vector<Attempt> attempts) {
  response.attempts.insert(response.attempts.begin(), std::make_move_iterator(attempts.begin()), std::make_move_iterator(attempts.end()));
  if (response.failure) {
    auto ownDiagnostics = std::move(response.failure->diagnostics);
    response.failure->diagnostics.clear();
    const auto equal = [](const Diagnostic& left, const Diagnostic& right) {
      return left.backend == right.backend && left.operation == right.operation && left.code == right.code && left.detail == right.detail;
    };
    const auto append = [&](const Diagnostic& diagnostic) {
      if (std::ranges::none_of(response.failure->diagnostics, [&](const auto& existing) { return equal(existing, diagnostic); }))
        response.failure->diagnostics.push_back(diagnostic);
    };
    for (const auto& attempt : response.attempts) {
      if (attempt.failure) {
        for (const auto& diagnostic : attempt.failure->diagnostics)
          if (std::ranges::none_of(ownDiagnostics, [&](const auto& own) { return equal(own, diagnostic); })) append(diagnostic);
        if (attempt.failure->diagnostics.empty()) append({attempt.backend, {}, 0, attempt.failure->message});
      } else if (attempt.capability.support != Support::Supported && !attempt.capability.reason.empty()) {
        append({attempt.backend, {}, 0, attempt.capability.reason});
      }
    }
    // Callers read the reported failure's native error code from the end.
    for (const auto& diagnostic : ownDiagnostics) append(diagnostic);
  }
  return response;
}
std::optional<std::size_t> nextScheduled(const std::vector<std::shared_ptr<const UwfTransport>>& backends, const Request& request, const bool fallbackPass,
                                         const std::size_t after, const bool includeFallback = true) noexcept {
  for (std::size_t i = after + 1; i < backends.size(); ++i)
    if (backends[i]->prefersFallback(request) == fallbackPass) return i;
  if (!fallbackPass && includeFallback)
    for (std::size_t i = 0; i < backends.size(); ++i)
      if (backends[i]->prefersFallback(request)) return i;
  return std::nullopt;
}
}  // namespace

FallbackUwf::FallbackUwf(std::vector<std::shared_ptr<Backend>> backends) : UwfTransport(CollectionSource::Forwarded), m_logId(nextRouterId()) {
  if (backends.empty() || std::ranges::any_of(backends, [](const auto& backend) { return !backend; }))
    throw std::invalid_argument("UWF fallback requires a non-empty list of backend instances");
  m_backends.reserve(backends.size());
  m_backendNames.reserve(backends.size());
  for (std::size_t index = 0; index < backends.size(); ++index) {
    std::string name;
    try {
      name = backends[index]->name();
    } catch (...) {
      // The route position also identifies a backend that cannot supply its name.
    }
    if (name.empty()) name = "backend#" + std::to_string(index + 1);
    m_backends.push_back(std::move(backends[index]));
    m_backendNames.push_back(std::move(name));
  }
  logPolicy(m_logId, m_backendNames);
}
std::unique_ptr<UwfTransport> FallbackUwf::makeReadView() const {
  std::unique_ptr<FallbackUwf> route(new FallbackUwf(*this));
  for (auto& backend : route->m_backends) backend = readView(backend);
  return route;
}
void FallbackUwf::onTransportRejected(const Request& request, const Response& response) const {
  const RoutingLog log(m_logId, m_backendNames, request, "execute");
  const auto stop = response.failure && response.failure->kind == ErrorKind::Canceled ? "canceled" : "invalid-request";
  log.completed(response, stop);
}
Capability FallbackUwf::probeImpl(const Request& request) const {
  RoutingLog log(m_logId, m_backendNames, request, "probe");
  Support aggregate = Support::Unsupported;
  std::string reasons;
  std::size_t attemptNumber = 0;
  for (const bool fallbackPass : {false, true}) {
    // Once any primary backend is inconclusive (Unknown), avoid probing fallback
    // backends unnecessarily; dispatch will still fall through to them if needed.
    if (fallbackPass && aggregate == Support::Unknown) break;
    for (std::size_t index = 0; index < m_backends.size(); ++index) {
      if (m_backends[index]->prefersFallback(request) != fallbackPass) continue;
      ++attemptNumber;
      const auto nextTarget = [&](const Support currentAggregate) noexcept {
        return nextScheduled(m_backends, request, fallbackPass, index, currentAggregate != Support::Unknown);
      };
      const auto& backend = m_backends[index];
      const auto& name = m_backendNames[index];
      log.attempt(attemptNumber, index, "probe", "started");
      try {
        auto capability = backend->probe(request);
        log.attempt(attemptNumber, index, "probe", supportName(capability.support), &capability);
        if (capability.support == Support::Supported) {
          log.completed(capability, index);
          return capability;
        }
        if (capability.support == Support::Unknown)
          aggregate = Support::Unknown;
        else if (capability.support == Support::Unavailable && aggregate != Support::Unknown)
          aggregate = Support::Unavailable;
        if (!capability.reason.empty()) reasons += name + ": " + capability.reason + "\n";
        if (const auto next = nextTarget(aggregate))
          log.fallbackTo(attemptNumber, index, *next, capability.support == Support::Unknown ? "probe-inconclusive" : "capability-rejected", capability.reason);
      } catch (const Error& error) {
        if (error.failure().effect != Effect::None) {
          const auto failure = readOnlyEffectViolation(error.failure(), Effect::None, "A UWF capability observation reported a mutation");
          log.attempt(attemptNumber, index, "probe", "failed", nullptr, &failure, failure.effect);
          log.completed(Capability{Support::Unavailable, failure.message}, index, "observation-effect");
          throw Error(failure, error.attempts());
        }
        log.attempt(attemptNumber, index, "probe", "failed", nullptr, &error.failure());
        if (aggregate != Support::Unknown) aggregate = Support::Unavailable;
        reasons += name + ": " + error.what() + "\n";
        if (const auto next = nextTarget(aggregate)) log.fallbackTo(attemptNumber, index, *next, "probe-exception", error.what(), &error.failure());
      } catch (const std::exception& error) {
        log.event("attempt", [&](LogStream& line) {
          line << " attempt=" << attemptNumber << " backend=";
          logQuoted(line, name);
          line << " action=probe result=failed kind=Failed effect=None reason=";
          logQuoted(line, error.what());
        });
        if (aggregate != Support::Unknown) aggregate = Support::Unavailable;
        reasons += name + ": " + error.what() + "\n";
        if (const auto next = nextTarget(aggregate)) log.fallbackTo(attemptNumber, index, *next, "probe-exception", error.what());
      } catch (...) {
        log.event("attempt", [&](LogStream& line) {
          line << " attempt=" << attemptNumber << " backend=";
          logQuoted(line, name);
          line << " action=probe result=failed kind=Failed effect=None reason=\"Unknown capability probe exception\"";
        });
        if (aggregate != Support::Unknown) aggregate = Support::Unavailable;
        reasons += name + ": capability probe failed\n";
        if (const auto next = nextTarget(aggregate)) log.fallbackTo(attemptNumber, index, *next, "probe-exception", "Unknown capability probe exception");
      }
    }
  }
  Capability result{aggregate, std::move(reasons)};
  log.completed(result, std::nullopt, aggregate == Support::Unknown ? "inconclusive" : "exhausted");
  return result;
}
Response FallbackUwf::dispatch(const Request& request, const Context& context) const {
  RoutingLog log(m_logId, m_backendNames, request, "execute");
  std::vector<Attempt> attempts;
  const auto finishRequest = [&](Response response, const std::string_view stop, const std::optional<std::size_t> selected = {}) {
    auto result = finish(std::move(response), std::move(attempts));
    log.completed(result, stop, selected);
    return result;
  };

  enum class FailureSource {
    ProbeUnsupported,
    BackendUnsupported,
    ProbeUnavailable,
    UnknownUnavailable,
    UnknownNotFound,
    SupportedUnavailable,
    OperationNotFound,
    Operation
  };
  auto selectedSource = FailureSource::ProbeUnsupported;
  auto selectedFailure = Response::fail(ErrorKind::Unsupported, "No UWF backend provides " + operationName(request));
  const auto retainFailure = [&](Response failure, const FailureSource source) {
    if (source >= selectedSource) {
      selectedFailure = std::move(failure);
      selectedSource = source;
    }
  };

  std::size_t attemptNumber = 0;
  for (const bool fallbackPass : {false, true}) {
    for (std::size_t index = 0; index < m_backends.size(); ++index) {
      if (m_backends[index]->prefersFallback(request) != fallbackPass) continue;
      ++attemptNumber;
      const auto nextTarget = nextScheduled(m_backends, request, fallbackPass, index);
      const auto& backend = m_backends[index];
      const auto& name = m_backendNames[index];
      if (context.stop.stop_requested()) return finishRequest(stopped(), "canceled");
      log.attempt(attemptNumber, index, "probe", "started");
      Capability capability;
      try {
        capability = backend->probe(request);
      } catch (...) {
        auto failure = exceptionFailure(Effect::None);
        if (failure.effect != Effect::None) {
          failure.failure = readOnlyEffectViolation(*failure.failure, failure.effect, "A UWF capability observation reported a mutation");
          failure.effect = failure.failure->effect;
        }
        log.attempt(attemptNumber, index, "probe", "failed", nullptr, &*failure.failure, failure.effect);
        attempts.push_back({name, {Support::Unavailable, "Capability probe failed"}, failure.failure});
        attempts.insert(attempts.end(), std::make_move_iterator(failure.attempts.begin()), std::make_move_iterator(failure.attempts.end()));
        failure.attempts.clear();
        if (failure.effect != Effect::None) return finishRequest(std::move(failure), "probe-effect", index);
        if (nextTarget) log.fallbackTo(attemptNumber, index, *nextTarget, "probe-exception", failure.failure->message, &*failure.failure);
        retainFailure(std::move(failure), FailureSource::ProbeUnavailable);
        continue;
      }
      log.attempt(attemptNumber, index, "probe", supportName(capability.support), &capability);
      if (capability.support == Support::Unsupported || capability.support == Support::Unavailable) {
        attempts.push_back({name, capability, {}});
        if (capability.support == Support::Unavailable)
          retainFailure(Response::fail(ErrorKind::Unavailable, capability.reason), FailureSource::ProbeUnavailable);
        if (nextTarget) log.fallbackTo(attemptNumber, index, *nextTarget, "capability-rejected", capability.reason);
        continue;
      }
      log.executing(attemptNumber, index, capability);
      Response response;
      try {
        response = backend->execute(request, context);
      } catch (...) {
        auto failure = exceptionFailure(isWrite(request) ? Effect::Uncertain : Effect::None,
                                        std::holds_alternative<GetOverlayFiles>(request) ? ReadCompletion::Unknown : ReadCompletion::NotDispatched);
        response = normalizeResponse(request, std::move(failure));
      }
      log.attempt(attemptNumber, index, "execute", response.succeeded() ? "success" : "failed", &capability, response.failure ? &*response.failure : nullptr,
                  response.effect);
      attempts.push_back({name, capability, response.failure});
      attempts.insert(attempts.end(), std::make_move_iterator(response.attempts.begin()), std::make_move_iterator(response.attempts.end()));
      response.attempts.clear();
      if (response.succeeded()) return finishRequest(std::move(response), "success", index);
      const auto effect = response.effect == Effect::None ? response.failure->effect : response.effect;
      if (effect != Effect::None) {
        response.effect = response.failure->effect = effect;
        if (!isWrite(request)) return finishRequest(std::move(response), "observation-effect", index);
        return finishRequest(std::move(response), "write-effect", index);
      }
      if (response.failure->kind == ErrorKind::Canceled) return finishRequest(std::move(response), "canceled", index);
      if (!isWrite(request) && response.failure->readCompletion != ReadCompletion::NotDispatched)
        return finishRequest(std::move(response), "read-dispatched", index);
      const auto kind = response.failure->kind;
      if (isWrite(request) && kind != ErrorKind::Unavailable && kind != ErrorKind::Unsupported)
        return finishRequest(std::move(response), "authoritative-write-failure", index);
      if (nextTarget) log.fallbackTo(attemptNumber, index, *nextTarget, "execution-failed", response.failure->message, &*response.failure);
      const auto source =
          kind == ErrorKind::Unsupported   ? FailureSource::BackendUnsupported
          : kind == ErrorKind::Unavailable ? (capability.support == Support::Unknown ? FailureSource::UnknownUnavailable : FailureSource::SupportedUnavailable)
          : kind == ErrorKind::NotFound    ? (capability.support == Support::Unknown ? FailureSource::UnknownNotFound : FailureSource::OperationNotFound)
                                           : FailureSource::Operation;
      retainFailure(std::move(response), source);
    }
  }
  return finishRequest(std::move(selectedFailure), "exhausted");
}
}  // namespace uwf::compat
