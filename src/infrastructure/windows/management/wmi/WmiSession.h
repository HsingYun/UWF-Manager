// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#pragma once

#include <memory>

#include "infrastructure/windows/management/wmi/WmiOperations.h"

namespace uwf::windows::wmi {

struct WmiThreadContext;

class WmiSession final : public WmiOperations {
 public:
  ~WmiSession() override;
  [[nodiscard]] std::function<WmiOperations&()> threadAccessor() override;
  WmiSession(const WmiSession&) = delete;
  WmiSession& operator=(const WmiSession&) = delete;

  // The session owns connection recovery for its fixed namespace.
  void ensureConnected() const override;

  // Returns non-system properties and __PATH when supplied. Projection rows
  // may legitimately have no __PATH.
  std::vector<WmiRow> query(const std::string& wql, std::stop_token stop = {}) const override;

  // Requests locatable instances (WBEM_FLAG_ENSURE_LOCATABLE); callers validate
  // __PATH per consumed row so unrelated corrupted rows can be isolated.
  std::vector<WmiRow> queryInstances(const std::string& wql, std::stop_token stop = {}) const override;

  // Connection, access and protocol failures throw rather than imply absence.
  [[nodiscard]] WmiClassStatus classStatus(const std::string& className) const override;

  [[nodiscard]] WmiRow getObject(const std::string& objectPath) const override;
  [[nodiscard]] std::optional<WmiRow> findObject(const std::string& objectPath) const override;

  // Accepts a class name, instance __PATH or relative keyed object path.
  // Success requires synchronous completion and a uint32 ReturnValue of zero;
  // callers interpret other outputs. Dispatched writes are never replayed, and
  // matching readback cannot establish that a failed transition completed.
  WmiMethodOutput invokeMethod(const std::string& objectPath, const std::string& methodName, const WmiRow& inputs = {}) const override;
  // Reconnects and retries once after a recognized transport failure. Mutating
  // methods must use invokeMethod instead.
  [[nodiscard]] WmiMethodOutput callMethodRead(const std::string& objectPath, const std::string& methodName, const WmiRow& inputs = {}) const override;
  // Uses native async WMI; the invoking thread cancels on stop. There is no
  // local deadline for provider completion.
  [[nodiscard]] WmiMethodOutput callMethodReadOnce(const std::string& objectPath, const std::string& methodName, const WmiRow& inputs,
                                                   std::stop_token stopToken) const override;

  // Explicit create-only/update-only mode preserves concurrency semantics.
  void putInstance(const std::string& className, const WmiRow& props, WmiPutMode mode) const override;

 private:
  enum class QueryMode { Projection, LocatableInstances };
  friend struct WmiThreadContext;
  // WmiThreadContext owns the two fixed-namespace sessions for each thread.
  explicit WmiSession(std::string namespacePath);
  std::vector<WmiRow> executeQuery(const std::string& wql, QueryMode mode, std::stop_token stop) const;
  void ensureConnectedWithinOperation() const;
  void reconnectWithinOperation() const;
  void invalidate() const;

  struct Impl;
  std::unique_ptr<Impl> m_impl;
};

}  // namespace uwf::windows::wmi
