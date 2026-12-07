// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#include "infrastructure/windows/management/wmi/WmiSession.h"

// clang-format off
#include <windows.h>
#include <wbemidl.h>
// clang-format on

#include <atomic>
#include <chrono>
#include <exception>
#include <format>
#include <map>
#include <optional>
#include <stop_token>
#include <string>
#include <thread>
#include <utility>

#include "foundation/logging/Log.h"
#include "infrastructure/windows/management/wmi/WmiException.h"
#include "infrastructure/windows/management/wmi/WmiMethodCompletion.h"
#include "infrastructure/windows/management/wmi/WmiNamespaces.h"
#include "infrastructure/windows/management/wmi/WmiRuntime.h"
#include "infrastructure/windows/management/wmi/WmiVariantCodec.h"
#include "infrastructure/windows/resources/ComPtr.h"
#include "infrastructure/windows/text/UnicodeConversion.h"

namespace uwf::windows::wmi {

namespace {
using namespace detail;
constexpr auto kQueryTimeout = std::chrono::seconds(30);
constexpr LONG kEnumerationPollMilliseconds = 100;

bool isPreDispatchAsyncError(const HRESULT hr) noexcept {
  return hr == static_cast<HRESULT>(WBEM_E_INVALID_CLASS) || hr == static_cast<HRESULT>(WBEM_E_INVALID_METHOD) ||
         hr == static_cast<HRESULT>(WBEM_E_METHOD_NOT_IMPLEMENTED) || hr == static_cast<HRESULT>(WBEM_E_METHOD_DISABLED) ||
         hr == static_cast<HRESULT>(WBEM_E_INVALID_PARAMETER) || hr == static_cast<HRESULT>(WBEM_E_INVALID_METHOD_PARAMETERS) ||
         hr == static_cast<HRESULT>(WBEM_E_ACCESS_DENIED) || hr == E_INVALIDARG || hr == RPC_E_SERVER_DIED_DNE ||
         hr == HRESULT_FROM_WIN32(RPC_S_CALL_FAILED_DNE);
}

class AsyncMethodSink final : public IWbemObjectSink {
 public:
  explicit AsyncMethodSink(std::shared_ptr<WmiMethodCompletion> state) : m_state(std::move(state)) {}

  HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid, void** object) noexcept override {
    if (!object) return E_POINTER;
    if (iid == IID_IUnknown || iid == IID_IWbemObjectSink) {
      *object = static_cast<IWbemObjectSink*>(this);
      AddRef();
      return S_OK;
    }
    *object = nullptr;
    return E_NOINTERFACE;
  }

  ULONG STDMETHODCALLTYPE AddRef() noexcept override { return ++m_refs; }
  ULONG STDMETHODCALLTYPE Release() noexcept override {
    const ULONG refs = --m_refs;
    // The final COM reference owns sink destruction.
    if (refs == 0) delete this;
    return refs;
  }

  HRESULT STDMETHODCALLTYPE Indicate(const LONG count, IWbemClassObject** objects) noexcept override {
    if (count != 1 || !objects || !objects[0]) return static_cast<HRESULT>(WBEM_E_FAILED);
    SrwExclusiveLock lock(m_state->lock);
    if (m_state->output) return static_cast<HRESULT>(WBEM_E_FAILED);
    m_state->output = ComPtr<IWbemClassObject>::retain(objects[0]);
    return WBEM_S_NO_ERROR;
  }

  HRESULT STDMETHODCALLTYPE SetStatus(const LONG flags, const HRESULT result, BSTR, IWbemClassObject*) noexcept override {
    if (flags != WBEM_STATUS_COMPLETE) return WBEM_S_NO_ERROR;
    m_state->complete(result);
    return WBEM_S_NO_ERROR;
  }

 private:
  std::atomic<ULONG> m_refs{1};
  std::shared_ptr<WmiMethodCompletion> m_state;
};

}  // namespace

struct WmiSession::Impl {
  explicit Impl(std::string path) : namespacePath(std::move(path)), ownerThread(std::this_thread::get_id()) {}

