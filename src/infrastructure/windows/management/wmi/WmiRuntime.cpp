// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#include "infrastructure/windows/management/wmi/WmiRuntime.h"

#include <mutex>
#include <optional>
#include <stdexcept>

#include "infrastructure/windows/management/wmi/WmiException.h"
#include "infrastructure/windows/management/wmi/WmiNamespaces.h"
#include "infrastructure/windows/management/wmi/WmiSession.h"
#include "infrastructure/windows/management/wmi/WmiVariantCodec.h"
#include "infrastructure/windows/resources/ComApartment.h"

namespace uwf::windows::wmi {
namespace {

class ThreadComApartment final {
 public:
  ThreadComApartment() : m_lease(ScopedComApartment::acquireMtaOrMatchingSta()) {
    if (!m_lease.initialized())
      throw WmiInfrastructureError(static_cast<int32_t>(m_lease.status()), "initialize COM apartment", detail::hrText(m_lease.status()));
    static std::once_flag securityOnce;
    std::call_once(securityOnce, [] {
      const HRESULT result = initializeDefaultComSecurity();
      if (FAILED(result)) throw WmiInfrastructureError(static_cast<int32_t>(result), "initialize COM security", detail::hrText(result));
    });
  }

  ThreadComApartment(const ThreadComApartment&) = delete;
  ThreadComApartment& operator=(const ThreadComApartment&) = delete;

 private:
  // Acquire COM before security initialization; constructor failure releases it.
  ScopedComApartment m_lease;
};

}  // namespace

struct WmiThreadContext {
  // Reverse destruction releases both sessions before their apartment lease.
  ThreadComApartment apartment;
  WmiSession embedded{kWmiNamespaceEmbedded};
  WmiSession cimv2{kWmiNamespaceCimv2};
};

namespace {

thread_local std::optional<WmiThreadContext> threadContextStorage;
thread_local bool threadContextRetired = false;

WmiThreadContext& threadContext() {
  if (threadContextRetired) throw std::logic_error("WMI thread context was already destroyed");
  if (!threadContextStorage) threadContextStorage.emplace();
  return *threadContextStorage;
}

}  // namespace

WmiOperations& embeddedWmiSession() { return threadContext().embedded; }
WmiOperations& cimv2WmiSession() { return threadContext().cimv2; }
void initializeWmiRuntime() { static_cast<void>(threadContext()); }
void shutdownWmiRuntime() noexcept {
  threadContextStorage.reset();
  threadContextRetired = true;
}

}  // namespace uwf::windows::wmi
