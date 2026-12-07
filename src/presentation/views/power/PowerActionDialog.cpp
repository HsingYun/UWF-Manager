// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#include "presentation/views/power/PowerActionDialog.h"

#include <QDialogButtonBox>
#include <QHBoxLayout>
#include <QIcon>
#include <QLineEdit>
#include <QLocale>
#include <QPointer>
#include <QProgressBar>
#include <QPushButton>
#include <QTextBlockFormat>
#include <QTextCharFormat>
#include <QTextCursor>
#include <QVBoxLayout>
#include <algorithm>
#include <limits>
#include <optional>
#include <utility>

#include "presentation/appearance/I18n.h"
#include "presentation/controls/feedback/BusyIndicator.h"
#include "presentation/controls/feedback/ContentHintBox.h"
#include "presentation/controls/feedback/Notice.h"
#include "presentation/controls/layout/AlignedGraphic.h"
#include "presentation/controls/layout/Surface.h"
#include "presentation/controls/layout/VerticalScrollArea.h"
#include "presentation/controls/navigation/Disclosure.h"
#include "presentation/controls/text/IconView.h"
#include "presentation/controls/text/TextLabel.h"
#include "presentation/design/theme/DesignProperties.h"
#include "presentation/design/theme/DesignSystem.h"
#include "presentation/dialogs/DialogAppearance.h"
#include "presentation/dialogs/DialogLayout.h"
#include "presentation/dialogs/Dialogs.h"
#include "presentation/dialogs/ModalExecution.h"
#include "presentation/dialogs/PanelDialog.h"
#include "presentation/viewmodels/common/PresentationTiming.h"
#include "presentation/viewmodels/power/PowerDialogViewModel.h"
#include "presentation/viewmodels/staging/FileStagingResultText.h"

namespace uwf::ui {
namespace {
void renderStagingFailureDetails(ContentHintBox& details, TextLabel& summary, TextLabel& remaining, const app::PowerStagingProgress& status) {
  summary.hide();
  remaining.hide();
  if (!status.failureResult || status.failureResult->succeeded()) {
    details.setPlainText(status.failureDetails.isEmpty() ? I18n::tr("No additional error details were provided.") : status.failureDetails);
    return;
  }

  const auto view = presentation::fileStagingResultText(*status.failureResult);
  summary.setText(view.summary);
  summary.show();
  remaining.setText(view.remainingFailures);
  remaining.setVisible(!view.remainingFailures.isEmpty());
  details.clear();
  QTextCursor cursor(details.document());
  cursor.beginEditBlock();
  bool first = true;
  const auto addParagraph = [&](const QString& text, const int gap, const bool path) {
    QTextBlockFormat block;
    block.setTopMargin(gap);
    block.setBottomMargin(0);
    QTextCharFormat character;
    auto font = DesignSystem::defaultFont();
    font.setPixelSize(12);
    if (path) font.setFamilies(DesignSystem::monospaceFamilies());
    character.setFont(font);
    character.setForeground(DesignSystem::instance().color(path ? design::Color::Text : design::Color::Muted));
    if (first) {
      cursor.setBlockFormat(block);
      cursor.setCharFormat(character);
      first = false;
    } else {
      cursor.insertBlock(block, character);
    }
    cursor.insertText(text);
  };
  for (const auto& failure : view.failures) {
    addParagraph(failure.target, first ? 0 : 12, true);
    addParagraph(failure.reason, 4, false);
  }
  cursor.endEditBlock();
  cursor.movePosition(QTextCursor::Start);
  details.setTextCursor(cursor);
}

bool confirmDirectPower(QWidget* parent, const bool shutdown) {
  return dialogs::confirm(parent, {shutdown ? I18n::tr("Direct shutdown?") : I18n::tr("Direct restart?"),
                                   shutdown ? I18n::tr("Staged files will not be committed. Uncommitted changes may be lost after shutdown.")
                                            : I18n::tr("Staged files will not be committed. Uncommitted changes may be lost after restart."),
                                   shutdown ? I18n::tr("Direct shutdown") : I18n::tr("Direct restart"), DialogAction::Destructive});
}

class PowerWarningNote final : public QWidget {
 public:
  explicit PowerWarningNote(const QString& text, QWidget* parent) : QWidget(parent), m_text(new TextLabel(text, TextStyle::Caption, this)) {
    setObjectName(QStringLiteral("powerWarningNote"));
    auto* row = new QHBoxLayout(this);
    row->setContentsMargins(0, 0, 0, 0);
    row->setSpacing(9);
    m_icon = new IconView(QIcon(QStringLiteral(":/icons/status_warning.svg")), 17, design::Color::Muted, this);
    m_icon->setObjectName(QStringLiteral("powerWarningIcon"));
    m_text->setObjectName(QStringLiteral("powerWarningText"));
    m_text->setColorRole(design::Color::Muted);
    m_text->setWordWrap(true);
    m_text->setLineHeight(1.7);
    m_text->setAlignment(Qt::AlignLeading | Qt::AlignTop);
    row->addWidget(new AlignedGraphic(m_icon, m_text, this));
    row->addWidget(m_text, 1);
  }
  TextLabel* textLabel() const { return m_text; }
  IconView* iconView() const { return m_icon; }