  class OperationGuard {
   public:
    explicit OperationGuard(Impl& owner) : m_owner(owner) {
      if (owner.ownerThread != std::this_thread::get_id()) {
        throw WmiProtocolError("access WMI session", "thread-local session was used from a different thread");
      }
      m_acquired = !owner.operationActive;
      if (m_acquired) m_owner.operationActive = true;
    }
    ~OperationGuard() {
      if (m_acquired) m_owner.operationActive = false;
    }
    [[nodiscard]] explicit operator bool() const { return m_acquired; }

   private:
    Impl& m_owner;
    bool m_acquired;
  };

  ComPtr<IWbemLocator> locator;
  ComPtr<IWbemServices> services;
  std::map<std::string, ComPtr<IWbemClassObject>> classObjects;
  std::string namespacePath;
  std::thread::id ownerThread;
  bool operationActive = false;

  void reset() {
    classObjects.clear();
    services.reset();
    locator.reset();
  }

  template <typename Action>
  decltype(auto) runReadWithRetry(const std::string& operationName, Action&& action) {
    OperationGuard operation(*this);
    if (!operation) throw WmiProtocolError(operationName, "reentrant request on the same thread");
    try {
      return action();
    } catch (const WmiTransportError&) {
      reset();
    }
    try {
      return action();
    } catch (const WmiTransportError&) {
      reset();
      throw;
    }
  }

  IWbemClassObject* classObject(const std::string& className, const std::string& operation, const bool allowMissing = false) {
    if (const auto found = classObjects.find(className); found != classObjects.end()) return found->second.get();
    const UniqueBstr classPath(utf8ToWide(className));
    ComPtr<IWbemClassObject> object;
    const ScopedComErrorInfo errorInfo;
    const HRESULT hr = services->GetObject(classPath, 0, nullptr, object.put(), nullptr);
    if (allowMissing && (hr == static_cast<HRESULT>(WBEM_E_INVALID_CLASS) || hr == static_cast<HRESULT>(WBEM_E_NOT_FOUND))) return nullptr;
    if (FAILED(hr)) throwComFailure(hr, operation, appendExtendedErrorDetail(std::format("GetObject({}) failed: {}", className, hrText(hr))));
    if (!object) throw WmiProtocolError(operation, "provider returned no class object");
    auto* raw = object.get();
    classObjects.emplace(className, std::move(object));
    return raw;
  }

  PreparedMethodCall prepareMethod(const std::string& objectPath, const std::string& methodName, const WmiRow& inputs) {
    const std::string operation = std::format("prepare WMI method {} on {}", methodName, objectPath);
    if (objectPath.empty()) throw WmiProtocolError(operation, "object path is empty; read the row before invoking an instance method");
    std::string className = classNameFromObjectPath(objectPath);
    if (className.empty()) throw WmiProtocolError(operation, "object path has no class name");
    IWbemClassObject* definition = classObject(className, operation, false);
    return prepareMethodCall(*definition, std::move(className), objectPath, methodName, inputs);
  }
};

WmiSession::WmiSession(std::string namespacePath) : m_impl(std::make_unique<Impl>(std::move(namespacePath))) {}
std::function<WmiOperations&()> WmiSession::threadAccessor() {
  const bool embedded = m_impl->namespacePath == kWmiNamespaceEmbedded;
  return [embedded]() -> WmiOperations& { return embedded ? embeddedWmiSession() : cimv2WmiSession(); };
}
WmiSession::~WmiSession() = default;

void WmiSession::invalidate() const { m_impl->reset(); }

void WmiSession::ensureConnected() const {
  m_impl->runReadWithRetry("connect WMI session", [&] { ensureConnectedWithinOperation(); });
}

void WmiSession::ensureConnectedWithinOperation() const {
  if (!m_impl->services) reconnectWithinOperation();
}

