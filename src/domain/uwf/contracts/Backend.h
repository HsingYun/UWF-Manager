// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#pragma once

#include <functional>
#include <memory>
#include <optional>
#include <stdexcept>
#include <stop_token>
#include <type_traits>
#include <utility>

#include "domain/uwf/contracts/Requests.h"
#include "domain/uwf/contracts/UwfStateFacts.h"

namespace uwf::compat {
enum class RefreshScope { Full, CommitRuntime };

struct Context {
  std::stop_token stop;
  const UwfStateFacts* facts = nullptr;
  RefreshScope refreshScope = RefreshScope::Full;
};
struct Response {
  Value value;
  std::optional<Failure> failure;
  Effect effect = Effect::None;
  std::vector<Attempt> attempts;
  std::vector<std::string> warnings = {};
  [[nodiscard]] bool succeeded() const { return !failure; }
  template <class T = std::monostate>
  static Response success(T value = {}, Effect effect = Effect::None) {
    return {Value{std::move(value)}, {}, effect, {}, {}};
  }
  static Response fail(Failure failure) {
    const auto effect = failure.effect;
    return {{}, std::move(failure), effect, {}, {}};
  }
  static Response fail(ErrorKind kind, std::string message, Effect effect = Effect::None, std::vector<Diagnostic> diagnostics = {},
                       ReadCompletion readCompletion = ReadCompletion::NotDispatched) {
    return fail(Failure{kind, effect, std::move(message), std::move(diagnostics), readCompletion});
  }
};
[[nodiscard]] inline Response normalizeResponse(const Request& request, Response response, CollectionSource collections = CollectionSource::Produced) {
  if (!isWrite(request) && (response.effect != Effect::None || (response.failure && response.failure->effect != Effect::None))) {
    response.failure = readOnlyEffectViolation(response.failure.value_or(Failure{}), response.effect, "A UWF observation reported a mutation effect");
    response.effect = response.failure->effect;
  }
  if (response.succeeded()) {
    if (auto failure = normalizeValue(request, response.value, collections)) {
      failure->effect = isWrite(request) ? Effect::Uncertain : Effect::None;
      if (std::holds_alternative<GetOverlayFiles>(request)) failure->readCompletion = ReadCompletion::ProviderCompleted;
      response.failure = std::move(failure);
    }
  }
  if (response.succeeded() && response.effect == Effect::Uncertain) {
    response.failure = Failure{ErrorKind::Failed, Effect::Uncertain, "The UWF operation outcome could not be confirmed", {}};
  }
  if (response.failure) {
    const auto effect = combineEffects(response.effect, response.failure->effect);
    response.effect = response.failure->effect = effect;
  }
  return response;
}
// True when a failed observation proves no available provider exposes the
// requested capability (distinct from transient transport or permission errors).
[[nodiscard]] inline bool isCapabilityAbsentOnHost(const Response& response) noexcept {
  return response.failure && response.failure->effect == Effect::None && response.failure->kind == ErrorKind::Unsupported;
}
// True when an initial UWF root observation (such as Current.FilterEnabled)
// proves the UWF feature/component is absent on this host: either every backend
// is permanently Unsupported, or WMI/Native are Unsupported while CSP returns
// CSP_E_NODE_NOT_FOUND (ErrorKind::NotFound) for an unregistered UWF node.
[[nodiscard]] inline bool isUwfComponentAbsentOnHost(const Response& response) noexcept {
  if (isCapabilityAbsentOnHost(response)) return true;
  if (!response.failure || response.failure->effect != Effect::None || response.failure->kind != ErrorKind::NotFound || response.attempts.empty()) return false;
  bool anyUnsupported = false;
  for (const auto& attempt : response.attempts) {
    const bool unsupported = (!attempt.failure && attempt.capability.support == Support::Unsupported) ||
                             (attempt.failure && attempt.failure->kind == ErrorKind::Unsupported && attempt.failure->effect == Effect::None);
    if (unsupported) {
      anyUnsupported = true;
      continue;
    }
    const bool unknownNotFound = attempt.capability.support == Support::Unknown && attempt.failure && attempt.failure->kind == ErrorKind::NotFound &&
                                 attempt.failure->effect == Effect::None;
    if (!unknownNotFound) return false;
  }
  return anyUnsupported;
}
// True when a failed exact-volume lookup (GetVolume) authoritatively proves
// the volume is not registered: Effect::None NotFound from a direct backend,
// confirmed by a Supported backend, or with every peer Unsupported/NotFound
// (so an unregistered Unknown-probe backend never masks an earlier backend failure).
[[nodiscard]] inline bool isAuthoritativeVolumeAbsence(const Response& response) noexcept {
  if (!response.failure || response.failure->effect != Effect::None || response.failure->kind != ErrorKind::NotFound) return false;
  if (response.attempts.empty()) return true;
  bool anyNotFound = false;
  bool allUnsupportedOrNotFound = true;
  for (const auto& attempt : response.attempts) {
    const bool notFound = attempt.failure && attempt.failure->kind == ErrorKind::NotFound && attempt.failure->effect == Effect::None;
    if (notFound) {
      if (attempt.capability.support == Support::Supported) return true;
      anyNotFound = true;
      continue;
    }
    const bool unsupported = (!attempt.failure && attempt.capability.support == Support::Unsupported) ||
                             (attempt.failure && attempt.failure->kind == ErrorKind::Unsupported && attempt.failure->effect == Effect::None);
    if (!unsupported) allUnsupportedOrNotFound = false;
  }
  return anyNotFound && allUnsupportedOrNotFound;
}
class Error final : public std::runtime_error {
 public:
  explicit Error(Failure failure, std::vector<Attempt> attempts = {})
      : std::runtime_error(failure.message), m_failure(std::move(failure)), m_attempts(std::move(attempts)) {}
  [[nodiscard]] const Failure& failure() const { return m_failure; }
  [[nodiscard]] const std::vector<Attempt>& attempts() const { return m_attempts; }

