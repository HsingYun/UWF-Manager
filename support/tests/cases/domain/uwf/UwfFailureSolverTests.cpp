// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#include <QTest>
#include <algorithm>
#include <array>
#include <cstdint>
#include <limits>
#include <optional>
#include <set>
#include <string>
#include <type_traits>
#include <vector>

#include "domain/uwf/solvers/UwfFailureSolver.h"
#include "support/uwf/CapturedSolverOracle.h"
#include "support/uwf/UwfOperationCatalog.h"

namespace {
using namespace uwf::compat;
using namespace uwf::test::solver_catalog;
namespace oracle = uwf::test::solver_oracle;
constexpr std::array<std::optional<bool>, 3> truth{std::nullopt, false, true};
std::optional<bool> boolean(std::size_t state) { return truth[state]; }
bool rejects(const Request& request, const UwfStateFacts& facts) { return std::holds_alternative<Reject>(solveUwfRequest(request, facts).decision); }
UwfStateFacts hormFacts() {
  UwfStateFacts state;
  state.administrator = true;
  state.runtime.horm = false;
  state.current.filterEnabled = true;
  state.current.overlayType = 0;
  state.current.overlayFlags = ObservedBitFacts::known(4);
  state.runtime.romDisposition = BitFacts::known(0);
  state.runtime.controlDevicePresent = true;
  state.runtime.hiberFile = true;
  state.runtime.hormVolumesProtected = true;
  return state;
}
struct Projection {
  bool witnessed = false, accepted = false;
};
template <std::size_t N>
Projection project(const BitFacts& partial, const std::array<std::uint32_t, N>& words, const std::array<char, N>& table) {
  Projection result;
  for (std::size_t i = 0; i < N; ++i)
    if (oracle::compatible(partial, words[i])) {
      result.witnessed = true;
      result.accepted = result.accepted || table[i] == 'A';
    }
  return result;
}
Projection combined(const BitFacts& flags, const BitFacts& disposition, const std::array<char, 16>& romTable) {
  Projection result;
  for (std::size_t f = 0; f < oracle::flags.size(); ++f)
    if (oracle::compatible(flags, oracle::flags[f]))
      for (std::size_t d = 0; d < oracle::dispositions.size(); ++d)
        if (oracle::compatible(disposition, oracle::dispositions[d])) {
          result.witnessed = true;
          result.accepted = result.accepted || (oracle::loadedRom[f] == 'N' || romTable[d] == 'A');
        }
  return result;
}
bool hasAccepted(const std::optional<bool>& observed, const std::array<char, 2>& table) {
  for (const auto value : oracle::completions(observed))
    if (table[value ? 1 : 0] == 'A') return true;
  return false;
}
// Literal complete-path classification from CLI authorization and HORM's
// same-state branches. E=actual enable; D=actual disable; A=legal no-op.
// HORM changes require an available control device before same-value checks,
// so controlDevicePresent is required on every branch.
constexpr std::array<std::array<char, 4>, 2> hormEntry{{{{'R', 'R', 'A', 'D'}}, {{'R', 'R', 'E', 'A'}}}};
bool hormHasSuccessfulCompletion(bool requested, const UwfStateFacts& state) {
  constexpr std::array<char, 2> necessaryTrue{'R', 'A'};
  constexpr std::array<char, 3> types{'A', 'R', 'R'};
  if (!hasAccepted(state.runtime.controlDevicePresent, necessaryTrue)) return false;
  bool typeCanSucceed = !state.current.overlayType;
  if (state.current.overlayType) typeCanSucceed = *state.current.overlayType < types.size() && types[*state.current.overlayType] == 'A';
  for (const auto admin : oracle::completions(state.administrator))
    for (const auto before : oracle::completions(state.runtime.horm)) {
      const std::size_t stateIndex = (admin ? 2u : 0u) + (before ? 1u : 0u);
      const auto path = hormEntry[requested ? 1u : 0u][stateIndex];
      if (path == 'A') return true;
      if (path == 'D') return true;
      if (path == 'E' && typeCanSucceed && hasAccepted(state.current.filterEnabled, necessaryTrue) &&
          hasAccepted(state.runtime.hiberFile, necessaryTrue) && hasAccepted(state.runtime.hormVolumesProtected, necessaryTrue))
        return true;
    }
  return false;
}
}  // namespace
class UwfFailureSolverTests final : public QObject {
  Q_OBJECT
 private slots:
  void romConfigurationFailuresRequireCurrentProtectedSystemFacts() {
    auto facts = hormFacts();
    facts.systemVolumeId = oracle::volume;
    auto& current = facts.current.volumes.emplace()[oracle::volume];
    current.protectedVolume = true;
    const Request ordinary = SetBoolean{BooleanProperty::PersistDomainSecretKey, true};
    const Request threshold = SetNumber{NumberProperty::WarningThreshold, 128};
    const auto onlyModeRejects = [&](const Request& request) {
      const auto evaluation = solveUwfRequest(request, facts);
      const auto* failure = std::get_if<Reject>(&evaluation.decision);
      return failure && failure->rule == RuleId::RomConfigurationNotPersistent;
    };
    QVERIFY(onlyModeRejects(ordinary));
    QVERIFY(onlyModeRejects(threshold));
    QVERIFY(onlyModeRejects(ProtectAll{}));
    QVERIFY(onlyModeRejects(UnprotectAll{}));
    facts.next.filterEnabled = false;
    facts.next.overlayFlags = ObservedBitFacts::known(0);
    facts.next.overlayType = 1;
    QVERIFY(onlyModeRejects(ordinary));
    current.protectedVolume = false;
    QVERIFY(!rejects(ordinary, facts));
    QVERIFY(!rejects(threshold, facts));
    current.protectedVolume = true;
    facts.current.filterEnabled = false;
    QVERIFY(!rejects(ordinary, facts));
    facts.current.filterEnabled = true;
    facts.runtime.romDisposition = BitFacts::known(3);
    QVERIFY(!rejects(ordinary, facts));
    QVERIFY(!rejects(threshold, facts));
    facts.runtime.romDisposition = BitFacts::known(4);
    facts.runtime.fullCommit = true;
    QVERIFY(!rejects(ordinary, facts));
    QVERIFY(!rejects(threshold, facts));
    facts.runtime.romDisposition = BitFacts::known(0);
    facts.runtime.fullCommit = false;
    facts.current.volumes.reset();
    QVERIFY(!rejects(ordinary, facts));
    facts.current.volumes.emplace()[oracle::volume].protectedVolume = std::nullopt;
    QVERIFY(!rejects(ordinary, facts));
    facts.current.volumes.findMutable(oracle::volume)->protectedVolume = true;
    facts.systemVolumeId = std::nullopt;
    QVERIFY(!rejects(ordinary, facts));
    facts.systemVolumeId = oracle::volume;
    facts.runtime.romDisposition = {};
    QVERIFY(!rejects(ordinary, facts));
    facts.runtime.romDisposition = BitFacts::known(0);
    facts.current.overlayFlags = {};
    QVERIFY(!rejects(ordinary, facts));
  }
  void filterAndHormTransitionsRetainTheirDedicatedRomPersistencePaths() {
    auto facts = hormFacts();
    facts.systemVolumeId = oracle::volume;
    facts.current.volumes.emplace()[oracle::volume].protectedVolume = true;
    facts.next.filterEnabled = true;
    QVERIFY(!rejects(SetBoolean{BooleanProperty::FilterEnabled, false}, facts));
    QVERIFY(!rejects(SetBoolean{BooleanProperty::HormEnabled, true}, facts));
    facts.runtime.horm = true;
    facts.runtime.romDisposition = BitFacts::known(2);
    QVERIFY(!rejects(SetBoolean{BooleanProperty::HormEnabled, false}, facts));
  }
  void allCapabilitySlotsWithNoFacts_data() {
    QTest::addColumn<int>("index");
    const auto entries = oracle::capabilitySlots();
    QCOMPARE(entries.size(), std::size_t{67});
    for (std::size_t i = 0; i < entries.size(); ++i) QTest::newRow(entries[i].id) << static_cast<int>(i);
  }
  void allCapabilitySlotsWithNoFacts() {
    QFETCH(int, index);
    const auto slot = oracle::capabilitySlots().at(static_cast<std::size_t>(index));
    const auto evaluated = solveUwfRequest(slot.request, {});
    QCOMPARE(std::holds_alternative<Reject>(evaluated.decision), slot.rejectWithNoFacts);
    QVERIFY(evaluated.arguments == slot.request);
    const auto identity = operationSlot(slot.request);
    QVERIFY(identity);
    const auto catalog = operationCatalog();
    const auto found = std::ranges::find_if(catalog, [&](const auto& entry) { return entry.slot == *identity; });
    QVERIFY(found != catalog.end());
    QCOMPARE(found->name, std::string_view(slot.id));
  }
  void exactSessionInventoryAndStaticInvalidity() {
    std::size_t signatures = 0, invalid = 0;
    std::set<OperationSlot> entries;
    for (const auto& slot : oracle::capabilitySlots()) {
      auto request = slot.request;
      const auto identity = operationSlot(request);
      QVERIFY(identity);
      entries.insert(*identity);
      std::visit(
          [&](auto& operation) {
            if constexpr (requires { operation.session; }) {
              for (const auto session : {Session::Current, Session::Next}) {
                operation.session = session;
                QCOMPARE(rejects(request, {}), slot.rejectWithNoFacts);
                ++signatures;
              }
              operation.session = static_cast<Session>(99);
              QVERIFY(rejects(request, {}));
              ++invalid;
            } else
              ++signatures;
          },
          request);
    }
    QCOMPARE(entries.size(), std::size_t{67});
    QCOMPARE(signatures, std::size_t{91});
    QCOMPARE(invalid, std::size_t{24});
  }
  void stateInventorySeparatesFactsAndFutureResults() {
    const auto axes = stateAxisCatalog();
    QCOMPARE(axes.size(), std::size_t{89});
    std::set<StateAxis> names;
    for (const auto& axis : axes) {
      QVERIFY(names.insert(axis.axis).second);
      QVERIFY(!axis.name.empty());
      QVERIFY(!axis.boundary.empty());
    }
    const std::array<StateAxis, 11> notFacts{StateAxis::ProviderTransport,       StateAxis::ResponseShape,        StateAxis::MutationStage,
                                             StateAxis::ProviderWriteEffect,     StateAxis::UpdateOutcome,        StateAxis::Concurrency,
                                             StateAxis::FullCommitFilterOutcome, StateAxis::DiagnosticCandidates, StateAxis::DiagnosticClusterSize,
                                             StateAxis::DiagnosticReportProfile, StateAxis::ProviderPrerequisites};
    for (const auto name : notFacts) {
      const auto found = std::ranges::find_if(axes, [name](const auto& axis) { return axis.axis == name; });
      QVERIFY(found != axes.end());
      QVERIFY(found->nature != AxisNature::ObservedFact);
      QVERIFY(found->nature != AxisNature::DerivedView);
    }
    for (const auto name : {StateAxis::ShutdownPending, StateAxis::FileSystem, StateAxis::VolumeBytes, StateAxis::AvailableBytes}) {
      const auto found = std::ranges::find_if(axes, [name](const auto& axis) { return axis.axis == name; });
      QVERIFY(found != axes.end());
      QCOMPARE(found->nature, AxisNature::ObservedFact);
    }
  }
  void flagsPartialMasksRespectExactHormRequirement() {
    const Request request = SetBoolean{BooleanProperty::HormEnabled, true};
    const auto masks = oracle::partialFlags();
    QCOMPARE(masks.size(), std::size_t{486});
    std::size_t witnesses = 0;
    for (std::size_t index = 0; index < masks.size(); ++index) {
      const auto expected = project(masks[index], oracle::flags, oracle::hormFlags);
      QVERIFY(expected.witnessed);
      auto state = hormFacts();
      state.current.overlayFlags = ObservedBitFacts::bits(masks[index]);
      if (rejects(request, state) == expected.accepted)
        QFAIL(qPrintable(
            QStringLiteral("HORM flags partial oracle mismatch at %1 mask=%2 value=%3").arg(index).arg(masks[index].knownMask).arg(masks[index].valueBits)));
      ++witnesses;
      if (!expected.accepted)
        for (const auto word : oracle::flags)
          if (oracle::compatible(masks[index], word)) {
            state.current.overlayFlags = ObservedBitFacts::known(word);
            QVERIFY(rejects(request, state));
          }
    }
    QCOMPARE(witnesses, std::size_t{486});
  }
  void dispositionPartialMasksRespectHormIdleRequirement() {
    constexpr std::array<char, 16> idle{'A', 'R', 'R', 'R', 'R', 'R', 'R', 'R', 'R', 'R', 'R', 'R', 'R', 'R', 'R', 'R'};
    const Request request = SetBoolean{BooleanProperty::HormEnabled, true};
    auto committed = hormFacts();
    committed.runtime.romDisposition = {};
    committed.runtime.fullCommit = true;
    const auto decision = solveUwfRequest(request, committed).decision;
    QVERIFY(std::holds_alternative<Reject>(decision));
    QCOMPARE(std::get<Reject>(decision).rule, RuleId::HormDispositionConflict);
    const auto masks = oracle::partialDispositions();
    QCOMPARE(masks.size(), std::size_t{162});
    for (std::size_t index = 0; index < masks.size(); ++index) {
      const auto expected = project(masks[index], oracle::dispositions, idle);
      QVERIFY(expected.witnessed);
      auto state = hormFacts();
      state.runtime.romDisposition = masks[index];
      if (rejects(request, state) == expected.accepted) QFAIL(qPrintable(QStringLiteral("HORM disposition partial oracle mismatch at %1").arg(index)));
    }
  }
  void fullCommitPartialProductHasIndependentUniversalOracle() {
    const auto flags = oracle::bitInformationClasses(256);
    const auto dispositions = oracle::bitInformationClasses(8);
    const Request request = SetBoolean{BooleanProperty::OverlayCommit, true};
    constexpr std::array<bool, 3> canBeTrue{true, false, true};
    std::size_t checked = 0;
    for (std::size_t f = 0; f < flags.size(); ++f)
      for (std::size_t d = 0; d < dispositions.size(); ++d) {
        const auto branch = combined(flags[f].representative, dispositions[d].representative, oracle::fullCommitRom);
        QVERIFY(branch.witnessed);
        const bool canAlreadyBeCommitted = dispositions[d].representative.hasAny(disposition::fullCommit) != false;
        for (std::size_t filter = 0; filter < 3; ++filter)
          for (std::size_t control = 0; control < 3; ++control) {
            auto state = hormFacts();
            state.current.overlayFlags = ObservedBitFacts::bits(flags[f].representative);
            state.runtime.romDisposition = dispositions[d].representative;
            state.current.filterEnabled = boolean(filter);
            state.runtime.controlDevicePresent = boolean(control);
            const bool expectedReject = !(branch.accepted && canBeTrue[filter] && (canBeTrue[control] || canAlreadyBeCommitted));
            if (rejects(request, state) != expectedReject)
              QFAIL(qPrintable(
                  QStringLiteral("FullCommit partial oracle mismatch flags=%1 disposition=%2 filter=%3 control=%4").arg(f).arg(d).arg(filter).arg(control)));
            ++checked;
          }
      }
    QCOMPARE(checked, std::size_t{60516});
  }
  void filterPartialProductPreservesPossibleNoOp() {
    const auto flags = oracle::bitInformationClasses(256);
    const auto dispositions = oracle::bitInformationClasses(8);
    const Request request = SetBoolean{BooleanProperty::FilterEnabled, true};
    constexpr std::array<bool, 3> canBeOffline{true, true, false};
    constexpr std::array<bool, 3> canMatchNext{true, false, true};
    std::size_t checked = 0;
    for (std::size_t f = 0; f < flags.size(); ++f)
      for (std::size_t d = 0; d < dispositions.size(); ++d) {
        const auto branch = combined(flags[f].representative, dispositions[d].representative, oracle::filterRom);
        QVERIFY(branch.witnessed);
        for (std::size_t current = 0; current < 3; ++current)
          for (std::size_t next = 0; next < 3; ++next) {
            auto state = hormFacts();
            state.runtime.horm = false;
            state.current.overlayFlags = ObservedBitFacts::bits(flags[f].representative);
            state.runtime.romDisposition = dispositions[d].representative;
            state.current.filterEnabled = boolean(current);
            state.next.filterEnabled = boolean(next);
            state.next.overlayType = 0;
            const bool expectedReject = !(canMatchNext[next] || canBeOffline[current] || branch.accepted);
            if (rejects(request, state) != expectedReject)
              QFAIL(
                  qPrintable(QStringLiteral("Filter partial oracle mismatch flags=%1 disposition=%2 current=%3 next=%4").arg(f).arg(d).arg(current).arg(next)));
            ++checked;
          }
      }
    QCOMPARE(checked, std::size_t{60516});
  }
  void hormEntryBranchesAndUnknownsHaveIndependentOracle() {
    constexpr std::array<std::optional<std::uint32_t>, 4> types{std::nullopt, 0, 1, 2};
    std::size_t checked = 0;
    for (const bool requested : {false, true})
      for (std::size_t before = 0; before < 3; ++before)
        for (std::size_t admin = 0; admin < 3; ++admin)
          for (std::size_t filter = 0; filter < 3; ++filter)
            for (std::size_t control = 0; control < 3; ++control)
              for (std::size_t hiber = 0; hiber < 3; ++hiber)
                for (std::size_t volumes = 0; volumes < 3; ++volumes)
                  for (std::size_t type = 0; type < 4; ++type) {
                    auto state = hormFacts();
                    state.runtime.horm = boolean(before);
                    state.administrator = boolean(admin);
                    state.current.filterEnabled = boolean(filter);
                    state.runtime.controlDevicePresent = boolean(control);
                    state.runtime.hiberFile = boolean(hiber);
                    state.runtime.hormVolumesProtected = boolean(volumes);
                    state.current.overlayType = types[type];
                    const bool expectedReject = !hormHasSuccessfulCompletion(requested, state);
                    if (rejects(SetBoolean{BooleanProperty::HormEnabled, requested}, state) != expectedReject)
                      QFAIL(qPrintable(
                          QStringLiteral("HORM branch oracle mismatch requested=%1 before=%2 admin=%3 filter=%4 control=%5 hiber=%6 volumes=%7 type=%8")
                              .arg(requested)
                              .arg(before)
                              .arg(admin)
                              .arg(filter)
                              .arg(control)
                              .arg(hiber)
                              .arg(volumes)
                              .arg(type)));
                    ++checked;
                  }
    QCOMPARE(checked, std::size_t{5832});
  }
  void independentRejectionSurvivesUnknownAndInvalidMask() {
    const Request request = SetNumber{NumberProperty::OverlayType, 0};
    UwfStateFacts state;
    state.current.filterEnabled = true;
    state.administrator = std::nullopt;
    state.runtime.horm = std::nullopt;
    state.next.maximumOverlaySize = std::nullopt;
    state.current.overlayFlags = ObservedBitFacts::bits({0, 4});
    QVERIFY(rejects(request, state));
    state = hormFacts();
    state.current.overlayFlags = ObservedBitFacts::bits({0, 256});
    QVERIFY(!rejects(SetBoolean{BooleanProperty::HormEnabled, true}, state));
    state.current.filterEnabled = false;
    QVERIFY(rejects(SetBoolean{BooleanProperty::HormEnabled, true}, state));
  }
  void opaqueBitRenamingCannotHideRequiredFacts() {
    for (unsigned bit = 3; bit < 32; ++bit) {
      auto state = hormFacts();
      state.current.overlayFlags = ObservedBitFacts::known(4 | (std::uint32_t{1} << bit));
      QVERIFY(rejects(SetBoolean{BooleanProperty::HormEnabled, true}, state));
      state.current.overlayFlags = ObservedBitFacts::known(4);
      state.runtime.romDisposition = {4 | (std::uint32_t{1} << bit), std::uint32_t{1} << bit};
      QVERIFY(rejects(SetBoolean{BooleanProperty::OverlayCommit, true}, state));
      state.runtime.romDisposition = {std::uint32_t{1} << bit, std::uint32_t{1} << bit};
      QVERIFY(!rejects(SetBoolean{BooleanProperty::OverlayCommit, true}, state));
    }
  }
  void exactTargetFactsNeverLeakAcrossRequests() {
    const Request file = CommitFile{oracle::volume, "\\selected"};
    UwfStateFacts state;
    state.fileObservation = FileTargetObservation{CommitFile{oracle::volume, "\\other"}, oracle::volume, {10, FileMaintenanceKind::Missing, false}};
    QVERIFY(!rejects(file, state));
    state.fileObservation->request = file;
    QVERIFY(rejects(file, state));
    state = {};
    state.current.volumes.emplace()[oracle::volume];
    QVERIFY(!rejects(GetVolumeProperty{oracle::volume, VolumeProperty::Protected}, state));
    QVERIFY(!rejects(GetVolume{oracle::volume}, state));
    state.current.volumes.markAbsent(oracle::volume);
    QVERIFY(rejects(GetVolumeProperty{oracle::volume, VolumeProperty::Protected}, state));
    QVERIFY(rejects(GetVolume{oracle::volume}, state));
  }