void WmiSession::reconnectWithinOperation() const {
  UWF_LOG_D("wmi") << "connection started: namespace=" << m_impl->namespacePath;

  m_impl->reset();

  ULONG_PTR contextToken = 0;
  HRESULT hr = CoGetContextToken(&contextToken);
  if (FAILED(hr)) {
    throw WmiInfrastructureError(static_cast<int32_t>(hr), "obtain COM apartment", hrText(hr));
  }

  hr = CoCreateInstance(CLSID_WbemLocator, nullptr, CLSCTX_INPROC_SERVER, IID_IWbemLocator, m_impl->locator.putVoid());
  if (FAILED(hr) || !m_impl->locator) {
    const HRESULT failure = FAILED(hr) ? hr : E_UNEXPECTED;
    m_impl->reset();
    throw WmiInfrastructureError(static_cast<int32_t>(failure), "create WMI locator", hrText(failure));
  }

  const std::wstring nsW = utf8ToWide(m_impl->namespacePath);
  const UniqueBstr ns(nsW);
  {
    const ScopedComErrorInfo errorInfo;
    hr = m_impl->locator->ConnectServer(ns, nullptr, nullptr, nullptr, WBEM_FLAG_CONNECT_USE_MAX_WAIT, nullptr, nullptr, m_impl->services.put());
    if (FAILED(hr) || !m_impl->services) {
      const HRESULT failure = FAILED(hr) ? hr : E_UNEXPECTED;
      std::string detail = appendExtendedErrorDetail(hrText(failure));
      m_impl->reset();
      throwComFailure(failure, "connect WMI namespace " + m_impl->namespacePath, std::move(detail));
    }
  }

  hr = CoSetProxyBlanket(m_impl->services.get(), RPC_C_AUTHN_WINNT, RPC_C_AUTHZ_NONE, nullptr, RPC_C_AUTHN_LEVEL_CALL, RPC_C_IMP_LEVEL_IMPERSONATE, nullptr,
                         EOAC_NONE);
  if (FAILED(hr)) {
    m_impl->reset();
    throwComFailure(hr, "configure WMI proxy security", hrText(hr));
  }
  UWF_LOG_I("wmi") << "connection established: namespace=" << m_impl->namespacePath;
}

std::vector<WmiRow> WmiSession::query(const std::string& wql, std::stop_token stop) const { return executeQuery(wql, QueryMode::Projection, stop); }

std::vector<WmiRow> WmiSession::queryInstances(const std::string& wql, std::stop_token stop) const {
  return executeQuery(wql, QueryMode::LocatableInstances, stop);
}

