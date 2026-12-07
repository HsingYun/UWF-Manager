// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#pragma once

#include <algorithm>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "application/uwf/UwfRequestPrecheck.h"
#include "application/uwf/UwfStateUpdates.h"
#include "domain/uwf/model/OverlayType.h"
#include "domain/uwf/solvers/UwfFailureSolver.h"
#include "simulation/app/SimulatedUwf.h"
#include "simulation/uwf/FakeUwfBackend.h"

namespace uwf::test::state_consistency {
using namespace uwf::compat;
using Fake = uwf::simulation::FakeUwfBackend;
inline constexpr auto volumeC = "11111111-2222-3333-4444-555555555555";
inline constexpr auto volumeD = "66666666-7777-8888-9999-aaaaaaaaaaaa";

inline Fake::State initialState() {
  Fake::State state;
  state.current.overlayType = static_cast<std::uint32_t>(core::OverlayType::Disk);
  state.current.maximumOverlaySize = 4096;
  state.current.warningThreshold = 400;
  state.current.criticalThreshold = 700;
  state.current.overlayFlags = 0x80000002u;
  state.current.volumes.emplace(volumeC, Fake::VolumeConfiguration{.volume = {volumeC, "C:", true, false, false}, .fileExclusions = {"\\Existing"}});
  state.current.volumes.emplace(volumeD, Fake::VolumeConfiguration{.volume = {volumeD, "D:", false, true, false}, .fileExclusions = {"\\Other"}});
  state.current.registryExclusions = {"HKEY_LOCAL_MACHINE\\SOFTWARE\\Existing"};
  state.next = state.current;
  state.runtime.host.systemVolumeId = volumeC;
  state.runtime.host.controlDevicePresent = true;
  state.runtime.host.physicalVolumes = {{volumeC, {true, true}}, {volumeD, {true, true}}};
  state.runtime.host.fileMaintenancePrefixes = {{volumeC, "C:"}, {volumeD, "D:"}};
  return state;
}

inline UwfStateFacts observedFacts(const Fake& backend) {
  Fake machine(backend.snapshot());
  UwfStateFacts facts;
  if (auto read = simulation::readSimulatedUwfState(machine, machine, facts); read.failure) throw Error(*read.failure);
  return facts;
}

class Comparison {
 public:
  std::string difference;
  void fact(const std::optional<std::vector<std::string>>& actual, const std::optional<std::vector<std::string>>& expected, const std::string& name) {
    if (!difference.empty() || !expected) return;
    if (!actual) {
      difference = name;
      return;
    }
    // These collections describe membership, with duplicate entries and original
    // spelling preserved. Getter ordering is tested by CollectionContractTests.
    auto actualEntries = *actual;
    auto expectedEntries = *expected;
    std::ranges::sort(actualEntries);
    std::ranges::sort(expectedEntries);
    if (actualEntries != expectedEntries) difference = name;
  }
  template <class T>
  void fact(const std::optional<T>& actual, const std::optional<T>& expected, const std::string& name) {
    if (difference.empty() && expected && actual != expected) difference = name;
  }
  void bits(const BitFacts& actual, const BitFacts& expected, const std::string& name) {
    if (difference.empty() && (!actual.valid() || (actual.knownMask & expected.knownMask) != expected.knownMask ||
                               ((actual.valueBits ^ expected.valueBits) & expected.knownMask) != 0))
      difference = name;
  }
  void session(const SessionStateFacts& actual, const SessionStateFacts& expected, const std::string& prefix) {
    fact(actual.filterEnabled, expected.filterEnabled, prefix + ".filterEnabled");
    fact(actual.servicingEnabled, expected.servicingEnabled, prefix + ".servicingEnabled");
    fact(actual.persistDomainSecretKey, expected.persistDomainSecretKey, prefix + ".persistDomainSecretKey");
    fact(actual.persistTscal, expected.persistTscal, prefix + ".persistTscal");
    fact(actual.overlayType, expected.overlayType, prefix + ".overlayType");
    fact(actual.maximumOverlaySize, expected.maximumOverlaySize, prefix + ".maximumOverlaySize");
    fact(actual.savedMode, expected.savedMode, prefix + ".savedMode");
    fact(actual.registryExclusions, expected.registryExclusions, prefix + ".registryExclusions");
    if (const auto* expectedBits = expected.overlayFlags.bits()) {
      if (const auto* actualBits = actual.overlayFlags.bits())
        bits(*actualBits, *expectedBits, prefix + ".overlayFlags");
      else if (difference.empty() && expectedBits->knownMask != 0)
        difference = prefix + ".overlayFlags";
    }
    if (difference.empty() && expected.volumes && !actual.volumes) difference = prefix + ".volumes";
    if (!expected.volumes || !actual.volumes) return;
    for (const auto& [id, volume] : *expected.volumes.present()) {
      const auto* found = actual.volumes.find(id);
      if (!found) {
        if (difference.empty()) difference = prefix + ".volumes[" + id + "]";
        continue;
      }
      const auto name = prefix + ".volumes[" + id + "]";
      fact(found->protectedVolume, volume.protectedVolume, name + ".protectedVolume");
      fact(found->bindByDriveLetter, volume.bindByDriveLetter, name + ".bindByDriveLetter");
      fact(found->driveLetter, volume.driveLetter, name + ".driveLetter");
      fact(found->swapfileMarker, volume.swapfileMarker, name + ".swapfileMarker");
      fact(found->fileExclusions, volume.fileExclusions, name + ".fileExclusions");
    }
    for (const auto& entry : *actual.volumes.present()) {
      if (difference.empty() && !expected.volumes.find(entry.first)) difference = prefix + ".unexpectedVolume[" + entry.first + "]";
    }
  }
  void state(const UwfStateFacts& actual, const UwfStateFacts& expected) {
    session(actual.current, expected.current, "Current");
    session(actual.next, expected.next, "Next");
    fact(actual.administrator, expected.administrator, "administrator");
    fact(actual.systemVolumeId, expected.systemVolumeId, "systemVolumeId");
    fact(actual.capturedSettingsAvailable, expected.capturedSettingsAvailable, "capturedSettingsAvailable");
#define COMPARE_RUNTIME(field) fact(actual.runtime.field, expected.runtime.field, "Runtime." #field)
    COMPARE_RUNTIME(horm);
    COMPARE_RUNTIME(shutdownPending);
    COMPARE_RUNTIME(controlDevicePresent);
    COMPARE_RUNTIME(hiberFile);
    COMPARE_RUNTIME(hormVolumesProtected);
    COMPARE_RUNTIME(fullCommit);
    COMPARE_RUNTIME(shutdownPrivilegeAvailable);
    COMPARE_RUNTIME(currentControlSet);
    fact(actual.runtime.resetState.observedValue(), expected.runtime.resetState.observedValue(), "Runtime.resetState");
    COMPARE_RUNTIME(warningThreshold);
    COMPARE_RUNTIME(criticalThreshold);
    COMPARE_RUNTIME(servicingStatus);
#undef COMPARE_RUNTIME
    if (expected.runtime.savedServicingFilter != SavedFilterState::Unknown &&
        actual.runtime.savedServicingFilter != expected.runtime.savedServicingFilter && difference.empty())
      difference = "Runtime.savedServicingFilter";
    if (const auto* expectedScope = knownProtectScope(expected.runtime)) {
      const auto* actualScope = knownProtectScope(actual.runtime);
      fact(actualScope ? std::optional{*actualScope} : std::nullopt, std::optional{*expectedScope}, "Runtime.protectScope");
    }
    bits(actual.runtime.romDisposition, expected.runtime.romDisposition, "Runtime.romDisposition");
    for (const auto& [id, target] : expected.targets) {
      if (!target.volumeEligibility && !target.physicalDriveLetters) continue;
      const auto found = actual.targets.find(id);
      if (found == actual.targets.end()) {
        if (difference.empty()) difference = "physicalTarget[" + id + "]";
      } else {
        fact(found->second.volumeEligibility, target.volumeEligibility, "physicalTarget[" + id + "].eligibility");
        fact(found->second.physicalDriveLetters, target.physicalDriveLetters, "physicalTarget[" + id + "].physicalDriveLetters");
      }
    }
  }
};

struct RefreshCount {
  int value = 0;
};
struct Fixture {
  std::shared_ptr<Fake> native;
  std::shared_ptr<RefreshCount> refreshes = std::make_shared<RefreshCount>();
  app::PrecheckedUwf system;
  explicit Fixture(Fake::State initial)
      : native(std::make_shared<Fake>(std::move(initial))),
        system(native, &compat::inferUwfRequestFailure,
               [backend = native, count = refreshes](const UwfTransport& source, UwfStateFacts& state, const Context& context) {
                 ++count->value;
                 return simulation::readSimulatedUwfState(*backend, source, state, context);
               }) {
    if (auto read = system.refreshState(); read.failure) throw Error(*read.failure);
    refreshes->value = 0;
    native->clearTrace();
    native->clearPrimitiveRequests();
  }
  std::string difference() const {
    Comparison comparison;
    comparison.state(system.state(), observedFacts(*native));
    return comparison.difference;
  }
  std::vector<Request> writes() const {
    std::vector<Request> requests;
    for (const auto& entry : native->trace())
      if (isWrite(entry.request)) requests.push_back(entry.request);
    return requests;
  }
};
}  // namespace uwf::test::state_consistency
