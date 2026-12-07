// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#include "presentation/views/configuration/global/GlobalStatusPanel.h"

#include <QComboBox>
#include <QDoubleSpinBox>
#include <QFrame>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QIcon>
#include <QLocale>
#include <QPushButton>
#include <QSignalBlocker>
#include <QSizePolicy>
#include <algorithm>
#include <limits>
#include <utility>

#include "application/localization/OverlayTypeText.h"
#include "presentation/appearance/I18n.h"
#include "presentation/controls/feedback/Notice.h"
#include "presentation/controls/feedback/SegmentedBar.h"
#include "presentation/controls/inputs/ComboBoxSelection.h"
#include "presentation/controls/inputs/IconActionButton.h"
#include "presentation/controls/inputs/NumberBox.h"
#include "presentation/controls/inputs/SelectBox.h"
#include "presentation/controls/inputs/SwitchButton.h"
#include "presentation/controls/layout/AlignedGraphic.h"
#include "presentation/controls/layout/Surface.h"
#include "presentation/controls/text/IconView.h"
#include "presentation/controls/text/TextLabel.h"
#include "presentation/design/theme/DesignProperties.h"
#include "presentation/viewmodels/common/ByteFormat.h"

namespace uwf::ui {

using core::OverlayType;

namespace {

constexpr auto kOverlaySpinMaxMb = std::numeric_limits<uint32_t>::max();
constexpr int kNumberFieldWidth = 111;

// Out-of-range numeric text remains Intermediate until editing commits and clamps it.
class ClampingSpinBox : public NumberBox {
 public:
  using NumberBox::NumberBox;

 protected:
  QValidator::State validate(QString& input, int& pos) const override {
    const auto state = QDoubleSpinBox::validate(input, pos);
    if (state != QValidator::Invalid) return state;
    QString body = stripFix(input);
    if (body.isEmpty()) return QValidator::Intermediate;
    for (QChar c : std::as_const(body))
      if (!c.isDigit()) return QValidator::Invalid;
    return QValidator::Intermediate;
  }

  // Explicit clamping avoids the default fixup restoring the previous value.
  void fixup(QString& input) const override {
    const QString body = stripFix(input);
    bool ok = false;
    double v = body.toDouble(&ok);
    if (!ok) {
      QDoubleSpinBox::fixup(input);
      return;
    }
    if (v > maximum()) v = maximum();
    if (v < minimum()) v = minimum();
    input = prefix() + QString::number(v, 'f', 0) + suffix();
  }

