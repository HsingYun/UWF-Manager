// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#include "presentation/views/diagnostics/AboutDialog.h"

#include <QDesktopServices>
#include <QDialogButtonBox>
#include <QDir>
#include <QEvent>
#include <QHBoxLayout>
#include <QPushButton>
#include <QSysInfo>
#include <QTextBlock>
#include <QTextCursor>
#include <QUrl>
#include <QVBoxLayout>

#include "presentation/appearance/I18n.h"
#include "presentation/controls/clipboard/ClipboardText.h"
#include "presentation/controls/feedback/ContentHintBox.h"
#include "presentation/controls/layout/AlignedGraphic.h"
#include "presentation/controls/navigation/Disclosure.h"
#include "presentation/controls/text/IconView.h"
#include "presentation/controls/text/TextLabel.h"
#include "presentation/design/theme/DesignProperties.h"
#include "presentation/dialogs/DialogLayout.h"
#include "presentation/dialogs/Dialogs.h"
#include "uwf_version.h"

namespace uwf::ui {
namespace {
class DisclosureContent final : public QWidget {
 public:
  explicit DisclosureContent(QWidget* parent) : QWidget(parent), m_layout(new QVBoxLayout(this)) {
    m_layout->setSpacing(0);
    updateMargins();
  }
  [[nodiscard]] QVBoxLayout* contentLayout() const { return m_layout; }

 protected:
  void changeEvent(QEvent* event) override {
    QWidget::changeEvent(event);
    if (event->type() == QEvent::LayoutDirectionChange) updateMargins();
  }

