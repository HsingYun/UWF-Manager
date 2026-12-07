// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#include "application/uwf/adapters/UwfApplicationStateSource.h"

#include <atomic>
#include <chrono>
#include <stdexcept>
#include <utility>

#include "application/uwf/adapters/UwfCall.h"
#include "application/uwf/adapters/UwfReadState.h"
#include "foundation/concurrency/AtomicSnapshot.h"
#include "foundation/logging/Log.h"

namespace uwf::app {
namespace {
void checkCanceled(const std::stop_token stop) {
  if (stop.stop_requested()) throw OperationError(std::make_error_code(std::errc::operation_canceled), "Application state refresh canceled");
}

std::optional<app::UwfCapability> publishedCapability(const compat::UwfStateFacts& facts) noexcept {
  if (!facts.componentAvailable) return std::nullopt;
  return *facts.componentAvailable ? app::UwfCapability::Available : app::UwfCapability::Unavailable;
}

class SystemApplicationStateSource final : public ApplicationStateSource {
 public:
  SystemApplicationStateSource(std::shared_ptr<compat::Uwf> system, std::shared_ptr<const app::VolumeRepository> volumes, bool elevated)
      : m_system(std::move(system)), m_volumes(std::move(volumes)), m_elevated(elevated) {}
  app::UwfCapability uwfCapability() const override { return app::resolveUwfCapability(*m_system); }
  std::optional<app::UwfCapability> observedUwfCapability() const override { return publishedCapability(*m_system->stateSnapshot()); }
  ReadOperation readOperation() override { return prepareOperation(); }
  void primeStartup(const std::stop_token stop) override {
    const auto startedAt = std::chrono::steady_clock::now();
    m_cache->startupPrimed.store(false, std::memory_order_release);
    (void)prepareOperation()(stop);
    m_cache->startupPrimed.store(true, std::memory_order_release);
    const auto elapsedMs = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - startedAt).count();
    UWF_LOG_I("uwf") << "startup state prewarm completed: elapsedMs=" << elapsedMs;
  }
  ReadOperation publishedOperation() override {
    return [system = m_system, cache = m_cache, elevated = m_elevated](const std::stop_token stop) {
      checkCanceled(stop);
      const auto publication = system->stateSnapshot();
      const auto& facts = *publication;
      const auto previous = cache->snapshot.load();
      const auto capability =
          publishedCapability(facts).value_or(previous && !previous->snapshot.uwfAvailable ? app::UwfCapability::Unavailable : app::UwfCapability::Available);
      if (capability == app::UwfCapability::Available && facts.refreshFailure) throwUwfOperationError(compat::Error(*facts.refreshFailure));
      if (!previous) throw OperationError(std::make_error_code(std::errc::not_connected), "Application state has not been refreshed");
      auto result = *previous;
      const compat::OverlayUsage usage{result.snapshot.runtime.currentConsumptionMb, result.snapshot.runtime.availableSpaceMb};
      result.snapshot = app::publishedUwfSnapshot(facts, capability, elevated, usage);
      result.overlayPolicy = app::publishedOverlayPolicy(facts);
      result.overlayUsageSampled = false;
      result.overlayUsageError.reset();
      return result;
    };
  }