 private:
  IconView* m_icon;
  TextLabel* m_text;
};

int totalEmphasisPixelSize(const presentation::PowerDialogViewModel::TotalEmphasis emphasis) {
  using Emphasis = presentation::PowerDialogViewModel::TotalEmphasis;
  switch (emphasis) {
    case Emphasis::Compact:
      return 15;
    case Emphasis::Standard:
      return 20;
    case Emphasis::Hero:
      return 30;
  }
  return 20;
}

class PowerActionDialog final : public PanelDialog {
 public:
  PowerActionDialog(presentation::PowerDialogViewModel& viewModel, const bool shutdown, QWidget* parent)
      : PanelDialog(parent), m_viewModel(viewModel), m_shutdown(shutdown) {
    const auto safeText = m_shutdown ? I18n::tr("Safe shutdown") : I18n::tr("Safe restart");
    const auto icon = QIcon(m_shutdown ? QStringLiteral(":/icons/shutdown.svg") : QStringLiteral(":/icons/restart.svg"));
    setObjectName(QStringLiteral("powerConfirmDialog"));
    setWindowTitle(safeText);
    setHeaderStyle(DialogWindow::HeaderStyle::Power);
    setHeaderIcon(icon);
    setDescription(m_shutdown ? I18n::tr("Commit staged files to disk, then shut down.") : I18n::tr("Commit staged files to disk, then restart."));

    auto* frame = new DialogLayout(this, DialogContent::Scrollable, QSize(588, 500), QSize(480, 0));
    frame->scrollArea()->setObjectName(QStringLiteral("powerConfirmationScroll"));
    m_layout = frame->body();
    m_layout->setContentsMargins(32, 0, 32, 24);
    m_layout->setSpacing(18);

    buildSummaryCard();
    m_note = new PowerWarningNote(m_shutdown ? I18n::tr("Only staged files are committed automatically. Other uncommitted changes may be lost after shutdown.")
                                             : I18n::tr("Only staged files are committed automatically. Other uncommitted changes may be lost after restart."),
                                  this);
    m_layout->addWidget(m_note);
    m_failureNotice = new Notice(this);
    m_failureNotice->setTone(Notice::Tone::Warning);
    m_layout->addWidget(m_failureNotice);
    m_failureNotice->hide();
    m_layout->addStretch();

    buildActions(frame, safeText, icon);
    bindViewModel();
    render();
  }

