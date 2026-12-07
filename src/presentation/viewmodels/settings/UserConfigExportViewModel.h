// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#pragma once

#include <QString>
#include <functional>
#include <optional>

#include "application/commit/FileProtectionStatus.h"
#include "application/files/contracts/TextFileIo.h"
#include "application/settings/UserConfig.h"
#include "presentation/viewmodels/common/AsyncTask.h"

namespace uwf::presentation {

using FileLocationProtection = app::FileLocationProtection;

class UserConfigExportViewModel final : public QObject {
  Q_OBJECT
 public:
  using LocationProtectionResolver = std::function<FileLocationProtection(const QString& path, const std::optional<QString>& finalVolumePath)>;

  struct Result {
    app::TextFileCreationResult::Outcome outcome;
    QString path;
    QString error;
    std::optional<QString> finalVolumePath{};
    FileLocationProtection locationProtection = FileLocationProtection::NotProtected;
  };

  UserConfigExportViewModel(QString applicationDirectory, app::TextFileCreator creator, LocationProtectionResolver locationProtection = {});
  void setLocationProtectionResolver(LocationProtectionResolver resolver);
  [[nodiscard]] bool canExport() const { return !m_export.isRunning(); }
  void exportConfig(app::UserConfig config);

 signals:
  void exportStarted();
  void exportFinished(const uwf::presentation::UserConfigExportViewModel::Result& result);

 private:
  QString m_path;
  app::TextFileCreator m_creator;
  LocationProtectionResolver m_locationProtection;
  AsyncTask m_export{this};
};

}  // namespace uwf::presentation