 private:
  Failure m_failure;
  std::vector<Attempt> m_attempts;
};

using UwfStateSnapshot = std::shared_ptr<const UwfStateFacts>;

// A transport can discover and dispatch requests. Only the public UWF port
// owns state publication and serializes application work against writes.
class UwfTransport {
 public:
  class ReadBatch;
  virtual ~UwfTransport() = default;
  UwfTransport& operator=(const UwfTransport&) = delete;
  UwfTransport(UwfTransport&&) = delete;
  UwfTransport& operator=(UwfTransport&&) = delete;
  // Returns true when this transport offers a best-effort/partial fallback for
  // the request and routers should try non-fallback peers first.
  [[nodiscard]] virtual bool prefersFallback(const Request&) const noexcept { return false; }
  [[nodiscard]] Capability probe(const Request& request) const {
    if (const auto failure = requestInputFailure(request)) return {Support::Unsupported, failure->message};
    return probeImpl(request);
  }
  [[nodiscard]] Response execute(const Request& request, const Context& context = {}) const {
    if (context.stop.stop_requested()) {
      auto response = Response::fail(ErrorKind::Canceled, "UWF operation canceled before dispatch");
      onTransportRejected(request, response);
      return response;
    }
    if (const auto failure = requestInputFailure(request)) {
      auto response = Response::fail(failure->kind, failure->message, failure->effect, failure->diagnostics);
      onTransportRejected(request, response);
      return response;
    }
    return normalizeResponse(request, dispatch(request, context), m_collections);
  }

 protected:
  // Forwarding transports pass collections through from another execute() call.
  // Their own scalar results and receipt effects are still checked here.
  explicit UwfTransport(CollectionSource collections = CollectionSource::Produced) : m_collections(collections) {}
  // Polymorphic copy is restricted to explicit derived makeReadView() cloning.
  UwfTransport(const UwfTransport&) = default;
  // A router selects each child's scoped view once, retaining the original
  // transport when its observations need no batch-local state.
  [[nodiscard]] static std::shared_ptr<const UwfTransport> readView(const std::shared_ptr<const UwfTransport>& transport) {
    if (auto view = transport->makeReadView()) return view;
    return transport;
  }
  virtual void onTransportRejected(const Request&, const Response&) const {}

 private:
  [[nodiscard]] virtual Capability probeImpl(const Request& request) const = 0;
  [[nodiscard]] virtual Response dispatch(const Request& request, const Context& context) const = 0;
  [[nodiscard]] virtual std::unique_ptr<UwfTransport> makeReadView() const { return {}; }
  CollectionSource m_collections;
};

// Sequential primitive reads in one refresh. The source outlives the batch.
class UwfTransport::ReadBatch {
 public:
  explicit ReadBatch(const UwfTransport& source) : m_view(source.makeReadView()), m_transport(m_view ? *m_view : source) {}
  [[nodiscard]] Response read(const Request& request, const Context& context = {}) const {
    if (isWrite(request)) return Response::fail(ErrorKind::InvalidArgument, "A read batch accepts only observations");
    return m_transport.execute(request, context);
  }

 private:
  std::unique_ptr<UwfTransport> m_view;
  const UwfTransport& m_transport;
};

class Uwf : public UwfTransport {
 protected:
  using UwfTransport::UwfTransport;

 public:
  [[nodiscard]] virtual UwfStateSnapshot stateSnapshot() const = 0;
  [[nodiscard]] UwfStateFacts state() const { return *stateSnapshot(); }
  virtual void updateState(UwfStateFacts state) const = 0;
  virtual void synchronize(const std::function<void()>& work) const = 0;
  [[nodiscard]] virtual Response refreshState(const Context& context = {}) const = 0;
};
template <class Work>
auto synchronizedUwf(const Uwf& system, Work work) -> std::invoke_result_t<Work> {
  using WorkResult = std::invoke_result_t<Work>;
  if constexpr (std::is_void_v<WorkResult>) {
    system.synchronize(work);
  } else {
    std::optional<WorkResult> result;
    system.synchronize([&] { result.emplace(work()); });
    return std::move(*result);
  }
}
class Backend : public UwfTransport {
 public:
  // Stable logical identity shared by routing and backend-origin diagnostics;
  // module filenames and implementation paths are not backend identities.
  [[nodiscard]] virtual std::string name() const = 0;
};
template <class R>
[[nodiscard]] typename R::Result call(const UwfTransport& system, const R& request, const Context& context = {}) {
  const Request operation{request};
  auto response = system.execute(operation, context);
  if (response.failure) throw Error(std::move(*response.failure), std::move(response.attempts));
  return std::move(std::get<typename R::Result>(response.value));
}
}  // namespace uwf::compat
