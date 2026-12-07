// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#include "presentation/views/configuration/importing/ImportDialog.h"

#include <QCheckBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDir>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QIcon>
#include <QPointer>
#include <QPushButton>
#include <QScopeGuard>
#include <QStringList>
#include <QStyle>
#include <QTabWidget>
#include <QTableView>
#include <QTextBlock>
#include <QVBoxLayout>
#include <algorithm>
#include <utility>

#include "presentation/appearance/I18n.h"
#include "presentation/controls/clipboard/ClipboardText.h"
#include "presentation/controls/feedback/ContentHintBox.h"
#include "presentation/controls/inputs/CodeEditor.h"
#include "presentation/controls/layout/AlignedGraphic.h"
#include "presentation/controls/layout/FlowLayout.h"
#include "presentation/controls/layout/Surface.h"
#include "presentation/controls/navigation/TabView.h"
#include "presentation/controls/tables/ResponsiveTableView.h"
#include "presentation/controls/text/IconView.h"
#include "presentation/controls/text/TextLabel.h"
#include "presentation/design/theme/DesignProperties.h"
#include "presentation/design/theme/DesignSystem.h"
#include "presentation/dialogs/DialogAppearance.h"
#include "presentation/dialogs/DialogLayout.h"
#include "presentation/dialogs/Dialogs.h"
#include "presentation/dialogs/InformationDialog.h"
#include "presentation/dialogs/ModalExecution.h"
#include "presentation/models/ItemRoles.h"