 private:
  void buildSummaryCard() {
    auto* card = new Surface(design::Color::Surface, this);
    card->setObjectName(QStringLiteral("powerSafetyCard"));
    card->setMinimumHeight(132);
    card->setBorder(Qt::LeftEdge | Qt::TopEdge | Qt::RightEdge | Qt::BottomEdge, 6);
    m_summary = new QVBoxLayout(card);
    m_summary->setContentsMargins(19, 17, 19, 17);
    m_summary->setSpacing(0);

    auto* heading = new QHBoxLayout();
    heading->setSpacing(9);
    m_summaryIcon = new IconView(QIcon(QStringLiteral(":/icons/file_staging.svg")), 18, design::Color::Muted, card);
    m_summaryTitle = new TextLabel(I18n::tr("File staging"), TextStyle::Label, card);
    m_summaryTitle->setVerticalReference(TextVerticalReference::FontMetrics);
    auto titleFont = m_summaryTitle->font();
    titleFont.setWeight(QFont::Medium);
    m_summaryTitle->setFont(titleFont);
    heading->addWidget(new AlignedGraphic(m_summaryIcon, m_summaryTitle, card));
    heading->addWidget(m_summaryTitle, 1);
    m_summary->addLayout(heading);
    m_summary->addSpacing(12);

    m_totalsHost = new QWidget(card);
    m_totalsHost->setFixedHeight(42);
    auto* totals = new QHBoxLayout(m_totalsHost);
    totals->setContentsMargins(0, 0, 0, 0);
    totals->setSpacing(8);
    auto* spinner = new BusyIndicator(card);
    spinner->setFixedSize(20, 20);
    m_total = new TextLabel({}, TextStyle::Title, card);
    m_total->setObjectName(QStringLiteral("powerFileCount"));
    m_total->setVerticalReference(TextVerticalReference::FontMetrics);
    m_spinnerHost = new AlignedGraphic(spinner, m_total, m_totalsHost);
    totals->addWidget(m_spinnerHost);
    m_units = new TextLabel(I18n::tr("staged files"), TextStyle::Caption, card);
    m_units->setColorRole(design::Color::Muted);
    m_units->setVerticalReference(TextVerticalReference::FontMetrics);
    totals->addWidget(m_total, 0, Qt::AlignVCenter);
    totals->addWidget(m_units, 0, Qt::AlignBaseline);
    totals->addStretch();
    m_percentage = new TextLabel({}, TextStyle::Caption, card);
    m_percentage->setVerticalReference(TextVerticalReference::FontMetrics);
    m_percentage->setColorRole(design::Color::Muted);
    totals->addWidget(m_percentage);
    m_summary->addWidget(m_totalsHost);
    m_summary->addSpacing(3);

    m_detail = new TextLabel({}, TextStyle::Caption, card);
    m_detail->setObjectName(QStringLiteral("powerStagingDetail"));
    m_detail->setColorRole(design::Color::Muted);
    m_detail->setWordWrap(true);
    m_detail->setVerticalReference(TextVerticalReference::FontMetrics);
    m_summary->addWidget(m_detail);

    m_progressArea = new QWidget(card);
    auto* progressLayout = new QVBoxLayout(m_progressArea);
    progressLayout->setContentsMargins(0, 18, 0, 0);
    progressLayout->setSpacing(12);
    m_progress = new QProgressBar(m_progressArea);
    m_progress->setObjectName(QStringLiteral("powerStagingProgress"));
    m_progress->setTextVisible(false);
    m_progress->setFixedHeight(4);
    progressLayout->addWidget(m_progress);
    m_currentPath = new QLineEdit(m_progressArea);
    m_currentPath->setObjectName(QStringLiteral("powerStagingCurrentPath"));
    m_currentPath->setLayoutDirection(Qt::LeftToRight);
    m_currentPath->setReadOnly(true);
    m_currentPath->setFrame(false);
    setPlainPathField(m_currentPath, true);
    auto pathFont = m_currentPath->font();
    pathFont.setFamilies(DesignSystem::monospaceFamilies());
    pathFont.setPixelSize(11);
    m_currentPath->setFont(pathFont);
    progressLayout->addWidget(m_currentPath);
    m_summary->addWidget(m_progressArea);

    m_failureDisclosure = new Disclosure(I18n::tr("View failure details"), card);
    m_failureDisclosure->setObjectName(QStringLiteral("powerFailureDisclosure"));
    auto* failureHost = new QWidget(m_failureDisclosure);
    auto* failureLayout = new QVBoxLayout(failureHost);
    failureLayout->setContentsMargins(0, 12, 0, 0);
    auto* failureSurface = new Surface(design::Color::Surface, failureHost);
    failureSurface->setBorder(Qt::LeftEdge | Qt::TopEdge | Qt::RightEdge | Qt::BottomEdge, 5);
    auto* failureTextLayout = new QVBoxLayout(failureSurface);
    failureTextLayout->setContentsMargins(16, 10, 16, 10);
    failureTextLayout->setSpacing(10);
    m_failureSummary = new TextLabel({}, TextStyle::Caption, failureSurface);
    m_failureSummary->setColorRole(design::Color::Muted);
    m_failureSummary->setWordWrap(true);
    m_failureSummary->setLineHeight(1.65);
    failureTextLayout->addWidget(m_failureSummary);
    m_failureDetails = new ContentHintBox(failureSurface);
    m_failureDetails->setObjectName(QStringLiteral("powerStagingFailureDetails"));
    m_failureDetails->setTextInteractionFlags(Qt::TextSelectableByMouse | Qt::TextSelectableByKeyboard);
    auto failureFont = m_failureDetails->font();
    failureFont.setFamilies(DesignSystem::monospaceFamilies());
    failureFont.setPixelSize(12);
    m_failureDetails->setFont(failureFont);
    m_failureDetails->setLineHeight(20);
    // Keep the complete wrapped document in the body; DialogLayout owns vertical overflow.
    failureTextLayout->addWidget(m_failureDetails);
    m_remainingFailures = new TextLabel({}, TextStyle::Caption, failureSurface);
    m_remainingFailures->setColorRole(design::Color::Muted);
    m_remainingFailures->setWordWrap(true);
    m_remainingFailures->setLineHeight(1.65);
    failureTextLayout->addWidget(m_remainingFailures);
    failureLayout->addWidget(failureSurface);
    m_failureDisclosure->setContent(failureHost);
    m_summary->addWidget(m_failureDisclosure);
    m_layout->addWidget(card);
  }