 private:
  [[nodiscard]] QString stripFix(const QString& text) const {
    QString body = text;
    if (!prefix().isEmpty() && body.startsWith(prefix())) body = body.mid(prefix().size());
    if (!suffix().isEmpty() && body.endsWith(suffix())) body = body.left(body.size() - suffix().size());
    return body.trimmed();
  }
};

QComboBox* makeOverlayTypeCombo() {
  auto* c = new SelectBox();
  c->addItem(app::overlayTypeText(OverlayType::RAM), static_cast<int>(OverlayType::RAM));
  c->addItem(app::overlayTypeText(OverlayType::Disk), static_cast<int>(OverlayType::Disk));
  I18n::bind(c, [c] {
    for (int index = 0; index < c->count(); ++index) c->setItemText(index, app::overlayTypeText(static_cast<OverlayType>(c->itemData(index).toInt())));
  });
  return c;
}

TextLabel* makeKey(const char* source) {
  auto* l = I18n::text(new TextLabel({}, TextStyle::Caption), [source] { return I18n::tr(source); });
  l->setColorRole(design::Color::Muted);
  l->setWordWrap(false);
  l->setObjectName("statusKey");
  return l;
}

struct SettingsLayoutMetrics {
  int rowHeight;
  int rowGap;
  int side;
  int headingTop;
  int headingBottom;
  std::optional<int> formBottom;
  int usageTop;
  int usageBottom;
  int captionGap;
  int usageGap;
  int sectionGap;
};
SettingsLayoutMetrics settingsLayoutMetrics(const QSize& size) {
  if (size.height() <= design::smallWindowHeight) return {design::smallSettingsRowHeight, design::smallSettingsRowGap, 11, 6, 4, 8, 7, 8, 0, 6, 8};
  if (size.height() <= design::shortWindowHeight) return {design::compactSettingsRowHeight, design::compactSettingsRowGap, 12, 8, 6, 10, 9, 10, 1, 8, 10};
  return {design::settingsRowHeight, design::settingsRowGap, 14, 13, 10, std::nullopt, 14, 15, 5, 8, 18};
}
}  // namespace

QWidget* GlobalStatusPanel::makeSection(const char* title, QGridLayout* inner, QWidget* hint, QWidget* footer) {
  auto* card = new Surface();
  card->setObjectName(QStringLiteral("statusCard"));
  card->setBorder(Qt::LeftEdge | Qt::TopEdge | Qt::RightEdge | Qt::BottomEdge, 6);
  card->setClipContent(true);
  card->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Minimum);
  auto* stack = new QVBoxLayout(card);
  stack->setContentsMargins(1, 1, 1, 1);
  stack->setSpacing(0);
  auto* heading = new QWidget(card);
  auto* headingRow = new QHBoxLayout(heading);
  headingRow->setContentsMargins(14, 13, 14, 10);
  auto* caption = I18n::text(new TextLabel({}, TextStyle::Section, heading), [title] { return I18n::tr(title); });
  auto type = caption->font();
  type.setPixelSize(12);
  caption->setFont(type);
  caption->setFixedHeight(19);
  headingRow->addWidget(caption, 1);
  if (hint) headingRow->addWidget(hint, 0, Qt::AlignVCenter);
  stack->addWidget(heading);
  auto* form = new QWidget(card);
  form->setLayout(inner);
  inner->setContentsMargins(14, 0, 14, footer ? 15 : 14);
  m_sections.push_back({inner, headingRow, footer ? 15 : 14});
  stack->addWidget(form);
  if (footer) stack->addWidget(footer);
  return card;
}