std::vector<WmiRow> WmiSession::executeQuery(const std::string& wql, const QueryMode mode, const std::stop_token stop) const {
  return m_impl->runReadWithRetry("execute WMI query", [&] {
    const auto deadline = std::chrono::steady_clock::now() + kQueryTimeout;
    if (stop.stop_requested()) throw WmiCancelled("execute WMI query");
    ensureConnectedWithinOperation();
    if (stop.stop_requested()) throw WmiCancelled("execute WMI query");
    std::vector<WmiRow> rows;
    const UniqueBstr language(L"WQL");
    const UniqueBstr queryText(utf8ToWide(wql));
    ComPtr<IEnumWbemClassObject> enumerator;
    const long flags = WBEM_FLAG_FORWARD_ONLY | WBEM_FLAG_RETURN_IMMEDIATELY | (mode == QueryMode::LocatableInstances ? WBEM_FLAG_ENSURE_LOCATABLE : 0);
    {
      const ScopedComErrorInfo errorInfo;
      const HRESULT queryHr = m_impl->services->ExecQuery(language, queryText, flags, nullptr, enumerator.put());
      if (FAILED(queryHr)) throwComFailure(queryHr, "execute WMI query", appendExtendedErrorDetail(std::format("{}; WQL: {}", hrText(queryHr), wql)));
    }
    if (!enumerator) throw WmiProtocolError("execute WMI query", std::format("provider returned no enumerator; WQL: {}", wql));
    const HRESULT blanketHr = CoSetProxyBlanket(enumerator.get(), RPC_C_AUTHN_WINNT, RPC_C_AUTHZ_NONE, nullptr, RPC_C_AUTHN_LEVEL_CALL,
                                                RPC_C_IMP_LEVEL_IMPERSONATE, nullptr, EOAC_NONE);
    if (FAILED(blanketHr)) throwComFailure(blanketHr, "configure WMI enumerator proxy security", std::format("{}; WQL: {}", hrText(blanketHr), wql));

    while (true) {
      if (std::chrono::steady_clock::now() >= deadline)
        throw WmiInfrastructureError(static_cast<int32_t>(WBEM_E_TIMED_OUT), "enumerate WMI query", std::format("query deadline exceeded; WQL: {}", wql));
      ComPtr<IWbemClassObject> obj;
      ULONG got = 0;
      HRESULT nextHr = S_OK;
      {
        const ScopedComErrorInfo errorInfo;
        nextHr = enumerator->Next(kEnumerationPollMilliseconds, 1, obj.put(), &got);
        if (stop.stop_requested()) throw WmiCancelled("enumerate WMI query");
        if (FAILED(nextHr)) throwComFailure(nextHr, "enumerate WMI query", appendExtendedErrorDetail(std::format("{}; WQL: {}", hrText(nextHr), wql)));
      }
      if (got > 1 || (got == 1) != static_cast<bool>(obj)) {
        throw WmiProtocolError("enumerate WMI query", std::format("inconsistent row count/object pair; WQL: {}", wql));
      }
      if (got == 0) {
        if (nextHr == WBEM_S_FALSE) break;
        if (nextHr == WBEM_S_TIMEDOUT) continue;
        throw WmiProtocolError("enumerate WMI query", std::format("no object without completion status {}; WQL: {}", hrText(nextHr), wql));
      }
      // Keep WBEM_FLAG_ENSURE_LOCATABLE on LocatableInstances so WMI populates
      // __PATH on valid instances, while decoding rows with Optional __PATH so
      // callers can validate __PATH per row and isolate unrelated corrupted rows.
      rows.push_back(readObjectProps(*obj, PathRequirement::Optional, std::format("decode WMI query row {}; WQL: {}", rows.size(), wql)));
      if (nextHr == WBEM_S_FALSE) break;
    }
    UWF_LOG_D("wmi") << "query completed: rows=" << rows.size() << " wql=" << wql;
    return rows;
  });
}

WmiClassStatus WmiSession::classStatus(const std::string& className) const {
  return m_impl->runReadWithRetry("probe WMI class", [&] {
    ensureConnectedWithinOperation();
    return m_impl->classObject(className, "probe WMI class " + className, true) ? WmiClassStatus::Present : WmiClassStatus::Missing;
  });
}

std::optional<WmiRow> WmiSession::findObject(const std::string& objectPath) const {
  return m_impl->runReadWithRetry("read WMI object", [&]() -> std::optional<WmiRow> {
    ensureConnectedWithinOperation();
    const UniqueBstr path(utf8ToWide(objectPath));
    ComPtr<IWbemClassObject> object;
    {
      const ScopedComErrorInfo errorInfo;
      const HRESULT hr = m_impl->services->GetObject(path, 0, nullptr, object.put(), nullptr);
      if (FAILED(hr)) throwComFailure(hr, "read WMI object " + objectPath, appendExtendedErrorDetail(hrText(hr)));
    }
    if (!object) return std::nullopt;
    return readObjectProps(*object, PathRequirement::Required, "decode WMI object " + objectPath);
  });
}

WmiRow WmiSession::getObject(const std::string& objectPath) const {
  if (auto found = findObject(objectPath)) return std::move(*found);
  throw WmiProtocolError("read WMI object " + objectPath, "provider returned no object");
}

