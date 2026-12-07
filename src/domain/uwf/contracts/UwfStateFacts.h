// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#pragma once

#include <cstdint>
#include <limits>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <variant>
#include <vector>

#include "domain/uwf/contracts/BackendObservations.h"
#include "domain/uwf/contracts/Requests.h"
#include "domain/uwf/model/Observed.h"

namespace uwf::compat {
struct BitFacts {
  std::uint32_t knownMask = 0;
  std::uint32_t valueBits = 0;
  [[nodiscard]] static constexpr BitFacts known(const std::uint32_t value) { return {std::numeric_limits<std::uint32_t>::max(), value}; }
  [[nodiscard]] constexpr bool valid() const { return (valueBits & ~knownMask) == 0; }
  [[nodiscard]] constexpr std::optional<std::uint32_t> completeValue() const noexcept {
    return valid() && knownMask == std::numeric_limits<std::uint32_t>::max() ? std::optional{valueBits} : std::nullopt;
  }
  [[nodiscard]] constexpr std::optional<std::uint32_t> valueIfKnown(const std::uint32_t required) const noexcept {
    return valid() && (knownMask & required) == required ? std::optional{valueBits} : std::nullopt;
  }
  [[nodiscard]] constexpr std::optional<bool> hasAny(const std::uint32_t mask) const {
    if (!valid()) return std::nullopt;
    if ((valueBits & mask) != 0) return true;
    if ((knownMask & mask) == mask) return false;
    return std::nullopt;
  }
  [[nodiscard]] constexpr std::optional<bool> equals(const std::uint32_t value) const {
    if (!valid()) return std::nullopt;
    if (((valueBits ^ value) & knownMask) != 0) return false;
    if (knownMask == std::numeric_limits<std::uint32_t>::max()) return true;
    return std::nullopt;
  }
  constexpr void setBits(const std::uint32_t mask, const bool enabled) noexcept {
    knownMask |= mask;
    valueBits = enabled ? (valueBits | mask) : (valueBits & ~mask);
  }
  constexpr void updateBits(const std::uint32_t mask, const std::uint32_t updatedValueBits) noexcept {
    knownMask |= mask;
    valueBits = (valueBits & ~mask) | (updatedValueBits & mask);
  }
  constexpr bool operator==(const BitFacts&) const = default;
};

// Mutually exclusive bitmask observation: Unknown/Observed(BitFacts) vs Unsupported vs Failed.
// Non-empty bit updates promote Unknown -> Observed(BitFacts) and are no-ops on Unsupported/Failed.
class ObservedBitFacts final {
 public:
  ObservedBitFacts() = default;

  [[nodiscard]] static ObservedBitFacts unknown() { return {}; }
  [[nodiscard]] static ObservedBitFacts known(const std::uint32_t value) { return ObservedBitFacts{Storage::observed(BitFacts::known(value))}; }
  [[nodiscard]] static ObservedBitFacts bits(const BitFacts value) { return ObservedBitFacts{Storage::observed(value)}; }
  [[nodiscard]] static ObservedBitFacts unsupported() { return ObservedBitFacts{Storage::unsupported()}; }
  [[nodiscard]] static ObservedBitFacts failed(Failure detail) { return ObservedBitFacts{Storage::failed(std::move(detail))}; }