GlobalStatusPanel::GlobalStatusPanel(std::shared_ptr<presentation::GlobalConfigurationViewModel> model,
                                     std::shared_ptr<presentation::OverlayAdvancedViewModel> overlay, QWidget* parent)
    : QWidget(parent), m_viewModel(std::move(model)), m_overlayPolicy(std::move(overlay)) {
  setObjectName("globalStatusPanel");
  auto* outer = new QVBoxLayout(this);
  m_outerLayout = outer;
  outer->setContentsMargins(0, 0, 0, 0);
  outer->setSpacing(8);

  auto* title = new TextLabel(QString{}, TextStyle::Section, this);
  m_title = title;
  I18n::bind(title, [target = title] { target->setText(I18n::tr("Global settings")); });
  title->setObjectName(QStringLiteral("panelTitle"));
  auto headingFont = title->font();
  headingFont.setPixelSize(15);
  title->setFont(headingFont);
  title->setContentsMargins(7, 0, 0, 0);
  outer->setSpacing(18);
  outer->addWidget(title);
  m_controls = new QWidget(this);
  auto* body = new QVBoxLayout(m_controls);
  m_sectionsLayout = body;
  body->setContentsMargins(0, 0, 0, 0);
  body->setSpacing(18);
  auto* filterGrid = new QGridLayout();
  filterGrid->setHorizontalSpacing(8);
  filterGrid->setVerticalSpacing(design::settingsRowGap);
  filterGrid->setRowMinimumHeight(0, design::settingsRowHeight);
  filterGrid->setRowMinimumHeight(1, design::settingsRowHeight);
  m_filterCur = new TextLabel(QStringLiteral("—"), TextStyle::Caption, this);
  m_filterCur->setObjectName(QStringLiteral("statusCurLabel"));
  m_filterCur->setTextFormat(Qt::PlainText);
  I18n::bind(m_filterCur, [target = m_filterCur] { target->setToolTip(I18n::tr("UWF filter state in the current session (read-only).")); });
  m_filterNext = new SwitchButton(this);
  I18n::bind(m_filterNext, [target = m_filterNext] {
    target->setToolTip(I18n::tr(
        "Enable UWF in the next session. Writes to protected paths are redirected to the overlay; retention across restarts depends on the overlay settings."));
  });
  auto* nextRow = new QHBoxLayout();
  nextRow->setContentsMargins(0, 0, 0, 0);
  nextRow->setSpacing(10);
  m_filterNextText = new TextLabel({}, TextStyle::Eyebrow, this);
  m_filterNextText->setColorRole(design::Color::Muted);
  nextRow->addWidget(m_filterNextText);
  nextRow->addWidget(m_filterNext);
  filterGrid->addWidget(makeKey(QT_TRANSLATE_NOOP("uwf", "Current session")), 0, 0);
  auto* currentState = new QWidget(this);
  auto* currentStateLayout = new QHBoxLayout(currentState);
  currentStateLayout->setContentsMargins(0, 0, 0, 0);
  currentStateLayout->setSpacing(5);
  m_filterCurrentIcon = new IconView(QIcon(QStringLiteral(":/icons/status_warning.svg")), 13, design::Color::Muted, currentState);
  m_filterCurrentIcon->setObjectName(QStringLiteral("currentSessionStateIcon"));
  currentStateLayout->addWidget(new AlignedGraphic(m_filterCurrentIcon, m_filterCur, currentState));
  currentStateLayout->addWidget(m_filterCur);
  filterGrid->addWidget(currentState, 0, 1, Qt::AlignTrailing | Qt::AlignVCenter);
  filterGrid->addWidget(makeKey(QT_TRANSLATE_NOOP("uwf", "Next session")), 1, 0);
  filterGrid->addLayout(nextRow, 1, 1, Qt::AlignRight | Qt::AlignVCenter);
  body->addWidget(makeSection(QT_TRANSLATE_NOOP("uwf", "UWF filter"), filterGrid));

  auto* overlayGrid = new QGridLayout();
  overlayGrid->setHorizontalSpacing(8);
  overlayGrid->setVerticalSpacing(design::settingsRowGap);
  auto makeNumSpin = [this] {
    auto* spin = new ClampingSpinBox(this);
    spin->setRange(0, kOverlaySpinMaxMb);
    spin->setUnit(QStringLiteral("MB"));
    spin->setCorrectionMode(QAbstractSpinBox::CorrectToNearestValue);
    spin->setKeyboardTracking(false);
    spin->setFixedSize(kNumberFieldWidth, design::settingsRowHeight);
    auto type = spin->font();
    type.setPixelSize(12);
    spin->setFont(type);
    return spin;
  };
  m_overlayTypeNext = makeOverlayTypeCombo();
  auto overlayTypeFont = m_overlayTypeNext->font();
  overlayTypeFont.setPixelSize(12);
  m_overlayTypeNext->setFont(overlayTypeFont);
  m_overlayTypeNext->setObjectName(QStringLiteral("overlayTypeNext"));
  m_overlayTypeNext->setFixedSize(111, design::settingsRowHeight);
  overlayGrid->addWidget(makeKey(QT_TRANSLATE_NOOP("uwf", "Type")), 0, 0);
  overlayGrid->addWidget(m_overlayTypeNext, 0, 1, Qt::AlignRight);
  m_maxNext = makeNumSpin();
  m_warnNext = makeNumSpin();
  m_critNext = makeNumSpin();
  m_maxNext->setObjectName(QStringLiteral("overlayMaximumNext"));
  m_warnNext->setObjectName(QStringLiteral("overlayWarningNext"));
  m_critNext->setObjectName(QStringLiteral("overlayCriticalNext"));
  m_maxLabel = makeKey(QT_TRANSLATE_NOOP("uwf", "Maximum capacity"));
  overlayGrid->addWidget(m_maxLabel, 1, 0);
  overlayGrid->addWidget(m_maxNext, 1, 1, Qt::AlignRight);
  overlayGrid->addWidget(makeKey(QT_TRANSLATE_NOOP("uwf", "Warning threshold")), 2, 0);
  overlayGrid->addWidget(m_warnNext, 2, 1, Qt::AlignRight);
  overlayGrid->addWidget(makeKey(QT_TRANSLATE_NOOP("uwf", "Critical threshold")), 3, 0);
  overlayGrid->addWidget(m_critNext, 3, 1, Qt::AlignRight);
  for (int row = 0; row < 4; ++row) overlayGrid->setRowMinimumHeight(row, design::settingsRowHeight);
  auto* romHint = new TextLabel({}, TextStyle::Eyebrow, this);
  romHint->setObjectName(QStringLiteral("overlayRomDiskHint"));
  romHint->setWordWrap(true);
  romHint->setColorRole(design::Color::Warning);
  romHint->hide();
  m_overlayRomHint = romHint;
  overlayGrid->addWidget(romHint, 4, 0, 1, 2);
  m_advancedSettings = new IconActionButton(IconActionButton::Tone::Quiet, this);
  m_advancedSettings->setObjectName(QStringLiteral("overlayAdvancedSettings"));
  m_advancedSettings->setIcon(QIcon(QStringLiteral(":/icons/settings.svg")));
  I18n::bind(m_advancedSettings, [target = m_advancedSettings] {
    target->setToolTip(I18n::tr("Overlay advanced settings"));
    setAccessibleLabel(target, I18n::tr("Overlay advanced settings"));
  });
  connect(m_advancedSettings, &QPushButton::clicked, this, &GlobalStatusPanel::advancedSettingsRequested);
  if (m_overlayPolicy) connect(m_overlayPolicy.get(), &presentation::OverlayAdvancedViewModel::stateChanged, this, &GlobalStatusPanel::renderState);
  auto* usage = new Surface(design::Color::Surface, this);
  usage->setObjectName(QStringLiteral("settingsUsage"));
  usage->setBorder(Qt::TopEdge);
  auto* usageLayout = new QVBoxLayout(usage);
  m_usageLayout = usageLayout;
  usageLayout->setContentsMargins(14, 14, 14, 15);
  usageLayout->setSpacing(0);
  auto* caption = new TextLabel(QString{}, TextStyle::Eyebrow, usage);
  I18n::bind(caption, [target = caption] { target->setText(I18n::tr("Current usage")); });
  caption->setColorRole(design::Color::Muted);
  usageLayout->addWidget(caption);
  m_usageCaptionGap = new QSpacerItem(0, 5, QSizePolicy::Minimum, QSizePolicy::Fixed);
  usageLayout->addSpacerItem(m_usageCaptionGap);
  auto* values = new QHBoxLayout();
  auto* usagePercent = new TextLabel(QStringLiteral("—"), TextStyle::Section, usage);
  usagePercent->setVerticalReference(TextVerticalReference::FontMetrics);
  m_usagePercent = usagePercent;
  m_usagePercent->setLayoutDirection(Qt::LeftToRight);
  auto percentFont = m_usagePercent->font();
  percentFont.setPixelSize(19);
  m_usagePercent->setFont(percentFont);
  auto* usedLabel = new TextLabel(QStringLiteral("—"), TextStyle::Eyebrow, usage);
  usedLabel->setVerticalReference(TextVerticalReference::FontMetrics);
  m_usedLabel = usedLabel;
  m_usedLabel->setObjectName(QStringLiteral("statusCurrent"));
  m_usedLabel->setColorRole(design::Color::Muted);
  values->addWidget(m_usagePercent);
  values->addStretch();
  values->addWidget(m_usedLabel, 0, Qt::AlignBottom);
  usageLayout->addLayout(values);
  m_usageBar = new SegmentedBar(usage);
  m_usageBarGap = new QSpacerItem(0, 8, QSizePolicy::Minimum, QSizePolicy::Fixed);
  usageLayout->addSpacerItem(m_usageBarGap);
  usageLayout->addWidget(m_usageBar);
  m_usageLegendGap = new QSpacerItem(0, 8, QSizePolicy::Minimum, QSizePolicy::Fixed);
  usageLayout->addSpacerItem(m_usageLegendGap);
  m_overlayLegend = new TextLabel({}, TextStyle::Eyebrow, usage);
  m_overlayLegend->setTextFormat(Qt::PlainText);
  m_overlayLegend->setObjectName(QStringLiteral("usageLegend"));
  m_overlayLegend->setWordWrap(true);
  m_criticalLegend = new TextLabel({}, TextStyle::Eyebrow, usage);
  for (auto* legendLabel : {m_overlayLegend, m_criticalLegend}) {
    auto type = legendLabel->font();
    type.setPixelSize(10);
    legendLabel->setFont(type);
    legendLabel->setColorRole(design::Color::Faint);
  }
  auto* legend = new QHBoxLayout();
  legend->setContentsMargins(0, 0, 0, 0);
  legend->setSpacing(5);
  legend->addWidget(m_overlayLegend, 1);
  legend->addWidget(m_criticalLegend);
  usageLayout->addLayout(legend);
  body->addWidget(makeSection(QT_TRANSLATE_NOOP("uwf", "Overlay"), overlayGrid, m_advancedSettings, usage));
  outer->addWidget(m_controls);

  connect(m_filterNext, &QAbstractButton::toggled, this, [this](bool value) { m_viewModel->editFilterEnabled(value); });
  connect(m_overlayTypeNext, QOverload<int>::of(&QComboBox::currentIndexChanged), this,
          [this] { m_viewModel->editOverlayType(static_cast<OverlayType>(m_overlayTypeNext->currentData().toInt())); });
  connect(m_maxNext, &QDoubleSpinBox::valueChanged, m_viewModel.get(),
          [model = m_viewModel.get()](double value) { model->editMaximumSize(static_cast<int64_t>(value)); });
  connect(m_warnNext, &QDoubleSpinBox::valueChanged, m_viewModel.get(),
          [model = m_viewModel.get()](double value) { model->editWarningThreshold(static_cast<int64_t>(value)); });
  connect(m_critNext, &QDoubleSpinBox::valueChanged, m_viewModel.get(),
          [model = m_viewModel.get()](double value) { model->editCriticalThreshold(static_cast<int64_t>(value)); });
  connect(m_viewModel.get(), &presentation::GlobalConfigurationViewModel::availabilityChanged, this, &GlobalStatusPanel::renderState);
  connect(m_viewModel.get(), &presentation::GlobalConfigurationViewModel::usageChanged, this, &GlobalStatusPanel::renderUsage);
  connect(m_viewModel.get(), &presentation::GlobalConfigurationViewModel::stateChanged, this, [this] {
    renderEditor();
    renderState();
  });

  renderEditor();
  I18n::bind(this, [this] {
    renderState();
    renderUsage();
  });
}