  void buildActions(DialogLayout* frame, const QString& safeText, const QIcon& icon) {
    const auto directText = m_shutdown ? I18n::tr("Direct shutdown") : I18n::tr("Direct restart");
    auto* buttons = new QDialogButtonBox(this);
    m_actionButton = new QPushButton(safeText, this);
    m_actionButton->setIcon(icon);
    m_actionButton->setObjectName(m_shutdown ? QStringLiteral("dangerBtn") : QStringLiteral("restartBtn"));
    setButtonPaddingX(m_actionButton, 16);
    setDialogAction(m_actionButton, DialogAction::Primary);
    buttons->addButton(m_actionButton, QDialogButtonBox::AcceptRole);
    m_cancelButton = buttons->addButton(I18n::tr("Cancel"), QDialogButtonBox::RejectRole);

    m_leading = new QDialogButtonBox(this);
    m_directButton = m_leading->addButton(directText + QChar(0x2026), QDialogButtonBox::ActionRole);
    m_directButton->setObjectName(m_shutdown ? QStringLiteral("directShutdownBtn") : QStringLiteral("directRestartBtn"));
    setButtonRole(m_directButton, ButtonRole::DangerQuiet);
    setButtonPaddingX(m_directButton, 5);
    auto font = m_directButton->font();
    font.setPixelSize(12);
    m_directButton->setFont(font);
    m_directButton->setAutoDefault(false);
    m_directButton->setToolTip(m_shutdown ? I18n::tr("Direct shutdown skips staged file commits.") : I18n::tr("Direct restart skips staged file commits."));
    connect(m_directButton, &QPushButton::clicked, this, [this] {
      const QPointer<PowerActionDialog> self(this);
      m_viewModel.beginDirectConfirmation();
      const bool confirmed = confirmDirectPower(this, m_shutdown);
      if (!self) return;
      if (confirmed)
        m_viewModel.confirmDirect();
      else
        m_viewModel.cancelDirectConfirmation();
    });

    auto* leadingHost = new QWidget(this);
    auto* leadingLayout = new QHBoxLayout(leadingHost);
    leadingLayout->setContentsMargins(0, 0, 0, 0);
    leadingLayout->setSpacing(8);
    leadingLayout->addWidget(m_leading);
    m_footerInfo = new QWidget(leadingHost);
    auto* footerInfoLayout = new QHBoxLayout(m_footerInfo);
    footerInfoLayout->setContentsMargins(0, 0, 0, 0);
    footerInfoLayout->setSpacing(8);
    m_footerIcon = new IconView(QIcon(QStringLiteral(":/icons/lock.svg")), 14, design::Color::Muted, m_footerInfo);
    m_footerText = new TextLabel({}, TextStyle::Caption, m_footerInfo);
    m_footerText->setColorRole(design::Color::Muted);
    footerInfoLayout->addWidget(m_footerIcon);
    footerInfoLayout->addWidget(m_footerText);
    leadingLayout->addWidget(m_footerInfo);
    m_footerInfo->hide();

    frame->setActions(buttons, leadingHost);
    m_actionButton->setAutoDefault(false);
    m_cancelButton->setDefault(true);
    m_cancelButton->setFocus(Qt::OtherFocusReason);
    connect(m_cancelButton, &QPushButton::clicked, this, &QDialog::reject);
    connect(m_actionButton, &QPushButton::clicked, &m_viewModel, &presentation::PowerDialogViewModel::confirm);
  }

