// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#include "presentation/viewmodels/common/RuntimeWriteText.h"

#include "application/localization/ApplicationText.h"
#include "application/localization/HormText.h"
#include "presentation/viewmodels/common/PresentationText.h"

namespace uwf::presentation {
QString runtimeWriteRestrictionText(const app::RuntimeWriteRestriction restriction) {
  switch (restriction) {
    case app::RuntimeWriteRestriction::None:
      return {};
    case app::RuntimeWriteRestriction::HormRestartRequired:
      return PresentationText::tr("HORM is disabled. Restart the computer before changing UWF settings.");
    case app::RuntimeWriteRestriction::HormActive:
      return PresentationText::tr("UWF settings cannot be changed while HORM is active.");
    case app::RuntimeWriteRestriction::HormUnknown:
      return app::hormIssueText(app::HormIssue::StateUnknown);
    case app::RuntimeWriteRestriction::ReadOnlyMediaActive:
      return PresentationText::tr("Read-only media mode does not support individual commits or automatic saving of staged files.");
    case app::RuntimeWriteRestriction::StagingExclusionConflict:
      return app::ApplicationText::tr(
          "UWF exclusion settings prevent a reliable commit of the file staging list. Remove the conflicting exclusion and restart before applying this "
          "change.");
    case app::RuntimeWriteRestriction::StateUnavailable:
      return PresentationText::tr("UWF is currently unavailable");
  }
  return {};
}

QString uwfUnavailableGuidanceText(const bool compatibilityMode) {
  return compatibilityMode
             ? PresentationText::tr(
                   "Running in compatibility mode. Unified Write Filter may not be supported on this Windows edition; verify availability or read again.")
             : PresentationText::tr("UWF configuration could not be read. Confirm that Unified Write Filter is installed in Windows, then read again.");
}
}  // namespace uwf::presentation