void GlobalStatusPanel::renderState() {
  renderAvailability();
  refreshTypeDependentUi();
}

void GlobalStatusPanel::setLayoutSize(const QSize& size) {
  const auto metrics = settingsLayoutMetrics(size);
  for (const auto& section : m_sections) {
    section.rows->setVerticalSpacing(metrics.rowGap);
    for (int row = 0; row < std::min(section.rows->rowCount(), 4); ++row) section.rows->setRowMinimumHeight(row, metrics.rowHeight);
    section.heading->setContentsMargins(metrics.side, metrics.headingTop, metrics.side, metrics.headingBottom);
    section.rows->setContentsMargins(metrics.side, 0, metrics.side, metrics.formBottom.value_or(section.bottomMargin));
  }
  for (auto* field :
       {static_cast<QWidget*>(m_overlayTypeNext), static_cast<QWidget*>(m_maxNext), static_cast<QWidget*>(m_warnNext), static_cast<QWidget*>(m_critNext)})
    field->setFixedHeight(metrics.rowHeight);
  m_usageLayout->setContentsMargins(metrics.side, metrics.usageTop, metrics.side, metrics.usageBottom);
  m_usageCaptionGap->changeSize(0, metrics.captionGap, QSizePolicy::Minimum, QSizePolicy::Fixed);
  for (auto* gap : {m_usageBarGap, m_usageLegendGap}) gap->changeSize(0, metrics.usageGap, QSizePolicy::Minimum, QSizePolicy::Fixed);
  m_usageLayout->invalidate();
  m_title->setContentsMargins(size.width() <= design::compactWindowWidth ? 6 : 7, 0, 0, 0);
  m_outerLayout->setSpacing(metrics.sectionGap);
  m_sectionsLayout->setSpacing(metrics.sectionGap);
}

