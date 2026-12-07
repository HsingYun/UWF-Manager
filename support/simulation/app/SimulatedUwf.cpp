// SPDX-License-Identifier: GPL-3.0-or-later
#include "simulation/app/SimulatedUwf.h"

#include "application/uwf/UwfStateRefresh.h"
#include "composition/uwf/UwfSession.h"
#include "simulation/uwf/FakeUwfBackend.h"

namespace uwf::simulation {
compat::Response readSimulatedUwfState(const FakeUwfBackend& host, const compat::UwfTransport& transport, compat::UwfStateFacts& facts,
                                       const compat::Context& context) {
  using namespace compat;
  return app::readUwfState(transport, facts, context, [&](const app::ReadUwfEnvironment& read) {
    host.observeEnvironment([&](const FakeUwfBackend::Runtime& runtime, bool currentFilterEnabled, bool hasCapturedSettings) {
      read({
          .isAdministrator = [&] { return runtime.host.administrator; },
          .hiberFileExists = [&] { return runtime.horm.hiberfileExists; },
          .systemVolumeId = [&] { return runtime.host.systemVolumeId; },
          .romDisposition =
              [&](const Context&) {
                if (!runtime.host.controlDeviceObservationAvailable) return Response::fail(ErrorKind::Unavailable, "Control device observation unavailable");
                if (!runtime.host.controlDevicePresent.value_or(currentFilterEnabled)) return Response::fail(ErrorKind::NotFound, "Control device absent");
                return Response::success(runtime.horm.romDisposition);
              },
          .hormVolumeProtection =
              [&](const Context&) {
                using Safety = FakeUwfBackend::SafetyObservation;
                if (runtime.horm.fixedVolumeSafety == Safety::Unknown) return Response::fail(ErrorKind::Unavailable, "Volume protection unavailable");
                return Response::success(runtime.horm.fixedVolumeSafety == Safety::Satisfied);
              },
          .capturedSettingsAvailable = [&](const Context&) { return Response::success(hasCapturedSettings); },
          .shutdownPrivilegeAvailable =
              [&](const Context&) {
                if (!runtime.host.shutdownPrivilegeAvailable) return Response::fail(ErrorKind::Unavailable, "Shutdown privilege unavailable");
                return Response::success(*runtime.host.shutdownPrivilegeAvailable);
              },
          .servicingAdmission = [&](const Context&) -> ServicingAdmissionResult {
            if (!runtime.servicing.observationAvailable) return Failure{ErrorKind::Unavailable, Effect::None, "Servicing state unavailable", {}};
            return ServicingAdmissionFacts{static_cast<std::uint32_t>(runtime.servicing.status), runtime.servicing.savedFilterEnabled};
          },
          .volumeProtectionInventory =
              [&](bool, const Context&) {
                VolumeProtectionInventory inventory;
                for (const auto& [id, admission] : runtime.host.physicalVolumes) inventory.recordAdmission(id, admission);
                return inventory;
              },
          .currentControlSet = [&] { return runtime.host.currentControlSet; },
      });
      for (auto& [id, target] : facts.targets) {
        (void)id;
        target.physicalDriveLetters.reset();
      }
      for (const auto& [id, letter] : runtime.host.fileMaintenancePrefixes) {
        const auto canonical = normalizeVolumeId(id);
        if (letter.empty())
          facts.targets[canonical].physicalDriveLetters = std::vector<std::string>{};
        else
          facts.targets[canonical].physicalDriveLetters = std::vector<std::string>{letter};
      }
    });
  });
}

std::shared_ptr<compat::Uwf> makeSimulatedUwf(std::shared_ptr<FakeUwfBackend> backend) {
  auto system =
      composition::makeUwfSession(backend, [backend](const compat::UwfTransport& transport, compat::UwfStateFacts& facts, const compat::Context& context) {
        return readSimulatedUwfState(*backend, transport, facts, context);
      });
  (void)system->refreshState();
  return system;
}
std::shared_ptr<compat::Uwf> makeSimulatedUwf() { return makeSimulatedUwf(std::make_shared<FakeUwfBackend>()); }
}  // namespace uwf::simulation
