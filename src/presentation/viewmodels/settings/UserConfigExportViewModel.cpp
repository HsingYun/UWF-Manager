// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#include "presentation/viewmodels/settings/UserConfigExportViewModel.h"

#include <stdexcept>
#include <utility>

#include "presentation/viewmodels/common/PresentationText.h"

namespace uwf::presentation {

UserConfigExportViewModel::UserConfigExportViewModel(QString applicationDirectory, app::TextFileCreator creator, LocationProtectionResolver locationProtection)
    : m_path(app::userConfigPath(applicationDirectory)), m_creator(std::move(creator)), m_locationProtection(std::move(locationProtection)) {
  if (!m_creator) throw std::invalid_argument("UserConfigExportViewModel requires a file creator");
}

void UserConfigExportViewModel::setLocationProtectionResolver(LocationProtectionResolver resolver) { m_locationProtection = std::move(resolver); }

void UserConfigExportViewModel::exportConfig(app::UserConfig config) {
  if (!canExport()) return;
  m_export.start([path = m_path, config = std::move(config), creator = m_creator](std::stop_token) { return creator(path, app::serializeUserConfig(config)); },
                 [this](AsyncResult<app::TextFileCreationResult> result) {
                   if (const auto* failure = std::get_if<std::exception_ptr>(&result)) {
                     emit exportFinished({app::TextFileCreationResult::Outcome::Failed, m_path, PresentationText::exceptionMessage(*failure)});
                     return;
                   }
                   const auto& completed = std::get<app::TextFileCreationResult>(result);
                   Result published{completed.outcome, m_path, completed.error, completed.finalVolumePath};
                   if (m_locationProtection) published.locationProtection = m_locationProtection(published.path, published.finalVolumePath);
                   emit exportFinished(published);
                 });
  emit exportStarted();
}

}  // namespace uwf::presentation

#include "moc_UserConfigExportViewModel.cpp"