  void weightedBitClassesCoverTheCompleteRepresentationDomain() {
    const auto classes = oracle::bitInformationClasses(256);
    QCOMPARE(classes.size(), std::size_t{82});
    std::uint64_t valid = 0;
    for (std::size_t i = 0; i < 81; ++i) valid += classes[i].weight;
    QCOMPARE(valid, std::uint64_t{1853020188851841ULL});
    QCOMPARE(classes.back().weight, std::numeric_limits<std::uint64_t>::max() - valid + 1);
    for (unsigned bit = 0; bit < 32; ++bit) {
      auto state = hormFacts();
      state.current.overlayFlags = ObservedBitFacts::bits({~(std::uint32_t{1} << bit), 4 | (std::uint32_t{1} << bit)});
      state.runtime.romDisposition = BitFacts::known(3);
      // A malformed field is discarded, even if it also contains a known ROM
      // bit. It cannot turn an empty set of completions into arbitrary Reject.
      QVERIFY(!rejects(SetBoolean{BooleanProperty::OverlayCommit, true}, state));
    }
  }
  void capturedAuthorizationAppliesBeforeMatchingNoOps() {
    constexpr std::array<std::string_view, 20> governed{"SetBoolean.FilterEnabled",
                                                        "SetBoolean.ServicingEnabled",
                                                        "SetNumber.OverlayType",
                                                        "SetNumber.MaximumOverlaySize",
                                                        "SetNumber.WarningThreshold",
                                                        "SetNumber.CriticalThreshold",
                                                        "SetNumber.ResetPersistentState",
                                                        "SetNumber.ResetPersistentStateSavedMode",
                                                        "SetOverlayOption.Passthrough",
                                                        "SetOverlayOption.Persistent",
                                                        "SetVolume.Protected",
                                                        "ProtectAll",
                                                        "UnprotectAll",
                                                        "EditFileExclusion.Add",
                                                        "EditFileExclusion.Remove",
                                                        "EditFileExclusion.Clear",
                                                        "EditRegistryExclusion.Add",
                                                        "EditRegistryExclusion.Remove",
                                                        "EditRegistryExclusion.Clear",
                                                        "ResetSettings"};
    constexpr std::array<std::string_view, 3> expected{"CCR", "RRR", "CCR"};
    std::size_t checked = 0;
    const auto entries = oracle::capabilitySlots();
    for (const auto name : governed) {
      const auto found = std::ranges::find_if(entries, [name](const auto& entry) { return name == entry.id; });
      QVERIFY(found != entries.end());
      for (std::size_t admin = 0; admin < 3; ++admin)
        for (std::size_t horm = 0; horm < 3; ++horm) {
          UwfStateFacts state;
          state.administrator = boolean(admin);
          state.runtime.horm = boolean(horm);
          QCOMPARE(rejects(found->request, state), expected[admin][horm] == 'R');
          ++checked;
        }
    }
    QCOMPARE(checked, governed.size() * truth.size() * truth.size());
  }
  void offlineAndCapturedDefaultRulesDoNotWaitForOtherFacts() {
    const std::array<Request, 7> offline{SetNumber{NumberProperty::OverlayType, 0},
                                         SetNumber{NumberProperty::MaximumOverlaySize, 1024},
                                         SetOverlayOption{OverlayOption::Passthrough, true},
                                         SetOverlayOption{OverlayOption::Persistent, true},
                                         SetOverlayOption{OverlayOption::ReadOnlyMedia, true},
                                         CreateSwapfile{oracle::volume},
                                         ResetSettings{}};
    constexpr std::string_view expected = "CCR";
    for (const auto& request : offline)
      for (std::size_t current = 0; current < 3; ++current) {
        UwfStateFacts state;
        state.current.filterEnabled = boolean(current);
        QCOMPARE(rejects(request, state), expected[current] == 'R');
      }
    UwfStateFacts missing;
    missing.capturedSettingsAvailable = false;
    QVERIFY(rejects(ResetSettings{}, missing));
  }
  void numericConfigurationParametersUseIndependentBoundaryTables() {
    constexpr std::array<std::optional<std::uint32_t>, 8> sizes{std::nullopt, 0, 1, 1023, 1024, 2147483647u, 2147483648u, 4294967295u};
    constexpr std::array<std::string_view, 2> typeExpected{"CRCCCCCC", "CRRRCCRR"};
    for (std::uint32_t type = 0; type < 2; ++type)
      for (std::size_t size = 0; size < sizes.size(); ++size) {
        UwfStateFacts state;
        state.next.maximumOverlaySize = sizes[size];
        QCOMPARE(rejects(SetNumber{NumberProperty::OverlayType, type}, state), typeExpected[type][size] == 'R');
      }
    constexpr std::array<std::uint32_t, 6> requested{1, 1023, 1024, 2147483647u, 2147483648u, 4294967295u};
    constexpr std::array<std::optional<std::uint32_t>, 5> types{std::nullopt, 0, 1, 2, 4294967295u};
    constexpr std::array<std::string_view, 6> sizeExpected{"CCRRR", "CCRRR", "CCCRR", "CCCRR", "CCRRR", "CCRRR"};
    for (std::size_t size = 0; size < requested.size(); ++size)
      for (std::size_t type = 0; type < types.size(); ++type) {
        UwfStateFacts state;
        state.next.overlayType = types[type];
        QCOMPARE(rejects(SetNumber{NumberProperty::MaximumOverlaySize, requested[size]}, state), sizeExpected[size][type] == 'R');
      }
    // Create-swapfile checks Next MaximumOverlaySize against 1..kDiskOverlayMaxSizeMb.
    constexpr std::string_view swapExpected = "CRCCCCRR";
    for (std::size_t size = 0; size < sizes.size(); ++size) {
      UwfStateFacts state;
      state.next.maximumOverlaySize = sizes[size];
      QCOMPARE(rejects(CreateSwapfile{oracle::volume}, state), swapExpected[size] == 'R');
    }
  }
  void runtimeResetPartialFactsProjectCompleteNecessaryConditions() {
    constexpr std::array<std::optional<std::uint32_t>, 4> types{std::nullopt, 0, 1, 2};
    constexpr std::array<std::optional<std::uint32_t>, 6> saved{std::nullopt, 0, 1, 2, 255, 4294967295u};
    constexpr std::array<bool, 3> canBeTrue{true, false, true};
    constexpr std::array<bool, 4> canBeDisk{true, false, true, false};
    constexpr std::array<bool, 6> canResolve{true, true, true, false, false, false};
    std::size_t checked = 0;
    for (const auto mode : {0u, 1u, 255u})
      for (std::size_t filter = 0; filter < 3; ++filter)
        for (std::size_t type = 0; type < 4; ++type)
          for (std::size_t persistent = 0; persistent < 3; ++persistent)
            for (std::size_t control = 0; control < 3; ++control)
              for (std::size_t policy = 0; policy < 6; ++policy) {
                UwfStateFacts state;
                state.current.filterEnabled = boolean(filter);
                state.current.overlayType = types[type];
                state.current.overlayFlags = persistent == 0 ? ObservedBitFacts::unknown() : ObservedBitFacts::bits(BitFacts{2, persistent == 2 ? 2u : 0u});
                state.runtime.controlDevicePresent = boolean(control);
                state.current.savedMode = saved[policy];
                const bool possible =
                    canBeTrue[filter] && canBeDisk[type] && canBeTrue[persistent] && canBeTrue[control] && (mode != 255 || canResolve[policy]);
                if (rejects(SetNumber{NumberProperty::ResetPersistentState, mode}, state) == possible) QFAIL("Runtime reset partial oracle mismatch");
                ++checked;
              }
    QCOMPARE(checked, std::size_t{1944});
  }
  void targetMembershipAndPhysicalRulesHaveLiteralPartitions() {
    const std::array<Request, 7> requests{AddVolume{oracle::volume, {}},
                                          RemoveVolume{oracle::volume},
                                          SetVolume{oracle::volume, VolumeProperty::Protected, true},
                                          SetVolume{oracle::volume, VolumeProperty::Protected, false},
                                          SetVolume{oracle::volume, VolumeProperty::BindByDriveLetter, true},
                                          SetVolume{oracle::volume, VolumeProperty::BindByDriveLetter, false},
                                          CreateSwapfile{oracle::volume}};
    const std::array<std::optional<VolumeAdmission>, 4> physical{std::nullopt, VolumeAdmission{false, false}, VolumeAdmission{true, false},
                                                                 VolumeAdmission{true, true}};
    constexpr std::array<std::array<std::string_view, 3>, 7> expected{{{{"CRRC", "CRRC", "RRRR"}},
                                                                       {{"CCCC", "RRRR", "CCCC"}},
                                                                       {{"CCCC", "CRRC", "CCCC"}},
                                                                       {{"CCCC", "RRRR", "CCCC"}},
                                                                       {{"CCCC", "RRRR", "CRCC"}},
                                                                       {{"CCCC", "RRRR", "CRCC"}},
                                                                       {{"CCCC", "CRRC", "CCCC"}}}};
    std::size_t checked = 0;
    for (std::size_t operation = 0; operation < requests.size(); ++operation)
      for (std::size_t present = 0; present < 3; ++present)
        for (std::size_t medium = 0; medium < 4; ++medium) {
          UwfStateFacts state;
          if (present == 1) {
            state.next.volumes.emplace();
          } else if (present == 2) {
            auto& entry = state.next.volumes.emplace()[oracle::volume];
            if (const auto* edit = std::get_if<SetVolume>(&requests[operation]); edit && edit->property == VolumeProperty::BindByDriveLetter)
              entry.bindByDriveLetter = !edit->value;
          }
          if (physical[medium]) state.targets[oracle::volume].volumeEligibility = *physical[medium];
          QCOMPARE(rejects(requests[operation], state), expected[operation][present][medium] == 'R');
          ++checked;
        }
    QCOMPARE(checked, std::size_t{84});
  }
  void observationQueriesHonorExactSessionAbsence() {
    for (const auto session : {Session::Current, Session::Next})
      for (const auto present : {std::optional<bool>{}, std::optional<bool>{false}, std::optional<bool>{true}}) {
        UwfStateFacts state;
        auto& selected = session == Session::Current ? state.current : state.next;
        auto& other = session == Session::Current ? state.next : state.current;
        if (present) {
          auto& volumes = selected.volumes.emplace();
          if (*present) volumes[oracle::volume];
        }
        other.volumes.emplace();
        const std::array<Request, 5> requests{GetVolumeProperty{oracle::volume, VolumeProperty::Protected, session},
                                              GetVolumeProperty{oracle::volume, VolumeProperty::BindByDriveLetter, session},
                                              GetFileExclusions{oracle::volume, session}, FindFileExclusion{oracle::volume, "\\entry", session},
                                              GetSwapfileSize{oracle::volume, session}};
        for (const auto& request : requests) {
          QCOMPARE(requestAdmissionFailure(request, state).has_value(), present.has_value() && !*present);
          QVERIFY(!inferUwfRequestFailure(request, state));
        }
      }
  }
  void maintenancePartialFactsUseIndependentCompleteTruthTables() {
    constexpr std::string_view fileCopy = "AAAAAAAAAAAAARRR", deletion = "RRRRRRRRRRRRARRR";
    // Even a complete public registry exclusion list omits the UWF-specific list.
    constexpr std::array complete{fileCopy, deletion, std::string_view{"AAAAAAAAAAAAAAAA"}, deletion};
    // Dispositions 1/2/3 suppress loaded ROM, while 0/4/5/6/7 retain ROM
    // restrictions for file maintenance. Under FullCommit (bit 4), registry
    // deletion bypasses persistent hives, so only idle ROM (disposition 0) blocks it.
    constexpr std::string_view dispositionRom = "RAAARRRR";
    constexpr std::string_view registryDeletionDispositionRom = "RAAAAAAA";
    const std::array<Request, 4> requests{CommitFile{oracle::volume, "\\entry"}, CommitFileDeletion{oracle::volume, "\\entry"},
                                          CommitRegistry{oracle::key, std::string{"value"}}, CommitRegistryDeletion{oracle::key, std::string{"value"}}};
    std::size_t checked = 0;
    for (std::size_t operation = 0; operation < 4; ++operation)
      for (std::size_t filter = 0; filter < 3; ++filter)
        for (std::size_t protection = 0; protection < 3; ++protection)
          for (std::size_t horm = 0; horm < 3; ++horm)
            for (std::size_t rom = 0; rom < 3; ++rom)
              for (std::size_t disposition = 0; disposition < 9; ++disposition) {
                const auto f = boolean(filter), p = boolean(protection), h = boolean(horm), r = boolean(rom);
                const auto romTable = operation == 3 ? registryDeletionDispositionRom : dispositionRom;
                bool possible = false;
                for (const auto fullF : oracle::completions(f))
                  for (const auto fullP : oracle::completions(p))
                    for (const auto fullH : oracle::completions(h))
                      for (const auto loadedRom : oracle::completions(r))
                        for (std::size_t d = 0; d < romTable.size(); ++d) {
                          if (disposition != 0 && d != disposition - 1) continue;
                          const bool fullR = loadedRom && romTable[d] == 'R';
                          const std::size_t index = (fullF ? 8U : 0U) + (fullP ? 4U : 0U) + (fullH ? 2U : 0U) + (fullR ? 1U : 0U);
                          possible = possible || complete[operation][index] == 'A';
                        }
                UwfStateFacts state;
                state.current.filterEnabled = f;
                state.runtime.horm = h;
                state.current.overlayFlags = rom == 0 ? ObservedBitFacts::unknown() : ObservedBitFacts::bits(BitFacts{4, rom == 2 ? 4u : 0u});
                if (disposition != 0) state.runtime.romDisposition = BitFacts::known(static_cast<std::uint32_t>(disposition - 1));
                auto& vol = state.current.volumes.emplace()[oracle::volume];
                vol.protectedVolume = p;
                vol.fileExclusions = std::vector<std::string>{};
                state.systemVolumeId = oracle::volume;
                if (rejects(requests[operation], state) == possible) QFAIL("Maintenance partial oracle mismatch");
                ++checked;
              }
    QCOMPARE(checked, std::size_t{2916});
  }
  void servicingPartialBranchesHaveIndependentLiteralOracle() {
    // Status 0/1/2/3/other with saved filter missing/false/true. Entering servicing or
    // exiting with SavedFilterState::Enabled also runs filterTransition (current.filterEnabled && control).
    constexpr std::array<std::array<std::string_view, 5>, 2> branches{{{{"AAA", "RAA", "RRR", "RAA", "RRR"}}, {{"AAA", "AAA", "RRR", "AAA", "RRR"}}}};
    // Control absent/present x Next RAM/Disk/other. The reset precedes every servicing status branch.
    constexpr std::array<std::string_view, 2> reset{{"AAR", "AAA"}};
    const auto choices = [](std::size_t observed, std::size_t count) {
      std::vector<std::size_t> result;
      if (observed)
        result.push_back(observed - 1);
      else
        for (std::size_t i = 0; i < count; ++i) result.push_back(i);
      return result;
    };
    constexpr std::array<SavedFilterState, 3> savedStates{SavedFilterState::Absent, SavedFilterState::Disabled, SavedFilterState::Enabled};
    std::size_t checked = 0;
    for (std::size_t enabled = 0; enabled < 2; ++enabled)
      for (std::size_t status = 0; status < 6; ++status)
        for (std::size_t saved = 0; saved < 4; ++saved)
          for (std::size_t next = 0; next < 3; ++next)
            for (std::size_t current = 0; current < 3; ++current)
              for (std::size_t control = 0; control < 3; ++control)
                for (std::size_t type = 0; type < 4; ++type) {
                  bool possible = false;
                  for (const auto fullStatus : choices(status, 5))
                    for (const auto fullSaved : choices(saved, 3))
                      for (const auto fullCurrent : choices(current, 2))
                        for (const auto fullControl : choices(control, 2))
                          for (const auto fullType : choices(type, 3)) {
                            const bool callsFilterTransition = (enabled && (fullStatus == 0 || fullStatus == 3)) ||
                                                               (!enabled && (fullStatus == 1 || fullStatus == 3) && fullSaved == 2);
                            const bool filterOk = !callsFilterTransition || fullCurrent == 0 || fullControl != 0;
                            possible |= reset[fullControl][fullType] == 'A' && branches[enabled][fullStatus][fullSaved] == 'A' && filterOk;
                          }
                  UwfStateFacts state;
                  state.administrator = true;
                  state.runtime.horm = false;
                  state.current.overlayFlags = ObservedBitFacts::known(0);
                  state.runtime.romDisposition = BitFacts::known(0);
                  state.current.filterEnabled = boolean(current);
                  state.next.filterEnabled = boolean(next);
                  state.runtime.controlDevicePresent = boolean(control);
                  if (status) state.runtime.servicingStatus = static_cast<std::uint32_t>(status - 1);
                  if (saved) state.runtime.savedServicingFilter = savedStates[saved - 1];
                  if (type) state.next.overlayType = static_cast<std::uint32_t>(type - 1);
                  if (rejects(SetBoolean{BooleanProperty::ServicingEnabled, enabled != 0}, state) == possible) {
                    QFAIL(qPrintable(QStringLiteral("Servicing partial oracle mismatch enable=%1 status=%2 saved=%3 next=%4 current=%5 control=%6 type=%7")
                                         .arg(enabled)
                                         .arg(status)
                                         .arg(saved)
                                         .arg(next)
                                         .arg(current)
                                         .arg(control)
                                         .arg(type)));
                  }
                  ++checked;
                }
    QCOMPARE(checked, std::size_t{5184});
  }
  void malformedObservationIsNotMalformedStoredConfiguration() {
    UwfStateFacts state;
    state.next.volumes.emplace()[oracle::volume].bindByDriveLetter = false;
    state.targets[oracle::volume].volumeEligibility = VolumeAdmission{false, true};
    // Binding consumes fixed-media identity alone; protection eligibility is unrelated.
    QVERIFY(rejects(SetVolume{oracle::volume, VolumeProperty::BindByDriveLetter, true}, state));
    const Request request = CommitFile{oracle::volume, "\\entry"};
    state = {};
    state.fileObservation = FileTargetObservation{request, oracle::volume, {260, static_cast<FileMaintenanceKind>(99), true}};
    QVERIFY(!rejects(request, state));
    state.current.filterEnabled = true;
    auto& vol = state.current.volumes.emplace()[oracle::volume];
    vol.protectedVolume = true;
    state.current.overlayFlags = ObservedBitFacts::known(4);
    QVERIFY(!rejects(request, state));
    state.runtime.romDisposition = BitFacts::known(0);
    QVERIFY(!rejects(request, state));  // The management exclusion list is still unknown.
    vol.fileExclusions = std::vector<std::string>{};
    QVERIFY(rejects(request, state));
    auto stored = hormFacts();
    stored.current.overlayType = 2;
    QVERIFY(rejects(SetBoolean{BooleanProperty::HormEnabled, true}, stored));
    QVERIFY(!rejects(GetNumber{NumberProperty::OverlayType}, stored));
  }