void GlobalStatusPanel::renderEditor() const {
  const QSignalBlocker filterSignals(m_filterNext);
  const QSignalBlocker typeSignals(m_overlayTypeNext);
  const QSignalBlocker maxSignals(m_maxNext);
  const QSignalBlocker warningSignals(m_warnNext);
  const QSignalBlocker criticalSignals(m_critNext);
  const auto& draft = m_viewModel->draft();
  if (m_filterNext->isChecked() != draft.filterEnabled) m_filterNext->setChecked(draft.filterEnabled);
  setComboValue(m_overlayTypeNext, static_cast<int>(draft.overlay.type));
  const auto syncSpin = [](QDoubleSpinBox* spin, const auto& range, const double value) {
    if (spin->minimum() != range.minimum || spin->maximum() != range.maximum) spin->setRange(range.minimum, range.maximum);
    if (spin->value() != value) spin->setValue(value);
    const int width = std::max(kNumberFieldWidth, spin->minimumSizeHint().width());
    if (spin->width() != width) spin->setFixedWidth(width);
  };
  syncSpin(m_maxNext, m_viewModel->maximumRange(), draft.overlay.maximumSizeMb);
  syncSpin(m_critNext, m_viewModel->criticalRange(), draft.overlay.criticalThresholdMb);
  syncSpin(m_warnNext, m_viewModel->warningRange(), draft.overlay.warningThresholdMb);
}