  [[nodiscard]] bool isUnknown() const noexcept { return m_state.isUnknown(); }
  [[nodiscard]] bool hasValue() const noexcept { return m_state.hasValue(); }
  [[nodiscard]] bool isUnsupported() const noexcept { return m_state.isUnsupported(); }
  [[nodiscard]] bool isFailed() const noexcept { return m_state.isFailed(); }
  [[nodiscard]] const BitFacts* bits() const noexcept { return m_state.valuePtr(); }
  [[nodiscard]] const Failure* failure() const noexcept { return m_state.failure(); }
  [[nodiscard]] std::optional<std::uint32_t> completeValue() const noexcept { return bits() ? bits()->completeValue() : std::nullopt; }
  [[nodiscard]] std::optional<std::uint32_t> valueIfKnown(const std::uint32_t required) const noexcept {
    return bits() ? bits()->valueIfKnown(required) : std::nullopt;
  }
  [[nodiscard]] std::optional<bool> hasAny(const std::uint32_t mask) const noexcept { return bits() ? bits()->hasAny(mask) : std::nullopt; }
  [[nodiscard]] std::optional<bool> equals(const std::uint32_t value) const noexcept { return bits() ? bits()->equals(value) : std::nullopt; }
  void setKnown(const std::uint32_t value) noexcept { m_state.set(BitFacts::known(value)); }
  void setBits(const std::uint32_t mask, const bool enabled) noexcept {
    if (mask == 0) return;
    if (m_state.isUnknown()) m_state.set(BitFacts{});
    if (auto* observed = m_state.valuePtr()) observed->setBits(mask, enabled);
  }
  void updateBits(const std::uint32_t mask, const std::uint32_t updatedValueBits) noexcept {
    if (mask == 0) return;
    if (m_state.isUnknown()) m_state.set(BitFacts{});
    if (auto* observed = m_state.valuePtr()) observed->updateBits(mask, updatedValueBits);
  }
  void reset() noexcept { m_state.reset(); }

  [[nodiscard]] bool operator==(const ObservedBitFacts&) const = default;

 private:
  using Storage = core::Observed<BitFacts, Failure>;
  explicit ObservedBitFacts(Storage state) : m_state(std::move(state)) {}
  Storage m_state;
};

enum class SavedFilterState { Unknown, Absent, Disabled, Enabled };

[[nodiscard]] constexpr SavedFilterState savedFilterStateFrom(const std::optional<bool> observed) noexcept {
  if (!observed) return SavedFilterState::Absent;
  return *observed ? SavedFilterState::Enabled : SavedFilterState::Disabled;
}

// Physical protection inventory scope:
// - std::monostate: no authoritative inventory observed yet
// - std::vector<std::string>: complete confirmed scope (canonical volume GUIDs)
// - Failure: authoritative inventory attempted and failed or incomplete
using ProtectScopeState = std::variant<std::monostate, std::vector<std::string>, Failure>;

struct VolumeStateFacts {
  std::optional<bool> protectedVolume, bindByDriveLetter;
  std::optional<std::string> driveLetter;
  std::optional<std::uint32_t> swapfileMarker;
  std::optional<std::vector<std::string>> fileExclusions;
};

// Invariant-enforcing session volume inventory:
// - Unobserved: no volume inventory observed yet.
// - Complete: present map is exhaustive (absent set is always empty).
// - Partial: present map holds confirmed configured volumes; absent set holds
//   GUIDs explicitly confirmed unregistered (NotFound), strictly disjoint from present.
class VolumeInventoryState final {
 public:
  [[nodiscard]] explicit operator bool() const noexcept { return m_state.has_value(); }
  [[nodiscard]] bool observed() const noexcept { return m_state.has_value(); }
  [[nodiscard]] bool complete() const noexcept { return m_state && m_state->complete; }
  [[nodiscard]] const std::map<std::string, VolumeStateFacts>* present() const noexcept { return m_state ? &m_state->present : nullptr; }
  [[nodiscard]] const std::set<std::string>& absent() const noexcept {
    static const std::set<std::string> empty;
    return m_state ? m_state->absent : empty;
  }
  [[nodiscard]] const VolumeStateFacts* find(const std::string& volume) const {
    if (!m_state) return nullptr;
    const auto found = m_state->present.find(normalizeVolumeId(volume));
    return found == m_state->present.end() ? nullptr : &found->second;
  }
  [[nodiscard]] VolumeStateFacts* findMutable(const std::string& volume) {
    if (!m_state) return nullptr;
    const auto found = m_state->present.find(normalizeVolumeId(volume));
    return found == m_state->present.end() ? nullptr : &found->second;
  }
  [[nodiscard]] std::optional<bool> presence(const std::string& volume) const {
    if (!m_state) return std::nullopt;
    const auto id = normalizeVolumeId(volume);
    if (m_state->present.contains(id)) return true;
    if (m_state->complete || m_state->absent.contains(id)) return false;
    return std::nullopt;
  }
  [[nodiscard]] std::optional<bool> protection(const std::string& volume) const {
    if (!m_state) return std::nullopt;
    const auto id = normalizeVolumeId(volume);
    if (const auto found = m_state->present.find(id); found != m_state->present.end()) return found->second.protectedVolume;
    if (m_state->complete || m_state->absent.contains(id)) return false;
    return std::nullopt;
  }

