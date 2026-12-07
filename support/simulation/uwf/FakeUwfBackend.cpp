// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#include "FakeUwfBackend.h"

#include <algorithm>
#include <stdexcept>

#include "FakeUwfSystem.h"
#include "infrastructure/uwf/errors/WindowsUwfError.h"

namespace uwf::simulation {
namespace {
using namespace compat;
using Fake = FakeUwfBackend;
using ModelFailure = Fake::System::Failure;
bool isComposedRequest(const Request& request) {
  return std::visit(
      []<class R>(const R& operation) {
        if constexpr (std::is_same_v<R, GetBoolean>)
          return operation.property == BooleanProperty::RegistryChangesAlwaysPersisted;
        else if constexpr (std::is_same_v<R, EditFileExclusion> || std::is_same_v<R, EditRegistryExclusion>)
          return operation.action == ExclusionAction::Clear;
        else
          return Fake::System::hasNoPrimitive<R>;
      },
      request);
}
std::optional<Response> capabilityRejection(const Capability& support) {
  if (support.support == Support::Unsupported || support.support == Support::Unavailable)
    return Response::fail(support.support == Support::Unsupported ? ErrorKind::Unsupported : ErrorKind::Unavailable, support.reason);
  return {};
}
ModelFailure receiptFailure(const Request& request, ModelFailure failure, const bool captured, const bool writeInvoked) {
  if (!captured && failure.capturedStatus) {
    if (failure.publicStatus) failure.code = *failure.publicStatus;
    failure.kind = windows::classifyWindowsUwfError(static_cast<std::uint32_t>(failure.code), request).value_or(ErrorKind::Failed);
  }
  if (!captured && writeInvoked) failure.effect = Effect::Uncertain;
  return failure;
}
}  // namespace

FakeUwfBackend::FakeUwfBackend(std::string name) : FakeUwfBackend(State{}, std::move(name), Profile{}) {}
FakeUwfBackend::FakeUwfBackend(State state, std::string name) : FakeUwfBackend(std::move(state), std::move(name), Profile{}) {}
FakeUwfBackend::FakeUwfBackend(State state, std::string name, const Profile profile)
    : FakeUwfBackend(createSystem(std::move(state)), std::move(name), profile) {}
FakeUwfBackend::FakeUwfBackend(SystemHandle system, std::string name) : FakeUwfBackend(std::move(system), std::move(name), Profile{}) {}
FakeUwfBackend::FakeUwfBackend(SystemHandle system, std::string name, const Profile profile)
    : m_name(std::move(name)), m_profile(profile), m_system(std::move(system)) {
  if (!m_system) throw std::invalid_argument("A simulated UWF system is required");
}
FakeUwfBackend::SystemHandle FakeUwfBackend::createSystem() { return createSystem(State{}); }
FakeUwfBackend::SystemHandle FakeUwfBackend::createSystem(State state) { return std::make_shared<System>(std::move(state)); }
std::string FakeUwfBackend::name() const { return m_name; }
std::optional<Capability> FakeUwfBackend::capabilityOverride(const Request& request) const {
  const auto exact = std::ranges::find_if(m_capabilities, [&request](const auto& item) { return item.first == request; });
  if (exact != m_capabilities.end()) return exact->second;
  const auto operation = m_operationCapabilities.find(operationName(request));
  if (operation != m_operationCapabilities.end()) return operation->second;
  return {};
}
Capability FakeUwfBackend::capability(const Request& request) const {
  if (isComposedRequest(request)) return {Support::Unsupported, "This operation is composed by the UWF abstraction"};
  if (const auto* commit = std::get_if<CommitFile>(&request)) {
    // The native path would resolve against the calling process's current drive.
    if (m_system->configuredWithoutDriveLetter(commit->volume))
      return {Support::Unsupported, "A simulated file commit requires a configured Current drive letter"};
  }
  if (const auto overridden = capabilityOverride(request)) return *overridden;
  if (const auto* setter = std::get_if<SetBoolean>(&request); setter && setter->property == BooleanProperty::ShutdownPending)
    return {Support::Unsupported, "ShutdownPending is read-only"};
  if (m_profile.savedMode == SavedModeProfile::Unsupported) {
    const auto* get = std::get_if<GetNumber>(&request);
    const auto* set = std::get_if<SetNumber>(&request);
    if ((get && get->property == NumberProperty::ResetPersistentStateSavedMode) ||
        (set && (set->property == NumberProperty::ResetPersistentStateSavedMode ||
                 (set->property == NumberProperty::ResetPersistentState && set->value == static_cast<std::uint32_t>(ResetMode::Saved)))))
      return {Support::Unsupported, "SavedMode is unavailable in this FakeUWF profile"};
  }
  return {Support::Supported, {}};
}
Capability FakeUwfBackend::probeImpl(const Request& request) const {
  const std::lock_guard lock(m_system->mutex);
  return capability(request);
}
std::optional<FakeUwfBackend::Fault> FakeUwfBackend::takeFault(const Request& request, const FaultTiming timing) const {
  const auto found = std::ranges::find_if(m_faults, [&request, timing](const auto& fault) {
    return fault.timing == timing && (!fault.request || *fault.request == request) && (fault.operation.empty() || fault.operation == operationName(request));
  });
  if (found == m_faults.end()) return {};
  auto result = std::move(*found);
  m_faults.erase(found);
  return result;
}
Response FakeUwfBackend::executePrimitive(const Request& request, const Context& context, const ReceiptSurface surface) const {
  const auto fail = [this, &request](const ErrorKind kind, std::string message, const Effect effect = Effect::None, const std::int64_t code = 0) {
    return Response::fail(kind, message, effect, {{m_name, operationName(request), code, message}});
  };
  if (context.stop.stop_requested()) return fail(ErrorKind::Canceled, "The UWF operation was canceled");
  if (surface == ReceiptSurface::Captured) {
    if (const auto* commit = std::get_if<CommitRegistry>(&request); commit && !commit->hasRepresentableValueSelection())
      return Response::fail(ErrorKind::Unsupported, "The captured registry driver does not support whole-key commit");
    if (const auto* deletion = std::get_if<CommitRegistryDeletion>(&request); deletion && !deletion->hasRepresentableValueSelection())
      return Response::fail(ErrorKind::Unsupported, "The captured registry driver cannot safely distinguish default-value deletion from whole-key deletion");
  }
  if (auto failure = capabilityRejection(capability(request))) return std::move(*failure);
  if (const auto fault = takeFault(request, FaultTiming::Before)) return fail(fault->kind, fault->message, Effect::None, fault->code);
  if (m_traceEnabled) m_primitiveRequests.push_back(request);
  Response response;
  bool writeInvoked = false;
  try {
    const auto effect = isWrite(request) ? Effect::Confirmed : Effect::None;
    const System::Checkpoint checkpoint = [this, &request](const FaultTiming timing, const Effect reachedEffect) {
      if (m_traceEnabled) m_stages.push_back({request, timing});
      if (auto fault = takeFault(request, timing)) throw ModelFailure{fault->kind, fault->message, reachedEffect, fault->code};
    };
    writeInvoked = isWrite(request);
    response.value = m_system->dispatch(request, checkpoint);
    response.effect = effect;
    if (auto afterEffectFault = takeFault(request, FaultTiming::AfterEffect))
      response = fail(afterEffectFault->kind, afterEffectFault->message, effect == Effect::None ? Effect::None : Effect::Uncertain, afterEffectFault->code);
  } catch (const ModelFailure& failure) {
    const auto receipt = receiptFailure(request, failure, surface == ReceiptSurface::Captured, writeInvoked);
    response = fail(receipt.kind, receipt.message, receipt.effect, receipt.code);
  } catch (const std::bad_alloc& failure) {
    response = fail(ErrorKind::ResourceExhausted, failure.what(), writeInvoked ? Effect::Uncertain : Effect::None);
  } catch (const std::invalid_argument& failure) {
    response = fail(ErrorKind::InvalidArgument, failure.what(), surface == ReceiptSurface::Portable && writeInvoked ? Effect::Uncertain : Effect::None);
  }
  return response;
}
Response FakeUwfBackend::dispatch(const Request& request, const Context& context) const {
  const std::lock_guard lock(m_system->mutex);
  auto response = executePrimitive(request, context, ReceiptSurface::Portable);
  if (m_traceEnabled) m_trace.push_back({request, response});
  return response;
}
Response FakeUwfBackend::executeCapturedPrimitiveForTest(const Request& request, const Context& context) const {
  const std::lock_guard lock(m_system->mutex);
  auto response = executePrimitive(request, context, ReceiptSurface::Captured);
  if (m_traceEnabled) m_trace.push_back({request, response, true});
  return response;
}
void FakeUwfBackend::setCapability(Request request, Capability support) {
  const std::lock_guard lock(m_system->mutex);
  const auto found = std::ranges::find_if(m_capabilities, [&request](const auto& item) { return item.first == request; });
  if (found == m_capabilities.end())
    m_capabilities.emplace_back(std::move(request), std::move(support));
  else
    found->second = std::move(support);
}
void FakeUwfBackend::setOperationCapability(std::string operation, Capability support) {
  const std::lock_guard lock(m_system->mutex);
  m_operationCapabilities.insert_or_assign(std::move(operation), std::move(support));
}
void FakeUwfBackend::clearCapabilityOverrides() {
  const std::lock_guard lock(m_system->mutex);
  m_capabilities.clear();
  m_operationCapabilities.clear();
}
void FakeUwfBackend::inject(Fault fault) {
  const std::lock_guard lock(m_system->mutex);
  m_faults.push_back(std::move(fault));
}
void FakeUwfBackend::setTraceEnabled(const bool enabled) {
  const std::lock_guard lock(m_system->mutex);
  m_traceEnabled = enabled;
}
bool FakeUwfBackend::traceEnabled() const {
  const std::lock_guard lock(m_system->mutex);
  return m_traceEnabled;
}
std::vector<FakeUwfBackend::TraceEntry> FakeUwfBackend::trace() const {
  std::vector<TraceEntry> entries;
  {
    const std::lock_guard lock(m_system->mutex);
    entries = m_trace;
  }
  // Trace collection exposes the same receipts as execute(). Direct primitive
  // test calls intentionally retain their raw unnormalized responses.
  for (auto& entry : entries)
    if (!entry.capturedPrimitive) entry.response = normalizeResponse(entry.request, std::move(entry.response));
  return entries;
}
void FakeUwfBackend::clearTrace() {
  const std::lock_guard lock(m_system->mutex);
  m_trace.clear();
}
std::vector<Request> FakeUwfBackend::primitiveRequests() const {
  const std::lock_guard lock(m_system->mutex);
  return m_primitiveRequests;
}
void FakeUwfBackend::clearPrimitiveRequests() {
  const std::lock_guard lock(m_system->mutex);
  m_primitiveRequests.clear();
}
std::vector<FakeUwfBackend::StageEntry> FakeUwfBackend::stages() const {
  const std::lock_guard lock(m_system->mutex);
  return m_stages;
}
}  // namespace uwf::simulation