void GlobalStatusPanel::refreshTypeDependentUi() {
  const bool isRam = static_cast<OverlayType>(m_overlayTypeNext->currentData().toInt()) == OverlayType::RAM;
  const uint32_t totalRamMb = m_viewModel->totalRamMb();

  if (isRam && totalRamMb > 0)
    m_maxLabel->setToolTip(I18n::tr("Maximum capacity · RAM %1").arg(presentation::formatMb(totalRamMb)));
  else
    m_maxLabel->setToolTip(QString());
}

void GlobalStatusPanel::renderAvailability() const {
  const bool available = m_viewModel->available();
  const bool enabled = available && m_viewModel->currentFilterEnabled();
  m_filterCur->setText(!available ? I18n::tr("Unavailable") : enabled ? I18n::tr("Enabled") : I18n::tr("Disabled"));
  const auto icon = !available ? QStringLiteral(":/icons/status_warning.svg")
                    : enabled  ? QStringLiteral(":/icons/check.svg")
                               : QStringLiteral(":/icons/remove.svg");
  m_filterCurrentIcon->setIcon(QIcon(icon));
  m_filterCurrentIcon->setColorRole(enabled ? design::Color::Success : design::Color::Muted);
  m_filterCur->setColorRole(enabled ? design::Color::Success : design::Color::Muted);
  m_filterNextText->setText(!available ? QStringLiteral("—") : m_viewModel->draft().filterEnabled ? I18n::tr("On") : I18n::tr("Off"));
  const bool editable = m_viewModel->controlsEnabled();
  m_filterNext->setEnabled(editable);
  const bool thresholdsEditable = m_viewModel->thresholdEditingAllowed();
  m_warnNext->setEnabled(thresholdsEditable);
  m_critNext->setEnabled(thresholdsEditable);
  const auto thresholdReason = m_viewModel->thresholdRestriction();
  m_warnNext->setToolTip(
      thresholdsEditable
          ? I18n::tr(
                "Triggers a warning-level event-log notification when overlay usage reaches this value. When both events are enabled, this value must be lower "
                "than the critical threshold. Set to 0 to disable only the warning event.")
          : thresholdReason);
  m_critNext->setToolTip(
      thresholdsEditable
          ? I18n::tr("Triggers a critical-level event-log notification when overlay usage reaches this value. When both events are enabled, this value must be "
                     "higher than the warning threshold. Set to 0 to disable only the critical event.")
          : thresholdReason);
  const bool locked = !m_viewModel->overlayStorageEditingAllowed();
  const auto lockedReason = m_viewModel->overlayStorageRestriction();
  m_overlayTypeNext->setToolTip(locked ? lockedReason
                                       : I18n::tr("RAM uses system memory. Disk uses the system drive and supports larger overlays. Persistent Overlay can "
                                                  "retain Disk overlay data across restarts."));
  m_maxNext->setToolTip(
      locked
          ? lockedReason
          : I18n::tr(
                "RAM overlay capacity is limited by system memory. A Disk overlay requires at least 1024 MB and sufficient free space on the system drive."));
  m_overlayTypeNext->setEnabled(m_viewModel->overlayStorageEditingAllowed());
  m_maxNext->setEnabled(m_viewModel->overlayStorageEditingAllowed());
  m_overlayTypeNext->setCursor(locked ? Qt::ForbiddenCursor : Qt::ArrowCursor);
  m_maxNext->setCursor(locked ? Qt::ForbiddenCursor : Qt::IBeamCursor);
  m_advancedSettings->setVisible(m_overlayPolicy && m_overlayPolicy->available());
  m_advancedSettings->setIndicatorVisible(m_overlayPolicy && m_overlayPolicy->hasPendingChanges());
  if (m_overlayRomHint) {
    const bool romConflictsDisk = available && m_overlayPolicy && m_overlayPolicy->romConflictsWithDisk(m_viewModel->draft().overlay.type);
    m_overlayRomHint->setText(romConflictsDisk ? I18n::tr("Read-Only Media mode requires RAM. Disable it in Overlay advanced settings before applying.")
                                               : QString{});
    m_overlayRomHint->setVisible(romConflictsDisk);
  }
}

