// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#include "infrastructure/windows/management/wmi/MtaWmiOperations.h"

#include <exception>
#include <future>
#include <stdexcept>
#include <system_error>
#include <utility>

#include "infrastructure/windows/execution/MtaExecutor.h"
#include "infrastructure/windows/management/wmi/WmiError.h"
#include "infrastructure/windows/management/wmi/WmiException.h"

namespace uwf::windows::wmi {
namespace {
[[noreturn]] void rethrowAsNotDispatched(const std::exception_ptr failure, const std::string& operation) {
  try {
    std::rethrow_exception(failure);
  } catch (WmiException& error) {
    error.setReadCompletion(ReadCompletion::NotDispatched);
    throw;
  } catch (const std::system_error& error) {
    const int32_t code =
        error.code().category() == std::system_category() ? static_cast<int32_t>(error.code().value()) : static_cast<int32_t>(WmiErrorCode::NotAvailable);
    WmiInfrastructureError wrapped(code, operation, error.what());
    wrapped.setReadCompletion(ReadCompletion::NotDispatched);
    throw wrapped;
  } catch (const std::exception& error) {
    WmiInfrastructureError wrapped(static_cast<int32_t>(WmiErrorCode::NotAvailable), operation, error.what());
    wrapped.setReadCompletion(ReadCompletion::NotDispatched);
    throw wrapped;
  } catch (...) {
    WmiInfrastructureError wrapped(static_cast<int32_t>(WmiErrorCode::NotAvailable), operation, "failed to acquire MTA executor before dispatch");
    wrapped.setReadCompletion(ReadCompletion::NotDispatched);
    throw wrapped;
  }
}

class MtaWmiOperations final : public WmiOperations {
 public:
  MtaWmiOperations(std::function<WmiOperations&()> session, std::shared_ptr<MtaExecutor> executor, MtaExecutorProvider singleDispatchExecutor)
      : m_session(std::move(session)), m_executor(std::move(executor)), m_singleDispatchExecutor(std::move(singleDispatchExecutor)) {
    if (!m_session || !m_executor) throw std::invalid_argument("MTA WMI execution requires a session accessor and executor");
  }
  void ensureConnected() const override {
    m_executor->invoke([&] { m_session().ensureConnected(); });
  }
  std::vector<WmiRow> query(const std::string& wql, std::stop_token stop = {}) const override {
    return m_executor->invoke([&] { return m_session().query(wql, stop); });
  }
  std::vector<WmiRow> queryInstances(const std::string& wql, std::stop_token stop = {}) const override {
    return m_executor->invoke([&] { return m_session().queryInstances(wql, stop); });
  }
  WmiClassStatus classStatus(const std::string& name) const override {
    return m_executor->invoke([&] { return m_session().classStatus(name); });
  }
  WmiRow getObject(const std::string& path) const override {
    return m_executor->invoke([&] { return m_session().getObject(path); });
  }
  std::optional<WmiRow> findObject(const std::string& path) const override {
    return m_executor->invoke([&] { return m_session().findObject(path); });
  }
  WmiMethodOutput invokeMethod(const std::string& path, const std::string& method, const WmiRow& inputs) const override {
    return m_executor->invoke([&] { return m_session().invokeMethod(path, method, inputs); });
  }
  WmiMethodOutput callMethodRead(const std::string& path, const std::string& method, const WmiRow& inputs) const override {
    return m_executor->invoke([&] { return m_session().callMethodRead(path, method, inputs); });
  }
  WmiMethodOutput callMethodReadOnce(const std::string& path, const std::string& method, const WmiRow& inputs, std::stop_token stop) const override {
    const std::string operation = "invoke single-dispatch WMI method " + method + " on " + path;
    std::shared_ptr<MtaExecutor> target;
    try {
      target = m_singleDispatchExecutor ? m_singleDispatchExecutor() : m_executor;
      if (!target) throw std::runtime_error("MTA single-dispatch WMI executor is unavailable");
    } catch (...) {
      rethrowAsNotDispatched(std::current_exception(), operation);
    }
    if (target->isCurrentThread()) return m_session().callMethodReadOnce(path, method, inputs, stop);
    std::future<WmiMethodOutput> pending;
    try {
      pending = target->submit([&] { return m_session().callMethodReadOnce(path, method, inputs, stop); });
    } catch (...) {
      rethrowAsNotDispatched(std::current_exception(), operation);
    }
    return pending.get();
  }
  void putInstance(const std::string& name, const WmiRow& properties, WmiPutMode mode) const override {
    m_executor->invoke([&] { m_session().putInstance(name, properties, mode); });
  }

 private:
  std::function<WmiOperations&()> m_session;
  std::shared_ptr<MtaExecutor> m_executor;
  MtaExecutorProvider m_singleDispatchExecutor;
};
}  // namespace

std::shared_ptr<WmiOperations> mtaWmiOperations(std::function<WmiOperations&()> session, std::shared_ptr<MtaExecutor> executor,
                                                MtaExecutorProvider singleDispatchExecutor) {
  return std::make_shared<MtaWmiOperations>(std::move(session), std::move(executor), std::move(singleDispatchExecutor));
}
}  // namespace uwf::windows::wmi