  void reset() noexcept { m_state.reset(); }
  std::map<std::string, VolumeStateFacts>& emplace() {
    m_state = State{{}, true, {}};
    return m_state->present;
  }
  void setInventory(const VolumeInventory& inventory) {
    auto previous = m_state ? std::move(m_state->present) : std::map<std::string, VolumeStateFacts>{};
    State next;
    next.complete = inventory.complete;
    for (const auto& observed : inventory.volumes) {
      const auto id = normalizeVolumeId(observed.id);
      auto& entry = next.present[id];
      if (auto existing = previous.extract(id)) entry = std::move(existing.mapped());
      entry.protectedVolume = observed.protectedVolume;
      entry.bindByDriveLetter = observed.bindByDriveLetter;
      entry.driveLetter = observed.driveLetter;
    }
    m_state = std::move(next);
  }
  VolumeStateFacts* upsertVolumeIfObserved(const std::string& volume, const Volume& observed) {
    auto* entry = upsertIfObserved(volume);
    if (!entry) return nullptr;
    entry->protectedVolume = observed.protectedVolume;
    entry->bindByDriveLetter = observed.bindByDriveLetter;
    entry->driveLetter = observed.driveLetter;
    return entry;
  }
  VolumeStateFacts* upsertIfObserved(const std::string& volume) {
    if (!m_state) return nullptr;
    const auto id = normalizeVolumeId(volume);
    m_state->absent.erase(id);
    return &m_state->present[id];
  }
  VolumeStateFacts& upsert(const std::string& volume) {
    const auto id = normalizeVolumeId(volume);
    if (!m_state) m_state = State{{}, false, {}};
    m_state->absent.erase(id);
    return m_state->present[id];
  }
  void markAbsent(const std::string& volume) {
    if (!m_state) return;
    const auto id = normalizeVolumeId(volume);
    m_state->present.erase(id);
    if (!m_state->complete) m_state->absent.insert(id);
  }
  template <class Fn>
  void forEachPresent(Fn&& fn) {
    if (!m_state) return;
    for (auto& [id, facts] : m_state->present) fn(id, facts);
  }

