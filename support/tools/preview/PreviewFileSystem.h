// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "application/commit/contracts/CommitTraversalSource.h"
#include "application/files/contracts/FileBrowser.h"
#include "application/paths/PathPolicy.h"
#include "domain/uwf/model/UwfModel.h"
#include "simulation/uwf/FakeUwfBackend.h"

namespace uwf::preview {

void seedPreviewFiles(simulation::FakeUwfBackend::State& state, const std::vector<core::VolumeInfo>& volumes);

class PreviewFileSystem final : public app::FileBrowser, public app::CommitTraversalSource {
 public:
  PreviewFileSystem(const std::vector<core::VolumeInfo>& volumes, std::shared_ptr<const simulation::FakeUwfBackend> system, QString pickerScenario = {});

  QVector<app::FileBrowserEntry> list(const QString& path, std::stop_token stop) const override;
  app::FileBrowserEntry inspect(const QString& path) const override;
  QVector<app::FileBrowserPlace> places() const override;
  void createDirectory(const QString& path) const override;

  std::optional<app::CommitNode> inspect(const app::CommitNode& target) const override;
  bool exists(const app::CommitNode& target) const override;
  std::string driveLetterForPath(const QString& path) const override;
  app::FileCommitTarget resolveFileTarget(const QString& path) const override;
  app::CommitEnumerationError enumerateChildren(const app::CommitNode& target, std::stop_token stop, const app::CommitNodeVisitor& discover) const override;

 private:
  QVector<app::FileBrowserEntry> children(const QString& directory, std::stop_token stop) const;
  app::paths::VolumeIdentities m_volumes;
  std::shared_ptr<const simulation::FakeUwfBackend> m_system;
  QString m_pickerScenario;
};
}  // namespace uwf::preview