  void bindViewModel() {
    connect(&m_viewModel, &presentation::PowerDialogViewModel::accepted, this, &QDialog::accept);
    connect(&m_viewModel, &presentation::PowerDialogViewModel::preparationReady, this, &PowerActionDialog::render);
    connect(&m_viewModel, &presentation::PowerDialogViewModel::preparationBegan, this, &PowerActionDialog::render);
    connect(&m_viewModel, &presentation::PowerDialogViewModel::progressChanged, this, [this](const app::PowerStagingProgress&) { render(); });
    connect(&m_viewModel, &presentation::PowerDialogViewModel::stagingBegan, this, &PowerActionDialog::render);
    connect(&m_viewModel, &presentation::PowerDialogViewModel::failureObserved, this, [this](const app::PowerStagingProgress& status) {
      m_lastFailureStatus = status;
      renderStagingFailureDetails(*m_failureDetails, *m_failureSummary, *m_remainingFailures, status);
      render();
      m_failureDisclosure->setOpen(!m_viewModel.canContinueAfterStagingFailure());
      m_cancelButton->setDefault(true);
      m_cancelButton->setFocus(Qt::OtherFocusReason);
    });
    connect(&DesignSystem::instance(), &DesignSystem::changed, this, [this] {
      if (m_lastFailureStatus) renderStagingFailureDetails(*m_failureDetails, *m_failureSummary, *m_remainingFailures, *m_lastFailureStatus);
    });
  }

  void setTotal(const QString& value, const presentation::PowerDialogViewModel::TotalEmphasis emphasis) {
    const int size = totalEmphasisPixelSize(emphasis);
    m_total->setText(value);
    auto font = m_total->font();
    font.setPixelSize(size);
    font.setWeight(size <= 16 ? QFont::Normal : QFont::DemiBold);
    font.setLetterSpacing(QFont::AbsoluteSpacing, emphasis == presentation::PowerDialogViewModel::TotalEmphasis::Hero ? -.6 : 0);
    m_total->setFont(font);
  }