WmiMethodOutput WmiSession::invokeMethod(const std::string& objectPath, const std::string& methodName, const WmiRow& inputs) const {
  Impl::OperationGuard operation(*m_impl);
  if (!operation) throw WmiProtocolError("invoke WMI method " + methodName, "reentrant request on the same thread");
  const std::string operationName = std::format("invoke WMI method {} on {}", methodName, objectPath);
  try {
    ensureConnectedWithinOperation();
    PreparedMethodCall prepared = m_impl->prepareMethod(objectPath, methodName, inputs);
    ComPtr<IWbemClassObject> output;
    {
      const ScopedComErrorInfo errorInfo;
      const HRESULT hr = m_impl->services->ExecMethod(prepared.objectPath, prepared.methodName, 0, nullptr, prepared.inputs.get(), output.put(), nullptr);
      if (FAILED(hr)) throwWriteInvocationFailure(hr, operationName, appendExtendedErrorDetail(hrText(hr)));
    }
    return decodeWriteMethodOutput(output.get(), prepared.className, methodName, operationName);
  } catch (const WmiTransportError&) {
    invalidate();
    throw;
  } catch (const WmiInvocationUncertain& error) {
    if (error.code().category() == wmiErrorCategory() && isWmiConnectionFailure(static_cast<int32_t>(error.code().value()))) invalidate();
    throw;
  }
}

WmiMethodOutput WmiSession::callMethodRead(const std::string& objectPath, const std::string& methodName, const WmiRow& inputs) const {
  const std::string operationName = std::format("invoke WMI method {} on {}", methodName, objectPath);
  return m_impl->runReadWithRetry("invoke WMI method " + methodName, [&] {
    ensureConnectedWithinOperation();
    PreparedMethodCall prepared = m_impl->prepareMethod(objectPath, methodName, inputs);
    ComPtr<IWbemClassObject> output;
    {
      const ScopedComErrorInfo errorInfo;
      const HRESULT hr = m_impl->services->ExecMethod(prepared.objectPath, prepared.methodName, 0, nullptr, prepared.inputs.get(), output.put(), nullptr);
      if (FAILED(hr)) throwComFailure(hr, operationName, appendExtendedErrorDetail(hrText(hr)));
    }
    if (!output) throw WmiProtocolError(operationName, "provider returned no output parameters");
    return decodeMethodOutput(*output, prepared.className, methodName);
  });
}

WmiMethodOutput WmiSession::callMethodReadOnce(const std::string& objectPath, const std::string& methodName, const WmiRow& inputs,
                                               const std::stop_token stopToken) const {
  Impl::OperationGuard operation(*m_impl);
  if (!operation) throw WmiProtocolError("invoke single-dispatch WMI method " + methodName, "reentrant request on the same thread");
  const std::string operationName = std::format("invoke single-dispatch WMI method {} on {}", methodName, objectPath);
  auto completion = ReadCompletion::NotDispatched;
  try {
    if (stopToken.stop_requested()) throw WmiCancelled(operationName);
    {
      APTTYPE apartmentType = APTTYPE_CURRENT;
      APTTYPEQUALIFIER qualifier = APTTYPEQUALIFIER_NONE;
      if (SUCCEEDED(CoGetApartmentType(&apartmentType, &qualifier)) && (apartmentType == APTTYPE_STA || apartmentType == APTTYPE_MAINSTA)) {
        throw WmiProtocolError(operationName, "asynchronous WMI method dispatch requires an MTA apartment to prevent STA callback deadlock");
      }
    }
    ensureConnectedWithinOperation();
    PreparedMethodCall prepared = m_impl->prepareMethod(objectPath, methodName, inputs);
    auto state = std::make_shared<WmiMethodCompletion>();
    auto sink = ComPtr<AsyncMethodSink>::adopt(new AsyncMethodSink(state));
    if (stopToken.stop_requested()) throw WmiCancelled(operationName);
    // A failed RPC return can still follow a dispatch. Retain the slot unless
    // natural method completion is observed; never replay this expensive read.
    completion = ReadCompletion::Unknown;
    {
      const ScopedComErrorInfo errorInfo;
      const HRESULT startHr = m_impl->services->ExecMethodAsync(prepared.objectPath, prepared.methodName, 0, nullptr, prepared.inputs.get(), sink.get());
      if (FAILED(startHr)) {
        if (isPreDispatchAsyncError(startHr)) completion = ReadCompletion::NotDispatched;
        throwComFailure(startHr, operationName, appendExtendedErrorDetail(std::format("ExecMethodAsync failed: {}", hrText(startHr))));
      }
    }
    const DWORD waitError = state->wait(stopToken);
    if (waitError != ERROR_SUCCESS) {
      const HRESULT waitHr = HRESULT_FROM_WIN32(waitError);
      const HRESULT cancelHr = m_impl->services->CancelAsyncCall(sink.get());
      std::string detail = std::format("waiting for asynchronous completion failed: {}", hrText(waitHr));
      if (FAILED(cancelHr)) detail += std::format("; cancellation also failed: {}", hrText(cancelHr));
      throw WmiInfrastructureError(static_cast<int32_t>(waitHr), operationName, std::move(detail));
    }
    SrwExclusiveLock lock(state->lock);
    if (stopToken.stop_requested() && !state->completed) {
      lock.unlock();
      const HRESULT cancelHr = m_impl->services->CancelAsyncCall(sink.get());
      lock.lock(state->lock);
      if (state->completed &&
          (state->status == static_cast<HRESULT>(WBEM_E_CALL_CANCELLED) || state->status == static_cast<HRESULT>(WBEM_S_OPERATION_CANCELLED))) {
        throw WmiCancelled(operationName);
      }
      if (!state->completed) {
        if (SUCCEEDED(cancelHr)) throw WmiCancelled(operationName);
        throwComFailure(cancelHr, operationName, std::format("CancelAsyncCall failed: {}", hrText(cancelHr)));
      }
    }
    state->checkReadStatus(completion, operationName);
    auto output = ComPtr<IWbemClassObject>::retain(state->output.get());
    lock.unlock();
    if (!output) throw WmiProtocolError(operationName, "provider completed without output parameters");
    return decodeMethodOutput(*output, prepared.className, methodName);
  } catch (WmiException& error) {
    error.setReadCompletion(completion);
    if (dynamic_cast<const WmiTransportError*>(&error)) invalidate();
    throw;
  } catch (const std::exception& error) {
    WmiProtocolError failure(operationName, error.what());
    failure.setReadCompletion(completion);
    throw failure;
  } catch (...) {
    WmiProtocolError failure(operationName, "single-dispatch method raised an unknown exception");
    failure.setReadCompletion(completion);
    throw failure;
  }
}