 private:
  struct PublishedState {
    foundation::AtomicSnapshot<ApplicationState> snapshot;
    std::atomic_bool startupPrimed{false};
  };
  ReadOperation prepareOperation() const {
    return [system = m_system, volumes = m_volumes, cache = m_cache, elevated = m_elevated](const std::stop_token stop) {
      return compat::synchronizedUwf(*system, [&] {
        checkCanceled(stop);
        if (cache->startupPrimed.exchange(false, std::memory_order_acq_rel)) {
          const auto published = system->stateSnapshot();
          const auto cached = cache->snapshot.load();
          if (cached) {
            const auto capability =
                publishedCapability(*published).value_or(cached->snapshot.uwfAvailable ? app::UwfCapability::Available : app::UwfCapability::Unavailable);
            if (!(capability == app::UwfCapability::Available && published->refreshFailure)) {
              auto state = *cached;
              const compat::OverlayUsage usage{state.snapshot.runtime.currentConsumptionMb, state.snapshot.runtime.availableSpaceMb};
              state.snapshot = app::publishedUwfSnapshot(*published, capability, elevated, usage);
              state.overlayPolicy = app::publishedOverlayPolicy(*published);
              state.overlayUsageSampled = cached->overlayUsageSampled;
              state.overlayUsageError = cached->overlayUsageError;
              state.servedFromStartupCache = false;
              cache->snapshot.store(std::make_shared<const ApplicationState>(state));
              state.servedFromStartupCache = true;
              return state;
            }
          }
        }
        auto physical = volumes->read(stop);
        checkCanceled(stop);
        auto effectiveCapability = app::resolveUwfCapability(*system, true);
        auto facts = system->state();
        facts.administrator = elevated;
        if (effectiveCapability != app::UwfCapability::Available) {
          facts.componentAvailable = false;
          app::publishUwfPhysicalState(facts, physical);
        }
        system->updateState(std::move(facts));
        if (effectiveCapability == app::UwfCapability::Available) {
          const auto refreshed = app::refreshUwfStateWithPhysicalInventory(*system, physical, {stop});
          if (refreshed.failure) {
            // When startup probing was inconclusive (e.g. CSP transport present
            // on Windows without the UWF optional feature installed), only the
            // root FilterEnabled observation establishes host absence via
            // componentAvailable == false. Never re-classify batch failures
            // (such as unsupported GetVolumes after FilterEnabled succeeded).
            if (system->stateSnapshot()->componentAvailable == false) {
              effectiveCapability = app::UwfCapability::Unavailable;
              auto updated = system->state();
              app::publishUwfPhysicalState(updated, physical);
              system->updateState(std::move(updated));
            } else {
              throwUwfOperationError(compat::Error(*refreshed.failure, refreshed.attempts));
            }
          }
        }
        checkCanceled(stop);
        const auto published = system->stateSnapshot();
        compat::OverlayUsage usage{};
        bool usageSampled = true;
        std::optional<std::string> usageError;
        if (effectiveCapability == app::UwfCapability::Available && published->current.filterEnabled == true) {
          try {
            usage = app::callUwf(*system, compat::GetOverlayUsage{}, {stop, published.get()});
          } catch (const OperationError& error) {
            if (stop.stop_requested() || error.failureKind() == OperationFailureKind::Canceled) throw;
            usageSampled = false;
            usageError = error.what();
            UWF_LOG_W("uwf") << "overlay usage sampling failed during state refresh: error=" << *usageError;
          } catch (const std::exception& error) {
            if (stop.stop_requested()) throw;
            usageSampled = false;
            usageError = error.what();
            UWF_LOG_W("uwf") << "overlay usage sampling failed during state refresh: error=" << *usageError;
          } catch (...) {
            if (stop.stop_requested()) throw;
            usageSampled = false;
            usageError = "unknown overlay usage read failure";
            UWF_LOG_W("uwf") << "overlay usage sampling failed during state refresh: error=" << *usageError;
          }
          if (!usageSampled) {
            if (const auto previous = cache->snapshot.load(); previous && previous->snapshot.uwfAvailable && previous->snapshot.current.filter.enabled) {
              usage.consumptionMb = previous->snapshot.runtime.currentConsumptionMb;
              usage.availableMb = previous->snapshot.runtime.availableSpaceMb;
            }
          }
        }
        checkCanceled(stop);
        auto state = ApplicationState{std::move(physical), app::publishedUwfSnapshot(*published, effectiveCapability, elevated, usage),
                                      app::publishedOverlayPolicy(*published), usageSampled, std::move(usageError)};
        cache->snapshot.store(std::make_shared<const ApplicationState>(state));
        return state;
      });
    };
  }

  std::shared_ptr<compat::Uwf> m_system;
  std::shared_ptr<const app::VolumeRepository> m_volumes;
  bool m_elevated;
  std::shared_ptr<PublishedState> m_cache = std::make_shared<PublishedState>();
};

}  // namespace
std::unique_ptr<ApplicationStateSource> uwfApplicationStateSource(std::shared_ptr<compat::Uwf> system, std::shared_ptr<const VolumeRepository> volumes,
                                                                  bool elevated) {
  if (!system || !volumes) throw std::invalid_argument("Application state requires UWF and volume sources");
  return std::make_unique<SystemApplicationStateSource>(std::move(system), std::move(volumes), elevated);
}
}  // namespace uwf::app
