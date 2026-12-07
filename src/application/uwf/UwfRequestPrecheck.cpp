// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#include "application/uwf/UwfRequestPrecheck.h"

#include <optional>
#include <stdexcept>
#include <utility>

#include "application/uwf/UwfOperations.h"
#include "application/uwf/UwfStateRefresh.h"
#include "application/uwf/UwfStateUpdates.h"

namespace uwf::app {
using namespace compat;
namespace {
// These queries consume a configuration snapshot or return a live observation.
// Their results do not become configuration facts.
bool isIndependentRead(const Request& request) {
  if (const auto* boolean = std::get_if<GetBoolean>(&request)) return boolean->property == BooleanProperty::RegistryChangesAlwaysPersisted;
  return std::holds_alternative<GetOverlayUsage>(request) || std::holds_alternative<GetOverlayFiles>(request) ||
         std::holds_alternative<FindFileExclusion>(request) || std::holds_alternative<FindRegistryExclusion>(request) ||
         std::holds_alternative<GetAllProtected>(request) || std::holds_alternative<GetAllUnprotected>(request);
}

class RecordingUwf final : public UwfTransport {
 public:
  RecordingUwf(const UwfTransport& downstream, UwfStateFacts& state) : UwfTransport(CollectionSource::Forwarded), m_downstream(downstream), m_state(state) {}
  Capability probeImpl(const Request& request) const override { return m_downstream.probe(request); }
  Response dispatch(const Request& request, const Context& context) const override {
    auto response = m_downstream.execute(request, context);
    if (!response.succeeded()) {
      if (const auto* add = std::get_if<AddVolume>(&request); add && response.failure && response.failure->kind == ErrorKind::Conflict)
        m_conflictedAddVolume = add->volume;
      return response;
    }
    const auto update = recordUwfState(m_state, request, response, context.facts);
    if (isWrite(request) && update == UwfStateUpdate::RefreshRequired) m_refreshRequired = true;
    return response;
  }
  bool refreshRequired() const { return m_refreshRequired; }
  const std::optional<std::string>& conflictedAddVolume() const { return m_conflictedAddVolume; }

 private:
  const UwfTransport& m_downstream;
  UwfStateFacts& m_state;
  mutable bool m_refreshRequired = false;
  mutable std::optional<std::string> m_conflictedAddVolume;
};
}  // namespace

class PrecheckedUwf::ReadView final : public UwfTransport {
 public:
  ReadView(const PrecheckedUwf& owner, std::shared_ptr<const UwfTransport> downstream)
      : UwfTransport(CollectionSource::Forwarded), m_owner(owner), m_downstream(std::move(downstream)) {}
  Capability probeImpl(const Request& request) const override { return m_owner.probeWith(*m_downstream, request); }
  Response dispatch(const Request& request, const Context& context) const override {
    if (isWrite(request)) return Response::fail(ErrorKind::InvalidArgument, "A read view accepts only observations");
    return m_owner.dispatchWith(*m_downstream, request, context);
  }

 private:
  const PrecheckedUwf& m_owner;
  std::shared_ptr<const UwfTransport> m_downstream;
};

class PrecheckedUwf::Session final {
 public:
  explicit Session(const PrecheckedUwf& owner) : owner(owner), previous(s_session), lock(owner.m_mutex), root(owner.activeSession()) {
    if (!root) {
      root = this;
      before = owner.m_published.load();
      s_session = this;
    }
  }
  ~Session() {
    if (root != this) return;
    s_session = previous;
    if (working) owner.m_published.store(std::move(working));
  }
  Session(const Session&) = delete;
  Session& operator=(const Session&) = delete;

  UwfStateFacts& edit() const {
    // Copy only when this transaction begins to modify configuration facts.
    // A synchronized data commit can use the immutable publication throughout.
    if (!root->working) root->working = std::make_shared<UwfStateFacts>(*root->before);
    return *root->working;
  }
  const UwfStateFacts& current() const { return root->working ? *root->working : *root->before; }
  UwfStateSnapshot snapshot() const { return root->working ? std::make_shared<const UwfStateFacts>(*root->working) : root->before; }

  const PrecheckedUwf& owner;
  Session* previous;

