// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#include "presentation/views/configuration/exclusions/ManualExclusionDialog.h"

#include <QDialogButtonBox>
#include <QHBoxLayout>
#include <QLineEdit>
#include <QPushButton>
#include <QVBoxLayout>
#include <utility>

#include "presentation/appearance/I18n.h"
#include "presentation/controls/layout/Surface.h"
#include "presentation/controls/text/TextLabel.h"
#include "presentation/design/theme/DesignProperties.h"
#include "presentation/design/theme/DesignSystem.h"
#include "presentation/dialogs/DialogAppearance.h"
#include "presentation/dialogs/DialogLayout.h"
#include "presentation/dialogs/ModalExecution.h"

namespace uwf::ui {

ManualExclusionDialog::ManualExclusionDialog(std::shared_ptr<presentation::ExclusionListViewModel> model, QWidget* parent)
    : PanelDialog(parent), m_viewModel(std::move(model)) {
  const bool file = m_viewModel->kind() == presentation::ExclusionListViewModel::Kind::File;
  setObjectName(QStringLiteral("manualExclusionDialog"));
  setWindowTitle(file ? I18n::tr("Add file exclusion") : I18n::tr("Add registry exclusion"));
  setDescription(file ? I18n::tr("Enter a file or folder path on this volume. Paths that do not exist yet are allowed.")
                      : I18n::tr("Enter a registry key path under HKEY_LOCAL_MACHINE. Keys that do not exist yet are allowed."));

  auto* frame = new DialogLayout(this, DialogContent::Form, QSize(540, 0), QSize(440, 0));
  auto* body = frame->body();
  body->setSpacing(10);

  auto* label = new TextLabel(I18n::tr("Path"), TextStyle::Caption, this);
  label->setColorRole(design::Color::Muted);
  body->addWidget(label);

  m_input = new QLineEdit(this);
  m_input->setObjectName(QStringLiteral("manualExclusionPath"));
  m_input->setLayoutDirection(Qt::LeftToRight);
  m_input->setClearButtonEnabled(true);
  m_input->setFixedHeight(36);
  auto inputFont = m_input->font();
  inputFont.setPixelSize(13);
  inputFont.setFamilies(DesignSystem::monospaceFamilies());
  m_input->setFont(inputFont);
  const QString example = !file                                  ? QStringLiteral("HKLM\\SOFTWARE\\Example")
                          : m_viewModel->driveLetter().isEmpty() ? QStringLiteral("\\Path\\To\\Folder")
                                                                 : m_viewModel->driveLetter() + QStringLiteral("\\Path\\To\\Folder");
  m_input->setPlaceholderText(I18n::tr("Example: %1").arg(example));
  setAccessibleLabel(m_input, label->text());
  label->setBuddy(m_input);
  body->addWidget(m_input);

  auto* previewSurface = new Surface(design::Color::SurfaceSoft, this);
  previewSurface->setBorder(Qt::LeftEdge | Qt::TopEdge | Qt::RightEdge | Qt::BottomEdge, 6);
  previewSurface->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
  auto* previewRow = new QHBoxLayout(previewSurface);
  previewRow->setContentsMargins(12, 8, 12, 8);
  previewRow->setSpacing(10);
  auto* previewCaption = new TextLabel(I18n::tr("Will be added as"), TextStyle::Caption, previewSurface);
  previewCaption->setColorRole(design::Color::Muted);
  previewRow->addWidget(previewCaption, 0, Qt::AlignVCenter);
  m_target = new TextLabel({}, TextStyle::Caption, previewSurface);
  m_target->setObjectName(QStringLiteral("manualExclusionTarget"));
  m_target->setLayoutDirection(Qt::LeftToRight);
  m_target->setElideMode(Qt::ElideMiddle);
  m_target->setVerticalReference(TextVerticalReference::FontMetrics);
  m_target->setTextInteractionFlags(Qt::TextSelectableByMouse);
  auto targetFont = m_target->font();
  targetFont.setFamilies(DesignSystem::monospaceFamilies());
  m_target->setFont(targetFont);
  previewRow->addWidget(m_target, 1, Qt::AlignVCenter);
  body->addWidget(previewSurface);

  m_feedback = new TextLabel({}, TextStyle::Caption, this);
  m_feedback->setObjectName(QStringLiteral("manualExclusionFeedback"));
  m_feedback->setWordWrap(true);
  m_feedback->setLineHeight(1.4);
  m_feedback->setAlignment(Qt::AlignLeading | Qt::AlignTop);
  m_feedback->setMinimumHeight(m_feedback->minimumSizeHint().height() * 3);
  m_feedback->setTextInteractionFlags(Qt::TextSelectableByMouse);
  body->addWidget(m_feedback);

  auto* buttons = new QDialogButtonBox(this);
  m_accept = buttons->addButton(I18n::tr("Add exclusion"), QDialogButtonBox::AcceptRole);
  m_accept->setObjectName(QStringLiteral("manualExclusionAccept"));
  setDialogAction(m_accept, DialogAction::Primary);
  m_accept->setEnabled(false);
  buttons->addButton(I18n::tr("Cancel"), QDialogButtonBox::RejectRole);
  frame->setActions(buttons);

  connect(buttons, &QDialogButtonBox::accepted, this, [this] {
    if (m_accept->isEnabled()) accept();
  });
  connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
  connect(m_input, &QLineEdit::returnPressed, this, [this] {
    if (m_accept->isEnabled()) accept();
  });
  connect(m_input, &QLineEdit::textChanged, this, &ManualExclusionDialog::updateValidation);
  connect(m_viewModel.get(), &presentation::ExclusionListViewModel::stateChanged, this, &ManualExclusionDialog::updateValidation);
  connect(m_viewModel.get(), &presentation::ExclusionListViewModel::editingAvailabilityChanged, this, &ManualExclusionDialog::updateValidation);

  updateValidation();
  m_input->setFocus(Qt::OtherFocusReason);
}

QString ManualExclusionDialog::path() const { return m_input ? m_input->text() : QString{}; }

QString ManualExclusionDialog::guidanceText() const {
  if (m_viewModel->kind() == presentation::ExclusionListViewModel::Kind::Registry)
    return I18n::tr("Registry exclusions must specify a nonempty subkey under HKEY_LOCAL_MACHINE (HKLM).");
  if (!m_viewModel->driveLetter().isEmpty())
    return I18n::tr("Accepts a full path on %1 or a volume-relative path starting with \\.").arg(m_viewModel->driveLetter());
  return I18n::tr("Enter a volume-relative path starting with \\.");
}

void ManualExclusionDialog::updateValidation() {
  using State = presentation::ExclusionListViewModel::ManualPathValidation::State;
  const QString raw = m_input->text();
  const auto validation = m_viewModel->validateManualPath(raw);
  const bool canAdd = m_viewModel->canAdd();
  const bool submittable = canAdd && validation.canSubmit();
  m_accept->setEnabled(submittable);

  if (submittable && !validation.normalizedPath.isEmpty()) {
    m_target->setColorRole(design::Color::Text);
    m_target->setText(validation.normalizedPath);
    m_target->setToolTip(validation.normalizedPath);
  } else {
    m_target->setColorRole(design::Color::Faint);
    m_target->setText(QStringLiteral("—"));
    m_target->setToolTip({});
  }

  if (!canAdd) {
    m_feedback->setColorRole(design::Color::Danger);
    m_feedback->setText(m_viewModel->additionHint());
    return;
  }

  switch (validation.state) {
    case State::Empty:
    case State::Valid:
      m_feedback->setColorRole(design::Color::Muted);
      m_feedback->setText(guidanceText());
      break;
    case State::Warning:
      m_feedback->setColorRole(design::Color::Warning);
      m_feedback->setText(validation.message);
      break;
    case State::Invalid:
      m_feedback->setColorRole(design::Color::Danger);
      m_feedback->setText(validation.message);
      break;
  }
}

std::optional<QString> ManualExclusionDialog::prompt(std::shared_ptr<presentation::ExclusionListViewModel> model, QWidget* parent) {
  OwnedModal<ManualExclusionDialog> dialog(std::move(model), parent);
  if (dialog->exec() != QDialog::Accepted || !dialog) return std::nullopt;
  return dialog->path();
}

}  // namespace uwf::ui

#include "moc_ManualExclusionDialog.cpp"