void WmiSession::putInstance(const std::string& className, const WmiRow& props, const WmiPutMode mode) const {
  Impl::OperationGuard operation(*m_impl);
  if (!operation) throw WmiProtocolError("write WMI instance " + className, "reentrant request on the same thread");
  const std::string operationName = "write WMI instance " + className;
  try {
    ensureConnectedWithinOperation();
    IWbemClassObject* classObject = m_impl->classObject(className, operationName, false);

    ComPtr<IWbemClassObject> instance;
    HRESULT hr = classObject->SpawnInstance(0, instance.put());
    if (FAILED(hr)) throwComFailure(hr, operationName, std::format("SpawnInstance failed: {}", hrText(hr)));
    if (!instance) throw WmiProtocolError(operationName, "provider returned no writable instance");

    for (const auto& [name, value] : props) {
      UniqueVariant variant;
      valueToVariant(value, variant.get(), operationName, "property " + name);
      const UniqueBstr propertyName(utf8ToWide(name));
      const HRESULT putHr = instance->Put(propertyName, 0, &variant.get(), 0);
      if (FAILED(putHr)) throwComFailure(putHr, operationName, std::format("setting property {} failed: {}", name, hrText(putHr)));
    }

    const long flags = mode == WmiPutMode::CreateOnly ? WBEM_FLAG_CREATE_ONLY : WBEM_FLAG_UPDATE_ONLY;
    {
      const ScopedComErrorInfo errorInfo;
      hr = m_impl->services->PutInstance(instance.get(), flags, nullptr, nullptr);
      if (FAILED(hr)) throwWriteInvocationFailure(hr, operationName, appendExtendedErrorDetail(hrText(hr)));
    }
  } catch (const WmiTransportError&) {
    invalidate();
    throw;
  } catch (const WmiInvocationUncertain& error) {
    if (error.code().category() == wmiErrorCategory() && isWmiConnectionFailure(static_cast<int32_t>(error.code().value()))) invalidate();
    throw;
  }
}

}  // namespace uwf::windows::wmi