 private:
  std::unique_lock<std::recursive_mutex> lock;
  Session* root;
  UwfStateSnapshot before;
  std::shared_ptr<UwfStateFacts> working;
};

thread_local PrecheckedUwf::Session* PrecheckedUwf::s_session = nullptr;

PrecheckedUwf::Session* PrecheckedUwf::activeSession() const noexcept {
  for (auto* current = s_session; current; current = current->previous)
    if (&current->owner == this) return current;
  return nullptr;
}

PrecheckedUwf::PrecheckedUwf(std::shared_ptr<UwfTransport> downstream, UwfFailurePrecheck precheck, UwfStateRefresh refresh)
    : Uwf(CollectionSource::Forwarded), m_downstream(std::move(downstream)), m_precheck(precheck), m_refresh(std::move(refresh)) {
  if (!m_downstream) throw std::invalid_argument("UWF operations require a backend router");
  m_published.store(std::make_shared<const UwfStateFacts>());
}
UwfStateSnapshot PrecheckedUwf::stateSnapshot() const {
  // A transaction's working state is private and can still be edited. A handle
  // obtained inside it must not change underneath its reader after later writes.
  if (const auto* active = activeSession()) return active->snapshot();
  return m_published.load();
}
void PrecheckedUwf::updateState(UwfStateFacts state) const {
  const Session session(*this);
  state.refreshFailure = session.current().refreshFailure;
  session.edit() = std::move(state);
}
void PrecheckedUwf::synchronize(const std::function<void()>& work) const {
  const Session session(*this);
  work();
}
Response PrecheckedUwf::refreshState(const Context& context) const {
  if (context.stop.stop_requested()) return Response::fail(ErrorKind::Canceled, "UWF state refresh canceled");
  const Session session(*this);
  UwfStateFacts candidate = session.current();
  candidate.componentAvailable.reset();
  Response result;
  try {
    result = m_refresh ? m_refresh(*m_downstream, candidate, context) : readUwfState(*m_downstream, candidate, context);
  } catch (const Error& error) {
    result = Response::fail(error.failure());
    result.attempts = error.attempts();
  } catch (const std::exception& error) {
    result = Response::fail(ErrorKind::Failed, error.what());
  } catch (...) {
    result = Response::fail(ErrorKind::Failed, "The global UWF refresh raised an unknown exception");
  }
  const bool canceled = context.stop.stop_requested() || (result.failure && result.failure->kind == ErrorKind::Canceled);
  if (canceled && result.effect == Effect::None) {
    if (!result.failure) result.failure = Failure{ErrorKind::Canceled, Effect::None, "UWF state refresh canceled", {}};
    return result;
  }
  if (result.failure) {
    // Discard the incomplete candidate copy so readers never observe a torn
    // snapshot mixing newly read fields with stale baseline fields. Preserve
    // the root observation's componentAvailable conclusion: a subsequent
    // Unsupported failure on GetVolumes must never overwrite known(true).
    auto& edited = session.edit();
    edited.refreshFailure = result.failure;
    if (candidate.componentAvailable)
      edited.componentAvailable = candidate.componentAvailable;
    else if (isUwfComponentAbsentOnHost(result))
      edited.componentAvailable = false;
    else
      edited.componentAvailable.reset();
  } else {
    candidate.refreshFailure.reset();
    candidate.componentAvailable = true;
    session.edit() = std::move(candidate);
  }
  return result;
}
std::unique_ptr<UwfTransport> PrecheckedUwf::makeReadView() const {
  auto view = readView(m_downstream);
  if (view == m_downstream) return {};
  return std::make_unique<ReadView>(*this, std::move(view));
}
Capability PrecheckedUwf::probeImpl(const Request& request) const { return probeWith(*m_downstream, request); }
Capability PrecheckedUwf::probeWith(const UwfTransport& downstream, const Request& request) const {
  const auto facts = stateSnapshot();
  return probeUwfOperation(downstream, request, {{}, facts.get()});
}
Response PrecheckedUwf::dispatch(const Request& request, const Context& context) const { return dispatchWith(*m_downstream, request, context); }
Response PrecheckedUwf::dispatchWith(const UwfTransport& downstream, const Request& request, const Context& context) const {
  const bool independentRead = isIndependentRead(request);
  const bool write = isWrite(request);
  std::unique_lock lock(m_mutex, std::defer_lock);
  if (!independentRead) lock.lock();
  const auto published = m_published.load();
  const auto* active = activeSession();
  const auto& current = active ? active->current() : *published;
  if (write && current.refreshFailure) return {{}, writeBlockedByRefreshFailure(*current.refreshFailure), Effect::None, {}};
  const UwfStateFacts* facts = context.facts ? context.facts : &current;
  if (const auto rejected = requestAdmissionFailure(request, *facts)) return {{}, rejected->failure(), Effect::None, {}};
  if (m_precheck) {
    if (const auto rejected = m_precheck(request, *facts)) return {{}, rejected->failure(), Effect::None, {}};
  }
  const auto execute = [&](const UwfTransport& target) -> Response { return executeAdmittedUwfOperation(*this, target, request, {context.stop, facts}); };
  if (!write) {
    auto response = execute(downstream);
    const bool exactAbsence = std::holds_alternative<GetVolume>(request) && isAuthoritativeVolumeAbsence(response);
    if (!independentRead && (response.succeeded() || exactAbsence)) {
      const Session session(*this);
      (void)recordUwfState(session.edit(), request, response);
    }
    return response;
  }
  // Data maintenance is subject to write admission but has no configuration receipt to publish.
  const bool dataCommit = std::holds_alternative<CommitFile>(request) || std::holds_alternative<CommitFileDeletion>(request) ||
                          std::holds_alternative<CommitRegistry>(request) || std::holds_alternative<CommitRegistryDeletion>(request);
  if (dataCommit) return execute(*m_downstream);
  const Session session(*this);
  // Each public SetVolume in the batch records its own receipts and required refresh.
  if (std::holds_alternative<ProtectAll>(request) || std::holds_alternative<UnprotectAll>(request)) return execute(*m_downstream);
  auto& working = session.edit();
  std::optional<UwfStateFacts> prepared;
  if (facts == &working) {
    // Keep this request's input stable while its primitive receipts advance the transaction.
    prepared = *facts;
    facts = &*prepared;
  }
  const RecordingUwf recording(*m_downstream, working);
  auto response = execute(recording);
  // Use the final failure receipt, including exceptions normalized by operation execution.
  if (response.failure) (void)recordUwfState(working, request, response, facts);
  const bool needsRefresh = recording.refreshRequired() || (response.failure && response.effect != Effect::None);
  if (needsRefresh && (response.succeeded() || response.effect != Effect::None)) {
    // Cancellation cannot undo a configuration change already acknowledged by
    // the provider. Complete its state publication before another operation.
    const auto refreshed = refreshState();
    response.warnings.insert(response.warnings.end(), refreshed.warnings.begin(), refreshed.warnings.end());
    if (refreshed.failure) {
      response.attempts.insert(response.attempts.end(), refreshed.attempts.begin(), refreshed.attempts.end());
      response.warnings.push_back("Refreshing the global UWF state failed: " + refreshed.failure->message);
      if (!response.failure) {
        auto failure = *refreshed.failure;
        failure.message = "The UWF write completed, but refreshing the global state failed: " + failure.message;
        failure.effect = response.effect;
        response.failure = std::move(failure);
      }
    } else if (!response.failure) {
      if (auto targetFailure = postRefreshWriteFailure(session.current(), request)) {
        targetFailure->message = "The UWF write completed, but observing the updated state failed: " + targetFailure->message;
        targetFailure->effect = response.effect;
        response.failure = std::move(targetFailure);
      }
    }
  } else if (recording.conflictedAddVolume() && !context.stop.stop_requested()) {
    // A provider Conflict on AddVolume can indicate an external registration
    // since the last snapshot. Probe the volume and its Next file exclusions
    // before updating working so published snapshots stay complete on retry.
    const auto& volumeId = *recording.conflictedAddVolume();
    const Request volumeProbe = GetVolume{volumeId, compat::Session::Next};
    const Request exclusionsProbe = GetFileExclusions{volumeId, compat::Session::Next};
    try {
      const auto observed = m_downstream->execute(volumeProbe, context);
      if (observed.succeeded() && !context.stop.stop_requested()) {
        const auto exclusions = m_downstream->execute(exclusionsProbe, context);
        if (exclusions.succeeded()) {
          (void)recordUwfState(working, volumeProbe, observed);
          (void)recordUwfState(working, exclusionsProbe, exclusions);
          if (!context.stop.stop_requested()) {
            const Request swapProbe = GetSwapfileSize{volumeId, compat::Session::Next};
            const auto swap = m_downstream->execute(swapProbe, context);
            if (swap.succeeded()) (void)recordUwfState(working, swapProbe, swap);
          }
        }
      }
    } catch (...) {
    }
  }
  return response;
}
}  // namespace uwf::app