void GlobalStatusPanel::renderUsage() {
  const auto usage = m_viewModel->usage();
  m_usedLabel->setLayoutDirection(usage.enabled ? Qt::LeftToRight : layoutDirection());
  m_usedLabel->setText(usage.valueText);
  m_usagePercent->setText(usage.percentageText);
  m_usedLabel->setToolTip(usage.freshnessText);
  m_usagePercent->setToolTip(usage.freshnessText);
  m_usageBar->setToolTip(usage.freshnessText);
  using Level = core::OverlayUsageSeverity;
  m_usagePercent->setColorRole(usage.stale                         ? design::Color::Warning
                               : !usage.enabled                    ? design::Color::Faint
                               : usage.severity == Level::Critical ? design::Color::Danger
                               : usage.severity == Level::Warning  ? design::Color::Warning
                                                                   : design::Color::Text);
  m_overlayLegend->setText(usage.warningLegend);
  m_criticalLegend->setText(usage.criticalLegend);
  m_criticalLegend->setVisible(usage.enabled);
  const auto barFill = usage.severity == Level::Critical  ? design::Color::Danger
                       : usage.severity == Level::Warning ? design::Color::Warning
                                                          : design::Color::Accent;
  m_usageBar->setData(usage.currentMb, usage.warningMb, usage.criticalMb, usage.totalMb, barFill);
  if (m_usageWarning != usage.warningText) {
    m_usageWarning = usage.warningText;
    emit usageWarningChanged(m_usageWarning);
  }
}

}  // namespace uwf::ui

#include "moc_GlobalStatusPanel.cpp"