  void fileTargetPartitionsRespectScopeAndRejectMissingDeletion() {
    constexpr std::array<FileMaintenanceKind, 4> kinds{FileMaintenanceKind::Missing, FileMaintenanceKind::File, FileMaintenanceKind::EmptyDirectory,
                                                       FileMaintenanceKind::NonemptyDirectory};
    constexpr std::array<std::size_t, 4> lengths{5, 259, 260, 261};
    // Both CommitFile and CommitFileDeletion fail when the target is missing from the Current view.
    constexpr std::array<std::array<std::string_view, 4>, 2> expected{{{{"RCRR", "RCRR", "RRRR", "RRRR"}}, {{"RCCR", "RCCR", "RRRR", "RRRR"}}}};
    std::size_t checked = 0;
    for (std::size_t operation = 0; operation < 2; ++operation)
      for (std::size_t length = 0; length < lengths.size(); ++length)
        for (std::size_t kind = 0; kind < kinds.size(); ++kind)
          for (bool bound : {false, true}) {
            const auto path = std::string("\\") + std::string(lengths[length] - 3, 'x');
            const Request request = operation == 0 ? Request{CommitFile{oracle::volume, path}} : Request{CommitFileDeletion{oracle::volume, path}};
            const Request observedRequest =
                bound ? request : (operation == 0 ? Request{CommitFile{oracle::volume, "\\other"}} : Request{CommitFileDeletion{oracle::volume, "\\other"}});
            UwfStateFacts state;
            state.fileObservation = FileTargetObservation{observedRequest, oracle::volume, {lengths[length], kinds[kind], false}};
            const bool tooLongForAnyVolume = lengths[length] >= 260;
            QCOMPARE(rejects(request, state), tooLongForAnyVolume || (bound && expected[operation][length][kind] == 'R'));
            ++checked;
          }
    QCOMPARE(checked, std::size_t{64});
    for (const auto& request : {Request{CommitFile{oracle::volume, "\\pagefile.sys"}}, Request{CommitFileDeletion{oracle::volume, "\\pagefile.sys"}}}) {
      UwfStateFacts state;
      state.fileObservation = FileTargetObservation{request, oracle::volume, {15, FileMaintenanceKind::File, true}};
      QVERIFY(rejects(request, state));
    }
  }
  void fileTargetLengthWithoutAnObservedTarget() {
    // The supplementary character occupies two UTF-16 units. With C: the complete name is 259 units.
    const auto lastFitting = std::string("\\") + std::string(254, 'x') + "\xf0\x9f\x98\x80";
    for (const bool tooLong : {false, true}) {
      const auto path = tooLong ? lastFitting + "x" : lastFitting;
      for (const bool deletion : {false, true}) {
        const Request request = deletion ? Request{CommitFileDeletion{oracle::volume, path}} : Request{CommitFile{oracle::volume, path}};
        UwfStateFacts state;
        state.next.volumes.emplace()[oracle::volume].driveLetter = "D:";
        state.targets[oracle::volume].physicalDriveLetters = std::vector<std::string>{"E:"};
        auto& current = state.current.volumes.emplace()[oracle::volume];
        QCOMPARE(requestAdmissionFailure(request, state).has_value(), tooLong);
        current.driveLetter = "";
        const auto noDriveFailure = requestAdmissionFailure(request, state);
        if (deletion) {
          QCOMPARE(noDriveFailure.has_value(), tooLong);
        } else {
          QVERIFY(noDriveFailure.has_value());
          QCOMPARE(noDriveFailure->rule, tooLong ? RuleId::InvalidRequest : RuleId::FileCommitRequiresDriveLetter);
          QCOMPARE(noDriveFailure->kind, tooLong ? ErrorKind::InvalidArgument : ErrorKind::Unsupported);
          QCOMPARE(noDriveFailure->failure().effect, Effect::None);
        }
        current.driveLetter = "C:";
        const auto failure = requestAdmissionFailure(request, state);
        QCOMPARE(failure.has_value(), tooLong);
        if (tooLong) {
          QCOMPARE(failure->rule, RuleId::InvalidRequest);
          QCOMPARE(failure->kind, ErrorKind::InvalidArgument);
          QCOMPARE(failure->failure().effect, Effect::None);
        }
      }
    }
  }
  void staticArgumentsAndIgnoredClearFieldsAreIndependent() {
    const std::vector<Request> invalid{SetBoolean{BooleanProperty::OverlayCommit, false},
                                       SetNumber{NumberProperty::OverlayType, 2},
                                       SetNumber{NumberProperty::MaximumOverlaySize, 0},
                                       SetNumber{NumberProperty::ResetPersistentState, 2},
                                       SetNumber{NumberProperty::ResetPersistentStateSavedMode, 0},
                                       GetVolumeProperty{"invalid", VolumeProperty::Protected},
                                       CommitRegistry{oracle::key, std::nullopt},
                                       CommitRegistryDeletion{oracle::key, std::string{}},
                                       CommitRegistry{"HKLM\\SYSTEM\\CurrentControlSetExtra\\Child", std::string{"value"}},
                                       CommitFile{oracle::volume, std::string("\\x\0other", 8)}};
    for (const auto& request : invalid) {
      const auto result = solveUwfRequest(request, {});
      QVERIFY(std::holds_alternative<Reject>(result.decision));
      QVERIFY(!result.parameters.staticallyValid);
      QVERIFY(result.arguments == request);
    }
    for (const auto& slot : oracle::capabilitySlots()) {
      auto request = slot.request;
      std::visit(
          [&](auto& operation) {
            using R = std::decay_t<decltype(operation)>;
            if constexpr (std::is_same_v<R, EditFileExclusion>) {
              if (operation.action == ExclusionAction::Clear) operation.path = std::string("bad\0unused", 10);
            } else if constexpr (std::is_same_v<R, EditRegistryExclusion>) {
              if (operation.action == ExclusionAction::Clear) operation.key = std::string("bad\0unused", 10);
            }
          },
          request);
      const auto result = solveUwfRequest(request, {});
      QCOMPARE(std::holds_alternative<Reject>(result.decision), slot.rejectWithNoFacts);
      QVERIFY(result.arguments == request);
    }
  }
  void activeFilterPowerRequiresAdministratorAfterControlDevice() {
    const Request restart = Power{PowerAction::Restart};
    UwfStateFacts state;
    state.current.filterEnabled = true;
    state.administrator = false;
    state.runtime.shutdownPrivilegeAvailable = true;

    state.runtime.controlDevicePresent = true;
    const auto nonAdmin = requestAdmissionFailure(restart, state);
    QVERIFY(nonAdmin.has_value());
    QCOMPARE(nonAdmin->rule, RuleId::AdministratorRequired);
    QCOMPARE(nonAdmin->kind, ErrorKind::AccessDenied);

    state.runtime.controlDevicePresent = false;
    const auto missingDevice = requestAdmissionFailure(restart, state);
    QVERIFY(missingDevice.has_value());
    QCOMPARE(missingDevice->rule, RuleId::ControlDeviceRequired);
    QCOMPARE(missingDevice->kind, ErrorKind::Unavailable);

    state.current.filterEnabled = false;
    QVERIFY(!requestAdmissionFailure(restart, state).has_value());
  }
  void activeNonExcludedCommitsRequireAdministrator() {
    UwfStateFacts state;
    state.administrator = false;
    state.current.filterEnabled = true;
    state.systemVolumeId = oracle::volume;
    auto& vol = state.current.volumes.emplace()[oracle::volume];
    vol.protectedVolume = true;
    vol.fileExclusions = std::vector<std::string>{};
    state.current.registryExclusions = std::vector<std::string>{};

    for (const Request& request : {Request{CommitFile{oracle::volume, "\\entry"}}, Request{CommitFileDeletion{oracle::volume, "\\entry"}},
                                   Request{CommitRegistryDeletion{oracle::key, std::string{"value"}}}}) {
      const auto failure = requestAdmissionFailure(request, state);
      QVERIFY(failure.has_value());
      QCOMPARE(failure->rule, RuleId::AdministratorRequired);
      QCOMPARE(failure->kind, ErrorKind::AccessDenied);
    }
    // Excluded file targets and CommitRegistry (which also consults UWF-private exclusions) stay admitted.
    vol.fileExclusions = std::vector<std::string>{"\\entry"};
    QVERIFY(!requestAdmissionFailure(CommitFile{oracle::volume, "\\entry"}, state).has_value());
    QVERIFY(!requestAdmissionFailure(CommitRegistry{oracle::key, std::string{"value"}}, state).has_value());
  }
  void unmountedGuidDeletionPrefixHormDisableRomAndNoOpDiskOverlayRules() {
    // 1. Unmounted GUID-only CommitFileDeletion uses the 48-unit \\?\Volume{guid} prefix.
    {
      UwfStateFacts state;
      auto& current = state.current.volumes.emplace()[oracle::volume];
      current.driveLetter = "";
      state.targets[oracle::volume].physicalDriveLetters = std::vector<std::string>{};
      const std::string fitsPath = "\\" + std::string(210, 'a');   // 48 + 211 = 259
      const std::string tooLong = "\\" + std::string(211, 'a');    // 48 + 212 = 260
      QVERIFY(!requestAdmissionFailure(CommitFileDeletion{oracle::volume, fitsPath}, state).has_value());
      const auto rejected = requestAdmissionFailure(CommitFileDeletion{oracle::volume, tooLong}, state);
      QVERIFY(rejected.has_value());
      QCOMPARE(rejected->rule, RuleId::FileTargetTooLong);
      QCOMPARE(rejected->kind, ErrorKind::InvalidArgument);
    }
    // 2. Disabling active HORM requires the loaded Read-Only Media flag (uwfvol.sys 0xc0000184).
    {
      UwfStateFacts state;
      state.administrator = true;
      state.runtime.controlDevicePresent = true;
      state.runtime.horm = true;
      state.current.overlayFlags = ObservedBitFacts::known(0);
      const auto rejected = requestAdmissionFailure(SetBoolean{BooleanProperty::HormEnabled, false}, state);
      QVERIFY(rejected.has_value());
      QCOMPARE(rejected->rule, RuleId::HormDisableNeedsRomFlag);
      QCOMPARE(rejected->kind, ErrorKind::Conflict);
    }
    // 3. No-op SetNumber(OverlayType/MaximumOverlaySize) passes on sub-1024 Disk baselines.
    {
      UwfStateFacts state;
      state.administrator = true;
      state.runtime.horm = false;
      state.current.filterEnabled = true;
      state.next.overlayType = 1u;
      state.next.maximumOverlaySize = 512u;
      QVERIFY(!requestAdmissionFailure(SetNumber{NumberProperty::OverlayType, 1u}, state).has_value());
      QVERIFY(!requestAdmissionFailure(SetNumber{NumberProperty::MaximumOverlaySize, 512u}, state).has_value());
      QVERIFY(requestAdmissionFailure(SetNumber{NumberProperty::MaximumOverlaySize, 768u}, state).has_value());
    }
  }
  void deletionAdmissionPrecedenceAndExcludedTargetsMatchUwf() {
    // 1. CommitFileDeletion checks ReservedFileTarget (non-directory only), management protection/exclusions,
    //    and driver privilege/HORM/ROM/view gates BEFORE missing-target NotFound.
    const Request fileDel = CommitFileDeletion{oracle::volume, "\\pagefile.sys"};
    {
      UwfStateFacts state;
      state.fileObservation = FileTargetObservation{fileDel, oracle::volume, {15, FileMaintenanceKind::Missing, true}};
      const auto reserved = requestAdmissionFailure(fileDel, state);
      QVERIFY(reserved.has_value());
      QCOMPARE(reserved->rule, RuleId::ReservedFileTarget);
      QCOMPARE(reserved->kind, ErrorKind::InvalidArgument);

      // Reserved directory bypasses CanFileBeCommitted (PathIsDirectoryW returns 3 first).
      state.fileObservation = FileTargetObservation{fileDel, oracle::volume, {15, FileMaintenanceKind::EmptyDirectory, true}};
      QVERIFY(!requestAdmissionFailure(fileDel, state).has_value());
    }
    const Request normalDel = CommitFileDeletion{oracle::volume, "\\missing.txt"};
    {
      UwfStateFacts state;
      state.fileObservation = FileTargetObservation{normalDel, oracle::volume, {14, FileMaintenanceKind::Missing, false}};
      state.current.filterEnabled = false;
      const auto inactive = requestAdmissionFailure(normalDel, state);
      QVERIFY(inactive.has_value());
      QCOMPARE(inactive->rule, RuleId::MaintenanceNeedsProtection);
      QCOMPARE(inactive->kind, ErrorKind::Conflict);

      state.current.filterEnabled = true;
      auto& vol = state.current.volumes.emplace()[oracle::volume];
      vol.protectedVolume = true;
      vol.fileExclusions = std::vector<std::string>{"\\missing.txt"};
      state.administrator = false;
      state.runtime.horm = true;
      const auto excluded = requestAdmissionFailure(normalDel, state);
      QVERIFY(excluded.has_value());
      QCOMPARE(excluded->rule, RuleId::ExcludedTargetDeletion);
      QCOMPARE(excluded->kind, ErrorKind::Conflict);

      vol.fileExclusions = std::vector<std::string>{};
      const auto nonAdmin = requestAdmissionFailure(normalDel, state);
      QVERIFY(nonAdmin.has_value());
      QCOMPARE(nonAdmin->rule, RuleId::AdministratorRequired);
      QCOMPARE(nonAdmin->kind, ErrorKind::AccessDenied);

      state.administrator = true;
      const auto horm = requestAdmissionFailure(normalDel, state);
      QVERIFY(horm.has_value());
      QCOMPARE(horm->rule, RuleId::HormBlocksMaintenance);
      QCOMPARE(horm->kind, ErrorKind::AccessDenied);

      state.runtime.horm = false;
      state.current.overlayFlags = ObservedBitFacts::known(0);
      state.targets[oracle::volume].persistentFileViewReady = false;
      const auto view = requestAdmissionFailure(normalDel, state);
      QVERIFY(view.has_value());
      QCOMPARE(view->rule, RuleId::PersistentFileViewUnavailable);
      QCOMPARE(view->kind, ErrorKind::Unavailable);

      state.targets[oracle::volume].persistentFileViewReady = true;
      const auto missing = requestAdmissionFailure(normalDel, state);
      QVERIFY(missing.has_value());
      QCOMPARE(missing->rule, RuleId::MissingFileTarget);
      QCOMPARE(missing->kind, ErrorKind::NotFound);
    }
    // 2. Excluded CommitRegistryDeletion fails with Conflict even under HORM/ROM/non-admin.
    {
      UwfStateFacts state;
      state.administrator = false;
      state.current.filterEnabled = true;
      state.systemVolumeId = oracle::volume;
      state.current.volumes.emplace()[oracle::volume].protectedVolume = true;
      state.current.registryExclusions = std::vector<std::string>{oracle::key};
      state.runtime.horm = true;
      const auto excluded = requestAdmissionFailure(CommitRegistryDeletion{oracle::key, std::string{"value"}}, state);
      QVERIFY(excluded.has_value());
      QCOMPARE(excluded->rule, RuleId::ExcludedTargetDeletion);
      QCOMPARE(excluded->kind, ErrorKind::Conflict);
    }
  }
};
QTEST_APPLESS_MAIN(UwfFailureSolverTests)
#include "UwfFailureSolverTests.moc"
