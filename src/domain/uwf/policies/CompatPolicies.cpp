// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#include "domain/uwf/policies/CompatPolicies.h"

#include <algorithm>
#include <utility>
#include <vector>

#include "domain/uwf/model/OverlayType.h"
#include "domain/uwf/policies/ExclusionPolicy.h"
#include "foundation/text/Utf8.h"

namespace uwf::compat {
namespace {
bool hasActiveProtectedVolume(const UwfStateFacts& facts) noexcept {
  return facts.current.filterEnabled == true && facts.current.volumes &&
         std::ranges::any_of(*facts.current.volumes.present(), [](const auto& entry) { return entry.second.protectedVolume == true; });
}
}  // namespace

core::IndividualCommitState individualCommitState(const UwfStateFacts& state) {
  auto fullCommit = state.runtime.romDisposition.hasAny(disposition::fullCommit);
  if (fullCommit != true && state.runtime.fullCommit) fullCommit = state.runtime.fullCommit;
  const auto flags = state.current.overlayFlags.valueIfKnown(flags::readOnlyMedia);
  const auto observedFlags = state.current.overlayFlags.isUnsupported() ? core::ObservedOverlayFlags::unsupported()
                             : flags                                    ? core::ObservedOverlayFlags::observed(*flags)
                                                                        : core::ObservedOverlayFlags::unknown();
  return {state.runtime.horm, observedFlags, state.runtime.romDisposition.valueIfKnown(disposition::filterChange | disposition::horm | disposition::fullCommit),
          fullCommit, core::overlayTypeFromValue(state.current.overlayType)};
}

namespace {
template <typename Matcher>
std::optional<bool> coveredByManagementExclusions(const std::optional<std::vector<std::string>>& exclusions, const std::string_view targetPath,
                                                  Matcher&& matches) {
  if (!exclusions) return std::nullopt;
  const auto target = utf8ToUtf16(targetPath);
  if (!target) return std::nullopt;
  bool allDecoded = true;
  for (const auto& entry : *exclusions) {
    const auto pattern = utf8ToUtf16(entry);
    if (!pattern) {
      allDecoded = false;
      continue;
    }
    if (matches(*pattern, *target)) return true;
  }
  return allDecoded ? std::optional{false} : std::nullopt;
}
}  // namespace

std::optional<bool> fileManagementExcluded(const VolumeStateFacts& volume, const std::string_view path) {
  return coveredByManagementExclusions(volume.fileExclusions, path, [](const std::u16string_view pattern, const std::u16string_view target) {
    return core::fileExclusionEffects(pattern, target).managementSkipsCommit;
  });
}

std::optional<bool> registryManagementExcluded(const SessionStateFacts& session, const std::string_view key) {
  return coveredByManagementExclusions(session.registryExclusions, key, core::registryManagementSkipsCommit);
}

bool isOverlayUsageSampleUnconfirmed(const UwfStateFacts& facts, const OverlayUsage& usage) noexcept {
  // Raw getters can retain zero defaults or sample the two scalars across a
  // usage change. Known active protection and nonzero capacity make {0, 0}
  // insufficient to confirm a usage sample, and overlay information queries
  // report available=0 when Current OverlayType is unrecognized.
  if (!hasActiveProtectedVolume(facts)) return false;
  const bool emptyActiveSample =
      usage.consumptionMb == 0 && usage.availableMb == 0 && facts.current.maximumOverlaySize && *facts.current.maximumOverlaySize > 0;
  const bool unknownOverlayTypeZeroAvailable = usage.consumptionMb > 0 && usage.availableMb == 0 && facts.current.overlayType &&
                                               core::overlayTypeFromValue(*facts.current.overlayType) == core::OverlayType::Unknown;
  return emptyActiveSample || unknownOverlayTypeZeroAvailable;
}

std::optional<Request> nextOverlayUsageValidationFact(const UwfStateFacts& facts, const OverlayUsage& usage) {
  if (usage.availableMb != 0) return std::nullopt;
  if (!facts.current.filterEnabled) return GetBoolean{BooleanProperty::FilterEnabled, Session::Current};
  if (*facts.current.filterEnabled != true) return std::nullopt;
  if (!facts.current.volumes) return GetVolumes{Session::Current};
  if (!hasActiveProtectedVolume(facts)) return std::nullopt;
  if (usage.consumptionMb == 0) {
    if (!facts.current.maximumOverlaySize) return GetNumber{NumberProperty::MaximumOverlaySize, Session::Current};
  } else {
    if (!facts.current.overlayType) return GetNumber{NumberProperty::OverlayType, Session::Current};
  }
  return std::nullopt;
}

Failure unconfirmedOverlayUsageFailure() { return {ErrorKind::Unavailable, Effect::None, "The current overlay usage sample could not be confirmed", {}}; }

AllVolumeProtectionEntry projectNextVolumeProtection(const UwfStateFacts& state, const std::string& id) {
  AllVolumeProtectionEntry volume{id, volumeProtection(state.next, id), {}};
  if (!volume.nextProtected) volume.failure = Failure{ErrorKind::Unavailable, Effect::None, "The global Next volume protection is unavailable", {}};
  return volume;
}

AllVolumeProtectionObservation projectAllVolumeProtection(const UwfStateFacts& state, const bool protect) {
  AllVolumeProtectionObservation result;
  std::optional<std::vector<std::string>> scope;
  if (protect) {
    if (const auto* confirmed = knownProtectScope(state.runtime)) {
      scope = *confirmed;
    } else if (const auto* scopeError = failedProtectScope(state.runtime)) {
      const Failure unavailable{ErrorKind::Unavailable, Effect::None,
                                scopeError->message.empty() ? "The global complete volume protection scope is unavailable"
                                                            : "The global complete volume protection scope is unavailable: " + scopeError->message,
                                scopeError->diagnostics};
      result.scope = unavailable;
      result.failure = unavailable;
      return result;
    }
  } else if (state.next.volumes.complete()) {
    const auto& nextVolumes = *state.next.volumes.present();
    scope.emplace();
    scope->reserve(nextVolumes.size());
    for (const auto& [id, _] : nextVolumes) scope->push_back(id);
  }
  if (!scope) {
    const Failure unavailable{ErrorKind::Unavailable, Effect::None, "The global complete volume protection scope is unavailable", {}};
    result.scope = unavailable;
    result.failure = unavailable;
    return result;
  }
  std::vector<AllVolumeProtectionEntry> entries;
  entries.reserve(scope->size());
  for (const auto& target : *scope) {
    const auto identity = parseVolumeId(target);
    if (!identity) {
      const Failure invalid{ErrorKind::Protocol, Effect::None, "The global volume protection scope contains an invalid identity", {}};
      result.scope = invalid;
      result.failure = invalid;
      return result;
    }
    auto volume = projectNextVolumeProtection(state, *identity);
    if (volume.failure) {
      if (!result.failure)
        result.failure = volume.failure;
      else
        result.failure->diagnostics.push_back({{}, "AllVolumeProtection", 0, volume.failure->message});
    }
    entries.push_back(std::move(volume));
  }
  if (!result.failure && (!protect || !entries.empty()))
    result.value = std::ranges::all_of(entries, [protect](const auto& volume) { return volume.nextProtected == protect; });
  result.scope = std::move(entries);
  return result;
}

}  // namespace uwf::compat