 private:
  void updateMargins() {
    const bool rtl = isRightToLeft();
    m_layout->setContentsMargins(rtl ? 0 : 23, 12, rtl ? 23 : 0, 2);
  }
  QVBoxLayout* m_layout;
};

QWidget* disclosureText(const QString& html, QWidget* parent) {
  auto* content = new DisclosureContent(parent);
  auto* layout = content->contentLayout();
  auto* text = new ContentHintBox(content);
  auto font = text->font();
  font.setPixelSize(12);
  text->setFont(font);
  text->setColorRole(design::Color::Muted);
  text->document()->setDocumentMargin(0);
  text->setOpenExternalLinks(true);
  text->setLineHeight(12 * 1.65);
  text->setHtml(html);
  for (auto block = text->document()->firstBlock(); block.isValid(); block = block.next()) {
    auto format = block.blockFormat();
    format.setTopMargin(0);
    format.setBottomMargin(block.next().isValid() ? 10 : 0);
    QTextCursor(block).setBlockFormat(format);
  }
  layout->addWidget(text);
  return content;
}
}  // namespace
AboutDialog::AboutDialog(QWidget* parent) : InformationDialog(parent) { buildUi(); }
void AboutDialog::buildUi() {
  setWindowTitle(I18n::tr("About"));
  auto* frame = new DialogLayout(this, DialogContent::Scrollable, QSize(654, 660), QSize(480, 0));
  auto* layout = frame->body();
  auto* hero = new QHBoxLayout();
  hero->setContentsMargins(0, 0, 0, 8);
  hero->setSpacing(18);
  auto* logo = new IconView(QIcon(QStringLiteral(":/icons/app.svg")), 68, std::nullopt, this);
  logo->setOpticalCentering(false);
  hero->addWidget(logo);
  auto* identity = new QVBoxLayout();
  identity->setSpacing(5);
  auto* name = new TextLabel(QStringLiteral("UWF Manager"), TextStyle::Section, this);
  auto font = name->font();
  font.setPixelSize(23);
  font.setLetterSpacing(QFont::AbsoluteSpacing, -.5);
  name->setFont(font);
  identity->addWidget(name);
  const QString versionText = I18n::tr("Version %1").arg(QString::fromLatin1(UWF_VER_STRING));
  auto* versionRow = new QHBoxLayout();
  versionRow->setSpacing(10);
  for (const auto& value : {versionText, QStringLiteral("Qt %1").arg(QString::fromLatin1(qVersion()))}) {
    auto* label = new TextLabel(value, TextStyle::Caption, this);
    label->setColorRole(design::Color::Muted);
    versionRow->addWidget(label);
  }
  versionRow->addStretch();
  identity->addLayout(versionRow);
  hero->addLayout(identity, 1);
  layout->addLayout(hero);
  auto* description =
      new TextLabel(I18n::tr("A graphical manager for Windows Unified Write Filter.\nManage volume protection, overlay, exclusions, and staged files."),
                    TextStyle::Description, this);
  description->setWordWrap(true);
  description->setColorRole(design::Color::Muted);
  layout->addWidget(description);
  auto* links = new QHBoxLayout();
  links->setSpacing(10);
  const auto addLink = [&](const QString& text, const QString& resource, const QUrl& url, const bool external) {
    auto* button = new QPushButton(QIcon(resource), text, this);
    auto type = button->font();
    type.setPixelSize(12);
    button->setFont(type);
    button->setIconSize({15, 15});
    button->setFixedHeight(34);
    setButtonPaddingX(button, 12);
    if (external) setButtonTrailingIcon(button, QIcon(QStringLiteral(":/icons/external.svg")));
    button->setToolTip(url.toString());
    connect(button, &QPushButton::clicked, this, [url] { QDesktopServices::openUrl(url); });
    links->addWidget(button);
  };
  addLink(I18n::tr("Source code"), QStringLiteral(":/icons/github.svg"), QUrl(QStringLiteral("https://github.com/HsingYun/UWF-Manager")), true);
  addLink(I18n::tr("Contact author"), QStringLiteral(":/icons/mail.svg"), QUrl(QStringLiteral("mailto:iakext@gmail.com")), false);
  links->addStretch();
  layout->addLayout(links);
  auto* note = new QHBoxLayout();
  note->setSpacing(9);
  auto* noteIcon = new IconView(QIcon(QStringLiteral(":/icons/info.svg")), 17, design::Color::Muted, this);
  auto* noteText = new TextLabel(I18n::tr("Windows UWF provides write protection. This application configures and manages it."), TextStyle::Caption, this);
  noteText->setColorRole(design::Color::Muted);
  noteText->setWordWrap(true);
  note->addWidget(new AlignedGraphic(noteIcon, noteText, this));
  note->addWidget(noteText, 1);
  layout->addLayout(note);
  auto* impact = new Disclosure(I18n::tr("System changes when UWF is first enabled"), this);
  impact->setObjectName(QStringLiteral("aboutUwfImpact"));
  impact->setContent(disclosureText(I18n::tr("<p>Windows disables paging files, System Restore, SuperFetch, file indexing, disk defragmentation, and fast "
                                             "startup. It also sets the BCD bootstatuspolicy to ignoreallfailures.</p><p>You can adjust these settings "
                                             "afterwards. For example, move the paging file to an unprotected volume before enabling paging again.</p>"),
                                    impact));
  layout->addWidget(impact);
  auto* license = new Disclosure(I18n::tr("License and copyright"), this);
  license->setObjectName(QStringLiteral("aboutLicense"));
  license->setContent(disclosureText(
      I18n::tr(
          "<p>Released under the <a href=\"https://www.gnu.org/licenses/gpl-3.0.html\">GNU General Public License v3.0</a>. Full terms are in the LICENSE file "
          "included with the application.</p><p>You may redistribute or modify it under GPL v3. The software is provided as is, without any warranty.</p>"),
      license));
  layout->addWidget(license);
  auto* copyright = new TextLabel(QStringLiteral("Copyright © 2026 HsingYun · iakext@gmail.com"), TextStyle::Eyebrow, this);
  copyright->setColorRole(design::Color::Faint);
  layout->addWidget(copyright);
  layout->addStretch();
  auto* leading = new QDialogButtonBox(this);
  auto* system = leading->addButton(I18n::tr("System information"), QDialogButtonBox::ActionRole);
  system->setIcon(QIcon(QStringLiteral(":/icons/service.svg")));
  system->setObjectName(QStringLiteral("aboutSystemInformationButton"));
  connect(system, &QPushButton::clicked, this, &AboutDialog::systemInformationRequested);
  auto* trailing = new QDialogButtonBox(this);
  auto* copy = trailing->addButton(I18n::tr("Copy version"), QDialogButtonBox::ActionRole);
  copy->setIcon(QIcon(QStringLiteral(":/icons/copy.svg")));
  setButtonRole(copy, ButtonRole::Quiet);
  connect(copy, &QPushButton::clicked, this, [] {
    const QString architecture = QSysInfo::buildCpuArchitecture() == QLatin1String("x86_64") ? QStringLiteral("x64") : QSysInfo::buildCpuArchitecture();
    static_cast<void>(writeClipboardText(
        QStringLiteral("UWF Manager %1 · Qt %2 · %3").arg(QString::fromLatin1(UWF_VER_STRING), QString::fromLatin1(qVersion()), architecture)));
  });
  m_saveConfigButton = trailing->addButton(I18n::tr("Export interface settings"), QDialogButtonBox::ActionRole);
  m_saveConfigButton->setObjectName(QStringLiteral("aboutSaveConfigButton"));
  m_saveConfigButton->setIcon(QIcon(QStringLiteral(":/icons/export.svg")));
  setButtonRole(m_saveConfigButton, ButtonRole::Quiet);
  m_saveConfigButton->setToolTip(I18n::tr("Save the current theme, language, and overlay widget visibility to UWF.ini beside this application."));
  setToolTipRequired(m_saveConfigButton, true);
  m_saveConfigButton->setEnabled(false);
  connect(m_saveConfigButton, &QPushButton::clicked, this, &AboutDialog::configurationExportRequested);
  frame->setActions(trailing, leading);
}
void AboutDialog::setConfigurationExportEnabled(bool enabled) { m_saveConfigButton->setEnabled(enabled); }
void AboutDialog::showConfigurationResult(const presentation::UserConfigExportViewModel::Result& result) {
  m_saveConfigButton->setEnabled(true);
  using Outcome = app::TextFileCreationResult::Outcome;
  const auto path = result.path.isEmpty() ? QStringLiteral("UWF.ini") : QDir::toNativeSeparators(result.path);
  switch (result.outcome) {
    case Outcome::Created: {
      QString message = I18n::tr("Saved the current interface settings to:\n%1").arg(path);
      if (result.locationProtection == presentation::FileLocationProtection::CommitAvailable) {
        message += QStringLiteral("\n\n") +
                   I18n::tr(
                       "This folder is on a UWF-protected volume, so UWF.ini was written to the overlay. Commit UWF.ini to disk to keep it after "
                       "restarting (adding a file exclusion only takes effect after restarting).");
      } else if (result.locationProtection == presentation::FileLocationProtection::CommitUnavailable) {
        message +=
            QStringLiteral("\n\n") + I18n::tr(
                                         "This folder is on a UWF-protected volume, so UWF.ini was written to the overlay and will be lost after restarting. "
                                         "Individual file commits are unavailable for this location; copy UWF.ini to an unprotected volume before restarting.");
      }
      dialogs::information(this, I18n::tr("Interface settings saved"), message);
      break;
    }
    case Outcome::AlreadyExists:
      dialogs::information(this, I18n::tr("Export interface settings"), I18n::tr("UWF.ini already exists. The existing file was not changed:\n%1").arg(path));
      break;
    case Outcome::Failed:
      dialogs::warning(this, I18n::tr("Export failed"),
                       I18n::tr("Could not save UWF.ini:\n%1\n%2")
                           .arg(path, result.error.isEmpty() ? I18n::tr("The operation failed with an unknown error.") : result.error));
      break;
  }
}
}  // namespace uwf::ui
#include "moc_AboutDialog.cpp"