  void render() {
    const auto view = m_viewModel.presentationState();
    if (view.failureLayout && !m_failureLayoutApplied) {
      m_failureLayoutApplied = true;
      m_layout->setSpacing(12);
      m_summary->setContentsMargins(19, 12, 19, 12);
    }
    setWindowTitle(view.windowTitle);
    setDescription(view.description);
    setHeaderIcon(QIcon(view.headerIcon));
    setRejectionEnabled(view.rejectionEnabled);
    m_summaryIcon->setIcon(QIcon(view.summaryIcon));
    m_summaryTitle->setText(view.summaryTitle);
    m_spinnerHost->setVisible(view.spinnerVisible);
    m_totalsHost->setVisible(view.totalsVisible);
    m_total->setColorRole(view.totalMuted ? design::Color::Muted : design::Color::Text);
    setTotal(view.totalText, view.totalEmphasis);
    m_units->setText(view.unitsText);
    m_units->setVisible(view.unitsVisible);
    m_detail->setText(view.detailText);
    m_detail->setVisible(view.detailVisible);
    m_progress->setRange(0, view.progressMaximum);
    m_progress->setValue(view.progressValue);
    m_progress->setVisible(view.progressVisible);
    m_progressArea->setVisible(view.progressVisible);
    m_percentage->setText(view.percentageText);
    m_percentage->setVisible(view.percentageVisible);
    if (!view.currentPath.isEmpty() && m_currentPath->text() != view.currentPath) {
      m_currentPath->setText(view.currentPath);
      m_currentPath->setToolTip(view.currentPath);
      m_currentPath->setCursorPosition(0);
    }
    m_currentPath->setVisible(view.currentPathVisible);
    m_failureDisclosure->setVisible(view.failureDisclosureVisible);
    m_note->textLabel()->setText(view.noteText);
    m_note->iconView()->setIcon(QIcon(view.noteIcon));
    m_note->setVisible(view.noteVisible);
    m_failureNotice->setText(view.failureNoticeText);
    m_failureNotice->setVisible(view.failureNoticeVisible);
    m_leading->setVisible(view.leadingVisible);
    m_directButton->setEnabled(view.directEnabled);
    m_directButton->setVisible(view.directVisible);
    if (!view.footerIcon.isEmpty()) m_footerIcon->setIcon(QIcon(view.footerIcon));
    m_footerText->setText(view.footerText);
    m_footerInfo->setVisible(view.footerInfoVisible);
    m_actionButton->setText(view.actionText);
    m_actionButton->setIcon(view.actionIcon.isEmpty() ? QIcon{} : QIcon(view.actionIcon));
    if (view.actionDestructive && !m_actionDestructiveApplied) {
      m_actionDestructiveApplied = true;
      setDialogAction(m_actionButton, DialogAction::DestructiveSecondary);
    }
    m_actionButton->setEnabled(view.actionEnabled);
    m_actionButton->setVisible(view.actionVisible);
    m_cancelButton->setText(view.cancelText);
  }

  presentation::PowerDialogViewModel& m_viewModel;
  std::optional<app::PowerStagingProgress> m_lastFailureStatus;
  bool m_shutdown = false;
  bool m_failureLayoutApplied = false;
  bool m_actionDestructiveApplied = false;
  QVBoxLayout* m_layout = nullptr;
  QVBoxLayout* m_summary = nullptr;
  IconView* m_summaryIcon = nullptr;
  TextLabel* m_summaryTitle = nullptr;
  QWidget* m_totalsHost = nullptr;
  QWidget* m_spinnerHost = nullptr;
  TextLabel* m_total = nullptr;
  TextLabel* m_units = nullptr;
  TextLabel* m_percentage = nullptr;
  TextLabel* m_detail = nullptr;
  QWidget* m_progressArea = nullptr;
  QProgressBar* m_progress = nullptr;
  QLineEdit* m_currentPath = nullptr;
  Disclosure* m_failureDisclosure = nullptr;
  TextLabel* m_failureSummary = nullptr;
  ContentHintBox* m_failureDetails = nullptr;
  TextLabel* m_remainingFailures = nullptr;
  PowerWarningNote* m_note = nullptr;
  Notice* m_failureNotice = nullptr;
  QDialogButtonBox* m_leading = nullptr;
  QPushButton* m_directButton = nullptr;
  QWidget* m_footerInfo = nullptr;
  IconView* m_footerIcon = nullptr;
  TextLabel* m_footerText = nullptr;
  QPushButton* m_actionButton = nullptr;
  QPushButton* m_cancelButton = nullptr;
};
}  // namespace

app::PowerActionDialogOutcome runPowerActionDialog(QWidget* parent, app::PowerActionDialogRequest request,
                                                   const std::chrono::milliseconds minimumPreparationDuration) {
  const bool shutdown = request.action == app::PowerAction::Shutdown;
  const bool direct = request.mode == app::PowerActionDialogMode::Direct;
  presentation::PowerDialogViewModel viewModel(std::move(request), minimumPreparationDuration);
  if (direct) {
    viewModel.start();
    const bool confirmed = confirmDirectPower(parent, shutdown);
    if (confirmed) viewModel.confirmDirect();
    return viewModel.finish(confirmed);
  }
  OwnedModal<PowerActionDialog> dialog(viewModel, shutdown, parent);
  viewModel.start();
  return viewModel.finish(dialog->exec() == QDialog::Accepted);
}
}  // namespace uwf::ui
