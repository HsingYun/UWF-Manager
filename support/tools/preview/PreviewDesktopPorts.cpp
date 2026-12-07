// SPDX-License-Identifier: GPL-3.0-or-later
#include <QDir>
#include <utility>

#include "PreviewFileSystem.h"
#include "PreviewFixtures.h"
#include "PreviewHost.h"
#include "PreviewRegistry.h"
#include "presentation/views/files/FilePickerDialogFactory.h"

namespace uwf::preview::host {
composition::DesktopPlatformPorts desktopPorts(std::vector<core::VolumeInfo> volumes, std::shared_ptr<const simulation::FakeUwfBackend> system,
                                               QString pickerScenario) {
  composition::DesktopPlatformPorts ports;
  const auto files = std::make_shared<PreviewFileSystem>(volumes, system, std::move(pickerScenario));
  ports.traversal = files;
  ports.volumes = std::make_shared<PreviewVolumeRepository>(std::move(volumes));
  ports.files = files;
  ports.registry = std::make_shared<PreviewRegistryBrowser>(std::move(system));
  ports.systemInformation = std::make_shared<PreviewSystemInformation>();
  ports.log = std::make_shared<PreviewLogSource>(QString{});
  ports.fileDialogs = ui::createFilePickerDialogs(ports.files);
  ports.revealFile = [](const QString&) {};
  ports.taskbarHubSupported = ports.systemInformation->windowsVersion().family == app::WindowsFamily::Windows11;
  ports.applicationDirectory = QDir::root().filePath(QStringLiteral("UWF Manager Preview"));
  // Paths picked in the simulated inventory have no backing files.
  ports.readText = [](const QString&, qint64) {
    return app::TextFileReadResult{app::TextFileReadResult::Failure::Open,
                                   QStringLiteral("File import is unavailable in the simulated preview. Paste commands into the import dialog instead."),
                                   {}};
  };
  const auto exportError = QStringLiteral("File export is unavailable in the simulated preview.");
  ports.writeText = [exportError](const QString&, const QString&) { return app::TextFileWriteResult{app::TextFileWriteResult::Failure::Open, exportError}; };
  ports.createText = [exportError](const QString&, const QString&) {
    return app::TextFileCreationResult{app::TextFileCreationResult::Outcome::Failed, exportError};
  };
  return ports;
}
}  // namespace uwf::preview::host