 private:
  struct State {
    std::map<std::string, VolumeStateFacts> present;
    bool complete = true;
    std::set<std::string> absent;
  };
  std::optional<State> m_state;
};

struct SessionStateFacts {
  std::optional<bool> filterEnabled, servicingEnabled, persistDomainSecretKey, persistTscal;
  std::optional<std::uint32_t> overlayType, maximumOverlaySize, savedMode;
  ObservedBitFacts overlayFlags;
  VolumeInventoryState volumes;
  std::optional<std::vector<std::string>> registryExclusions;
};

[[nodiscard]] inline const VolumeStateFacts* findVolumeFacts(const SessionStateFacts& session, const std::string& volume) {
  return session.volumes.find(volume);
}

[[nodiscard]] inline std::optional<bool> volumePresence(const SessionStateFacts& session, const std::string& volume) {
  return session.volumes.presence(volume);
}

[[nodiscard]] inline std::optional<bool> volumeProtection(const SessionStateFacts& session, const std::string& volume) {
  return session.volumes.protection(volume);
}

// Shared facts describe configuration or runtime state observable by production
// readers. Private rollback headers and final native safety checks remain inside
// their entry points. Overlay usage is sampled separately by GetOverlayUsage;
// data commits do not require a configuration refresh to maintain a usage cache.
struct RuntimeStateFacts {
  std::optional<bool> horm, shutdownPending, controlDevicePresent, hiberFile, hormVolumesProtected;
  std::optional<std::vector<std::string>> hormUnprotectedVolumes;
  std::optional<bool> fullCommit, shutdownPrivilegeAvailable;
  std::optional<std::uint32_t> currentControlSet;
  BitFacts romDisposition;
  core::Observed<std::uint32_t, Failure> resetState;
  std::optional<std::uint32_t> warningThreshold, criticalThreshold, servicingStatus;
  SavedFilterState savedServicingFilter = SavedFilterState::Unknown;
  ProtectScopeState protectScope;
  // Unprotect scope is derived from the complete Next volume inventory.
};

[[nodiscard]] inline const std::vector<std::string>* knownProtectScope(const RuntimeStateFacts& runtime) noexcept {
  return std::get_if<std::vector<std::string>>(&runtime.protectScope);
}
const std::vector<std::string>* knownProtectScope(const RuntimeStateFacts&&) = delete;

[[nodiscard]] inline const Failure* failedProtectScope(const RuntimeStateFacts& runtime) noexcept { return std::get_if<Failure>(&runtime.protectScope); }
const Failure* failedProtectScope(const RuntimeStateFacts&&) = delete;

struct TargetStateFacts {
  std::optional<VolumeAdmission> volumeEligibility;
  // Actual host mount letters for this volume GUID, distinct from UWF's configured
  // drive metadata. Engaged empty vector means confirmed unmounted; nullopt is unknown.
  std::optional<std::vector<std::string>> physicalDriveLetters;
  // Aggregate paging-file validation is private to the native maintenance call,
  // rather than an independently observable property of this exact target.
  std::optional<bool> persistentFileViewReady;
};

struct FileTargetObservation {
  Request request;
  std::string volume;
  FileMaintenanceFacts target;
};

struct UwfStateFacts {
  SessionStateFacts current, next;
  RuntimeStateFacts runtime;
  // Only a completed global refresh owns this marker. Other state publishers
  // retain it so a partial observation cannot make an unhealthy snapshot ready.
  std::optional<Failure> refreshFailure;
  std::optional<bool> administrator, capturedSettingsAvailable, componentAvailable;
  std::optional<std::string> systemVolumeId;
  // Long-lived physical/backing target facts keyed by canonical volume GUIDs.
  std::map<std::string, TargetStateFacts> targets;
  // Transient per-request file observation scoped only to one file maintenance request.
  std::optional<FileTargetObservation> fileObservation;
};

// Select the matching physical mount alias for a volume when known, preferring the
// session's configured drive letter if mounted, else the first canonical mount letter.
// Returns "" when confirmed unmounted and nullopt when mount state is unknown.
[[nodiscard]] inline std::optional<std::string> resolvedPhysicalDriveLetter(const UwfStateFacts& state, const std::string& volume,
                                                                            const std::optional<std::string>& configuredLetter = std::nullopt) {
  const auto found = state.targets.find(normalizeVolumeId(volume));
  if (found == state.targets.end() || !found->second.physicalDriveLetters) return std::nullopt;
  const auto& letters = *found->second.physicalDriveLetters;
  if (letters.empty()) return std::string{};
  if (configuredLetter && !configuredLetter->empty()) {
    for (const auto& candidate : letters)
      if (candidate == *configuredLetter) return candidate;
  }
  return letters.front();
}

[[nodiscard]] inline const FileMaintenanceFacts* matchingFileObservation(const UwfStateFacts& state, const Request& request,
                                                                         const std::string& canonicalVolumeId) noexcept {
  if (!state.fileObservation) return nullptr;
  if (state.fileObservation->request != request || state.fileObservation->volume != canonicalVolumeId) return nullptr;
  return &state.fileObservation->target;
}
}  // namespace uwf::compat