namespace uwf::ui {

namespace {

using RecommendedSection = presentation::ImportViewModel::RecommendedSection;

int chooseDefaultRuleSections(const QList<presentation::ImportViewModel::RecommendedGroup>& groups, QWidget* parent) {
  OwnedModal<PanelDialog> dlg(parent);
  dlg->setWindowTitle(I18n::tr("Choose recommended configuration"));
  auto* frame = new DialogLayout(dlg.get(), DialogContent::Scrollable, QSize(580, 0), QSize(400, 0));
  auto* layout = frame->body();

  auto* hint = new TextLabel(I18n::tr("Select the recommended configuration groups to append. You can review or delete individual commands before importing."),
                             TextStyle::Body, dlg.get());
  hint->setWordWrap(true);
  layout->addWidget(hint);

  auto* sourceHint = new TextLabel(I18n::tr("From Microsoft official documentation."), TextStyle::Body, dlg.get());
  sourceHint->setWordWrap(true);
  sourceHint->setColorRole(design::Color::Muted);
  layout->addWidget(sourceHint);

  QList<std::pair<RecommendedSection, QCheckBox*>> checks;
  for (const auto& group : groups) {
    auto* check = new QCheckBox(group.title, dlg.get());
    check->setChecked(true);
    layout->addWidget(check);
    checks.append({group.section, check});
  }

  auto* btns = new QDialogButtonBox(dlg.get());
  auto* okBtn = btns->addButton(I18n::tr("OK"), QDialogButtonBox::AcceptRole);
  auto* cancelBtn = btns->addButton(I18n::tr("Cancel"), QDialogButtonBox::RejectRole);
  setDialogAction(okBtn, DialogAction::Primary);
  frame->setActions(btns);

  const auto updateOk = [checks, okBtn] { okBtn->setEnabled(std::ranges::any_of(checks, [](const auto& item) { return item.second->isChecked(); })); };
  for (const auto& item : std::as_const(checks)) QObject::connect(item.second, &QCheckBox::toggled, dlg.get(), [updateOk](bool) { updateOk(); });
  QObject::connect(okBtn, &QPushButton::clicked, dlg.get(), &QDialog::accept);
  QObject::connect(cancelBtn, &QPushButton::clicked, dlg.get(), &QDialog::reject);
  updateOk();

  if (dlg->exec() != QDialog::Accepted || !dlg) return 0;

  int sections = 0;
  for (const auto& [section, check] : std::as_const(checks))
    if (check->isChecked()) sections |= section;
  return sections;
}

void appendTextBlock(CodeEditor* target, const QString& block) {
  auto cursor = target->textCursor();
  cursor.movePosition(QTextCursor::End);
  cursor.beginEditBlock();
  if (!cursor.atBlockStart()) cursor.insertBlock();
  cursor.insertText(block);
  cursor.endEditBlock();
  target->setTextCursor(cursor);
}

void appendDefaultRules(QWidget* parent, CodeEditor* target, const presentation::ImportViewModel& model) {
  const QPointer guardedTarget(target);
  const int sections = chooseDefaultRuleSections(model.recommendedGroups(), parent);
  if (sections == 0 || !guardedTarget) return;

  appendTextBlock(guardedTarget, model.defaultRulesText(sections));
}

QString readEditorText(const CodeEditor& editor) {
  const auto* document = editor.document();
  if (!document) return {};
  // QTextDocument::toPlainText() rewrites U+00A0 (NBSP) into ASCII space;
  // extract raw text and translate only Qt's block/line break markers.
  QString text = document->toRawText();
  text.replace(QChar::ParagraphSeparator, u'\n');
  text.replace(QChar::LineSeparator, u'\n');
  return text;
}

bool editorHasInput(const CodeEditor& editor) {
  const auto* document = editor.document();
  if (!document || document->isEmpty()) return false;
  for (auto block = document->begin(); block != document->end(); block = block.next()) {
    const auto text = block.text();
    if (std::ranges::any_of(text, [](const QChar ch) { return !ch.isSpace(); })) return true;
  }
  return false;
}

}  // namespace

ImportDialog::ImportDialog(std::shared_ptr<presentation::ImportViewModel> model, dialogs::FileDialogProvider& fileDialogs, QWidget* parent)
    : PanelDialog(parent), m_viewModel(std::move(model)), m_fileDialogs(fileDialogs) {
  setWindowTitle(I18n::tr("Import configuration"));
  setDescription(I18n::tr("Add UWF configuration from a script or text."));
  auto* frame = new DialogLayout(this, DialogContent::Scrollable, QSize(design::panelWidth, design::panelHeight), QSize());
  auto* layout = frame->body();
  auto* pages = new TabView(this);
  pages->setPageHeightMode(TabView::PageHeightMode::CurrentPage);
  m_tabs = pages;
  m_tabs->setDocumentMode(true);
  m_tabs->setObjectName(QStringLiteral("importTabs"));
  auto* editorPage = new QWidget(m_tabs);
  auto* editorLayout = new QVBoxLayout(editorPage);
  editorLayout->setContentsMargins(0, 20, 0, 0);
  editorLayout->setSpacing(20);
  auto* toolbar = new QHBoxLayout();
  toolbar->setSpacing(8);
  auto* loadBtn = new QPushButton(QIcon(QStringLiteral(":/icons/folder.svg")), I18n::tr("Load from file…"), this);
  auto* defaultRulesBtn = new QPushButton(QIcon(QStringLiteral(":/icons/spark.svg")), I18n::tr("Load recommended configuration"), this);
  setButtonRole(defaultRulesBtn, ButtonRole::Quiet);
  for (auto* button : {loadBtn, defaultRulesBtn}) {
    button->setFixedHeight(30);
    auto type = button->font();
    type.setPixelSize(12);
    button->setFont(type);
    toolbar->addWidget(button);
  }
  toolbar->addStretch();
  auto* lineHint = new TextLabel(I18n::tr("One uwfmgr command per line"), TextStyle::Caption, this);
  lineHint->setColorRole(design::Color::Muted);
  toolbar->addWidget(lineHint);
  editorLayout->addLayout(toolbar);

  auto* editor = new Surface(design::Color::Surface, this);
  editor->setBorder(Qt::LeftEdge | Qt::TopEdge | Qt::RightEdge | Qt::BottomEdge, 6);
  editor->setClipContent(true);
  auto* editorStack = new QVBoxLayout(editor);
  editorStack->setContentsMargins(1, 1, 1, 1);
  editorStack->setSpacing(0);
  auto* editorHeading = new Surface(design::Color::Surface, editor);
  editorHeading->setBorder(Qt::BottomEdge);
  editorHeading->setFixedHeight(42);
  auto* editorHeadingRow = new QHBoxLayout(editorHeading);
  editorHeadingRow->setContentsMargins(16, 0, 16, 0);
  auto* editorName = new TextLabel(I18n::tr("uwfmgr commands"), TextStyle::Caption, editorHeading);
  editorName->setObjectName(QStringLiteral("importEditorTitle"));
  editorName->setColorRole(design::Color::Muted);
  editorHeadingRow->setSpacing(8);
  auto* editorIcon = new IconView(QIcon(QStringLiteral(":/icons/code.svg")), 16, design::Color::Muted, editorHeading);
  editorIcon->setObjectName(QStringLiteral("importEditorIcon"));
  editorHeadingRow->addWidget(editorIcon);
  editorHeadingRow->addWidget(editorName);
  editorHeadingRow->addStretch();
  editorHeadingRow->addWidget(new TextLabel(I18n::tr("Editable"), TextStyle::Caption, editorHeading));
  editorStack->addWidget(editorHeading);
  m_text = new CodeEditor(editor);
  m_text->setObjectName(QStringLiteral("importTextEdit"));
  m_text->setPlaceholderText(I18n::tr("Paste commands, or load them from a file…"));
  editorStack->addWidget(m_text, 1);
  auto* editorFooter = new Surface(design::Color::Surface, editor);
  editorFooter->setBorder(Qt::TopEdge);
  editorFooter->setFixedHeight(32);
  auto* meta = new QHBoxLayout(editorFooter);
  meta->setContentsMargins(16, 0, 16, 0);
  meta->addWidget(new TextLabel(QStringLiteral("filter · overlay · volume · file · registry"), TextStyle::Eyebrow, editorFooter));
  meta->addStretch();
  auto* lineCount = new TextLabel({}, TextStyle::Eyebrow, editorFooter);
  meta->addWidget(lineCount);
  editorStack->addWidget(editorFooter);
  editorLayout->addWidget(editor, 1);
  auto* importHint =
      new TextLabel(I18n::tr("Import updates the draft. Confirm the changes in Review and apply to write them to the system."), TextStyle::Caption, this);
  importHint->setColorRole(design::Color::Muted);
  importHint->setObjectName(QStringLiteral("importDraftHint"));
  importHint->setWordWrap(true);
  auto* hintRow = new QHBoxLayout();
  hintRow->setSpacing(9);
  auto* hintIcon = new IconView(QIcon(QStringLiteral(":/icons/info.svg")), 17, design::Color::Muted, this);
  hintIcon->setObjectName(QStringLiteral("importDraftHintIcon"));
  hintRow->addWidget(new AlignedGraphic(hintIcon, importHint, this));
  hintRow->addWidget(importHint, 1);
  editorLayout->addLayout(hintRow);

  auto* reportPage = new QWidget(m_tabs);
  auto* reportLayout = new QVBoxLayout(reportPage);
  reportLayout->setContentsMargins(0, 20, 0, 0);
  reportLayout->setSpacing(20);
  m_summary = new QWidget(reportPage);
  auto* summaryFlow = new FlowLayout(m_summary);
  summaryFlow->setContentsMargins(0, 0, 0, 0);
  summaryFlow->setSpacing(16);
  const QStringList summaryIcons{QStringLiteral(":/icons/status_success.svg"), QStringLiteral(":/icons/copy.svg"), QStringLiteral(":/icons/info.svg"),
                                 QStringLiteral(":/icons/status_error.svg")};
  const std::array summaryColors{design::Color::Success, design::Color::Muted, design::Color::Warning, design::Color::Danger};
  for (std::size_t index = 0; index < m_summaryLabels.size(); ++index) {
    auto* group = new QWidget(m_summary);
    auto* row = new QHBoxLayout(group);
    row->setContentsMargins(0, 0, 0, 0);
    row->setSpacing(6);
    auto* icon = new IconView(QIcon(summaryIcons[static_cast<qsizetype>(index)]), 15, summaryColors[index], group);
    icon->setObjectName(QStringLiteral("importSummaryIcon%1").arg(index));
    m_summaryLabels[index] = new TextLabel({}, TextStyle::Caption, group);
    m_summaryLabels[index]->setObjectName(QStringLiteral("importSummaryText%1").arg(index));
    m_summaryLabels[index]->setColorRole(summaryColors[index]);
    row->addWidget(new AlignedGraphic(icon, m_summaryLabels[index], group));
    row->addWidget(m_summaryLabels[index]);
    summaryFlow->addWidget(group);
  }
  reportLayout->addWidget(m_summary);
  auto* reportSurface = new Surface(design::Color::Surface, reportPage);
  reportSurface->setBorder(Qt::LeftEdge | Qt::TopEdge | Qt::RightEdge | Qt::BottomEdge, 6);
  reportSurface->setClipContent(true);
  auto* reportStack = new QVBoxLayout(reportSurface);
  reportStack->setContentsMargins(1, 1, 1, 1);
  m_report = new ResponsiveTableView({{design::importLineWidth}, {design::importStatusWidth}, {180, .48}, {180}}, reportSurface);
  m_report->setObjectName(QStringLiteral("importResultsTable"));
  m_report->setModel(m_viewModel.get());
  m_report->verticalHeader()->setDefaultSectionSize(design::importRowHeight);
  reportStack->addWidget(m_report);
  reportLayout->addWidget(reportSurface, 1);
  auto* reportHint =
      new TextLabel(I18n::tr("The list shows command results for the configuration draft. Select a row to view the complete command and details."),
                    TextStyle::Caption, reportPage);
  reportHint->setWordWrap(true);
  reportHint->setColorRole(design::Color::Muted);
  reportLayout->addWidget(reportHint);
  connect(m_report, &QTableView::clicked, this, [this](const QModelIndex& index) {
    // When single-click activation is enabled, activated() fires for the same click.
    if (!m_report->style() || !m_report->style()->styleHint(QStyle::SH_ItemView_ActivateItemOnSingleClick, nullptr, m_report)) showResult(index);
  });
  connect(m_report, &QTableView::activated, this, &ImportDialog::showResult);
  m_tabs->addTab(editorPage, I18n::tr("Edit commands"));
  m_tabs->addTab(reportPage, I18n::tr("Import results"));
  m_tabs->setTabCount(1, m_viewModel->totals().total());
  layout->addWidget(m_tabs, 1);

  auto* buttons = new QDialogButtonBox(this);
  m_importBtn = new QPushButton(QIcon(QStringLiteral(":/icons/import.svg")), I18n::tr("Import configuration"), this);
  m_importBtn->setObjectName(QStringLiteral("primaryBtn"));
  setDialogAction(m_importBtn, DialogAction::Primary);
  m_importBtn->setEnabled(false);
  m_closeBtn = new QPushButton(I18n::tr("Close"), this);
  buttons->addButton(m_importBtn, QDialogButtonBox::AcceptRole);
  buttons->addButton(m_closeBtn, QDialogButtonBox::RejectRole);
  auto* footerHint = new QWidget(this);
  footerHint->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
  auto* footerRow = new QHBoxLayout(footerHint);
  footerRow->setContentsMargins(0, 0, 0, 0);
  footerRow->setSpacing(8);
  auto* footerIcon = new IconView(QIcon(QStringLiteral(":/icons/lock.svg")), 16, design::Color::Muted, footerHint);
  footerIcon->setObjectName(QStringLiteral("importFooterIcon"));
  footerRow->addWidget(footerIcon);
  auto* footerText = new TextLabel(I18n::tr("Not written to the system"), TextStyle::Caption, footerHint);
  footerText->setObjectName(QStringLiteral("importFooterText"));
  footerText->setColorRole(design::Color::Muted);
  footerRow->addWidget(footerText, 1);
  frame->setActions(buttons, footerHint);
  const auto updateAvailability = [this, loadBtn, defaultRulesBtn] {
    loadBtn->setEnabled(m_viewModel->canLoadFiles());
    defaultRulesBtn->setEnabled(!m_viewModel->busy());
    m_text->setReadOnly(m_viewModel->busy());
    renderActions();
  };
  connect(m_viewModel.get(), &presentation::ImportViewModel::availabilityChanged, this, updateAvailability);
  connect(m_viewModel.get(), &presentation::ImportViewModel::warningRaised, this,
          [this](const QString& title, const QString& body) { dialogs::warning(this, title, body); });
  connect(m_viewModel.get(), &presentation::ImportViewModel::textBlockReady, this, [this](const QString& block) { appendTextBlock(m_text, block); });
  connect(m_viewModel.get(), &presentation::ImportViewModel::reportAppended, this, &ImportDialog::renderReport);
  const auto updateLineCount = [this, lineCount] {
    const int lines = m_text->blockCount();
    lineCount->setText(I18n::tr("UTF-8 · %n line(s)", nullptr, lines));
  };
  connect(m_text, &QTextEdit::textChanged, this, [this, updateLineCount] {
    renderActions();
    updateLineCount();
  });
  updateLineCount();
  connect(m_importBtn, &QPushButton::clicked, this, [this] {
    if (m_tabs->currentIndex() == 0)
      onImportClicked();
    else {
      m_reviewRequested = true;
      accept();
    }
  });
  connect(defaultRulesBtn, &QPushButton::clicked, this, [this] { appendDefaultRules(this, m_text, *m_viewModel); });
  connect(loadBtn, &QPushButton::clicked, this, [this] {
    const QPointer self(this);
    const auto paths = m_fileDialogs.openFiles(
        this, {I18n::tr("Choose files containing uwfmgr commands"), QDir::homePath(), I18n::tr("Text files (*.txt *.cmd);;All files (*)")});
    if (self) m_viewModel->loadFiles(paths);
  });
  connect(m_closeBtn, &QPushButton::clicked, this, [this] {
    if (m_tabs->currentIndex() == 1)
      m_tabs->setCurrentIndex(0);
    else
      reject();
  });
  connect(m_tabs, &QTabWidget::currentChanged, this, &ImportDialog::renderActions);
  updateAvailability();
}

void ImportDialog::renderActions() {
  const bool report = m_tabs->currentIndex() == 1;
  m_importBtn->setText(report ? I18n::tr("Preview") : m_viewModel->preparing() ? I18n::tr("Reading state…") : I18n::tr("Import configuration"));
  m_importBtn->setIcon(QIcon(report ? QStringLiteral(":/icons/apply.svg") : QStringLiteral(":/icons/import.svg")));
  m_importBtn->setEnabled(report ? m_viewModel->canReview() : m_viewModel->canImport(editorHasInput(*m_text)));
  m_closeBtn->setText(report ? I18n::tr("Continue editing") : I18n::tr("Close"));
}

void ImportDialog::onImportClicked() { m_viewModel->importText(readEditorText(*m_text)); }

void ImportDialog::showResult(const QModelIndex& index) {
  if (m_showingResult || !index.isValid() || !index.flags().testFlag(Qt::ItemIsSelectable)) return;
  m_showingResult = true;
  const QPointer self(this);
  const auto reset = qScopeGuard([self] {
    if (self) self->m_showingResult = false;
  });
  const auto command = index.siblingAtColumn(2).data(presentation::FullTextRole).toString();
  const auto detail = index.siblingAtColumn(3).data(presentation::FullTextRole).toString();
  OwnedModal<InformationDialog> dialog(this);
  dialog->setObjectName(QStringLiteral("importCommandResultDialog"));
  dialog->setWindowTitle(I18n::tr("Command processing result"));
  dialog->setHeaderStyle(DialogWindow::HeaderStyle::Message);
  auto* frame = new DialogLayout(dialog.get(), DialogContent::Scrollable, QSize(design::messageWidth, 0));
  frame->body()->setSpacing(16);
  auto* explanation = new TextLabel(detail, TextStyle::Description, dialog.get());
  explanation->setWordWrap(true);
  explanation->setColorRole(design::Color::Muted);
  frame->body()->addWidget(explanation);
  auto* code = new Surface(design::Color::Surface, dialog.get());
  code->setBorder(Qt::LeftEdge | Qt::TopEdge | Qt::RightEdge | Qt::BottomEdge, 5);
  auto* layout = new QVBoxLayout(code);
  layout->setContentsMargins(19, 15, 19, 15);
  auto* text = new ContentHintBox(code);
  text->setObjectName(QStringLiteral("importResultCommand"));
  auto font = text->font();
  font.setFamilies(DesignSystem::monospaceFamilies());
  font.setPixelSize(12);
  text->setFont(font);
  text->setLineHeight(22.8);
  text->setPlainText(command);
  layout->addWidget(text);
  frame->body()->addWidget(code);
  auto* buttons = new QDialogButtonBox(dialog.get());
  auto* copy = buttons->addButton(I18n::tr("Copy command"), QDialogButtonBox::ActionRole);
  copy->setIcon(QIcon(QStringLiteral(":/icons/copy.svg")));
  auto* close = buttons->addButton(I18n::tr("Close"), QDialogButtonBox::RejectRole);
  close->setDefault(true);
  close->setFocus();
  connect(copy, &QPushButton::clicked, dialog.get(), [target = QPointer(dialog.get()), command] {
    if (writeClipboardText(command) == ClipboardWriteResult::Submitted && target) target->accept();
  });
  connect(close, &QPushButton::clicked, dialog.get(), &QDialog::reject);
  frame->setActions(buttons);
  dialog->exec();
}

void ImportDialog::renderReport(const QList<app::ImportResult>& rows) {
  m_tabs->setTabCount(1, m_viewModel->totals().total());
  m_summaryLabels[0]->setText(I18n::tr("Imported: %1").arg(m_viewModel->totals().success));
  m_summaryLabels[1]->setText(I18n::tr("Duplicates: %1").arg(m_viewModel->totals().duplicate));
  m_summaryLabels[2]->setText(I18n::tr("Unsupported: %1").arg(m_viewModel->totals().unsupported));
  m_summaryLabels[3]->setText(I18n::tr("Failed: %1").arg(m_viewModel->totals().failed));
  m_summaryLabels[3]->parentWidget()->setVisible(m_viewModel->totals().failed > 0);
  m_summary->show();

  if (m_viewModel->totals().batches > 1) {
    const int separator = m_viewModel->rowCount() - static_cast<int>(rows.size()) - 1;
    if (separator >= 0 && m_viewModel->index(separator, 0).data(presentation::SeparatorRole).toBool())
      m_report->setSpan(separator, 0, 1, m_viewModel->columnCount());
  }

  m_tabs->setCurrentIndex(1);
  renderActions();
  m_report->scrollToBottom();
}

}  // namespace uwf::ui

#include "moc_ImportDialog.cpp"
