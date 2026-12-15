// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#include "presentation/views/shell/MainWindow.h"

#include <QAction>
#include <QActionGroup>
#include <QApplication>
#include <QCloseEvent>
#include <QCoreApplication>
#include <QEvent>
#include <QHBoxLayout>
#include <QIcon>
#include <QKeySequence>
#include <QLabel>
#include <QMap>
#include <QMenu>
#include <QPushButton>
#include <QStackedWidget>
#include <QTabBar>
#include <QTabWidget>
#include <QTimer>
#include <QToolButton>
#include <QVBoxLayout>
#include <QWidget>
#include <optional>
#include <tuple>
#include <utility>

#include "application/settings/UserConfig.h"
#include "presentation/appearance/I18n.h"
#include "presentation/appearance/ThemeManager.h"
#include "presentation/controls/feedback/ContentState.h"
#include "presentation/controls/feedback/TransientLabel.h"
#include "presentation/controls/layout/FlowLayout.h"
#include "presentation/controls/layout/VerticalScrollArea.h"
#include "presentation/controls/navigation/CommandBar.h"
#include "presentation/controls/navigation/CommandMenu.h"
#include "presentation/controls/navigation/TabView.h"
#include "presentation/controls/pagination/PagedWindowLayout.h"
#include "presentation/controls/text/SummaryLabel.h"
#include "presentation/controls/text/TextLabel.h"
#include "presentation/design/theme/DesignProperties.h"
#include "presentation/dialogs/DialogLayout.h"
#include "presentation/dialogs/Dialogs.h"
#include "presentation/dialogs/ModalExecution.h"
#include "presentation/dialogs/PanelDialog.h"
#include "presentation/platform/TrayController.h"
#include "presentation/platform/WindowAppearance.h"
#include "presentation/platform/WindowChromeController.h"
#include "presentation/viewmodels/commit/CommitDispatcher.h"
#include "presentation/viewmodels/common/RuntimeWriteText.h"
#include "presentation/viewmodels/common/ViewModelFactory.h"
#include "presentation/viewmodels/diagnostics/LogViewModel.h"
#include "presentation/viewmodels/diagnostics/SystemInformationViewModel.h"
#include "presentation/viewmodels/shell/MainWindowViewModel.h"
#include "presentation/views/configuration/global/GlobalStatusPanel.h"
#include "presentation/views/configuration/importing/ImportDialog.h"
#include "presentation/views/configuration/overlay/OverlayAdvancedDialog.h"
#include "presentation/views/configuration/overlay/OverlayMaintenanceDialogs.h"
#include "presentation/views/configuration/review/ApplyPlanDialog.h"
#include "presentation/views/configuration/volumes/VolumeTab.h"
#include "presentation/views/diagnostics/AboutDialog.h"
#include "presentation/views/diagnostics/LogViewerDialog.h"
#include "presentation/views/diagnostics/SystemInformationDialog.h"
#include "presentation/views/enhanced/EnhancedModeDialog.h"
#include "presentation/views/overlay/coordination/OverlayHub.h"
#include "presentation/views/overlay/coordination/OverlayHubFactory.h"
#include "presentation/views/overlay/coordination/OverlayPresentationController.h"
#include "presentation/views/overlay/files/OverlayFilesDialog.h"
#include "presentation/views/shell/HoverHintController.h"
#include "presentation/views/shell/StatusSurface.h"
#include "presentation/views/shell/WindowTitleBar.h"
#include "presentation/views/shell/WindowWorkflowFactory.h"

namespace uwf::ui {

MainWindow::MainWindow(MainWindowServices services, MainWindowStartup startup, QWidget* parent)
    : QMainWindow(parent),
      m_viewModelFactory(std::move(services.viewModelFactory)),
      m_workflowFactory(std::move(services.workflows)),
      m_systemInformation(m_viewModelFactory->systemInformation()),
      m_fileDialogs(std::move(services.fileDialogs)),
      m_revealFile(std::move(services.revealFile)),
      m_viewModel(m_workflowFactory->mainWindow(m_viewModelFactory, m_systemInformation->totalRamMb(), m_systemInformation->systemDriveLetter(), this)),
      m_compatibilityMode(startup.compatibilityMode) {
  connect(m_viewModel.get(), &presentation::MainWindowViewModel::pendingChanged, this, &MainWindow::updatePendingSummary);
  connect(m_viewModel.get(), &presentation::MainWindowViewModel::stateCommitted, this, &MainWindow::applyCommittedState);
  connect(m_viewModel.get(), &presentation::MainWindowViewModel::stateCommitted, this, &MainWindow::completeInitialShow);
  connect(m_viewModel.get(), &presentation::MainWindowViewModel::refreshFailed, this, &MainWindow::completeInitialShow);
  connect(m_viewModel.get(), &presentation::MainWindowViewModel::reviewPrepared, this, [this](std::shared_ptr<presentation::ApplyPlanViewModel> plan) {
    OwnedModal<ApplyPlanDialog> dlg(std::move(plan), *m_fileDialogs, this);
    connect(dlg.get(), &ApplyPlanDialog::safeRestartRequested, this, &MainWindow::requestSafeRestart);
    connect(dlg.get(), &ApplyPlanDialog::directRestartRequested, this, &MainWindow::requestDirectRestart);
    dlg->exec();
  });
  connect(m_viewModel.get(), &presentation::MainWindowViewModel::reviewFailed, this,
          [this](const QString& reason) { dialogs::warning(this, I18n::tr("Review and apply"), reason); });
  connect(m_viewModel.get(), &presentation::MainWindowViewModel::interactionAvailabilityChanged, this, &MainWindow::updateInteractionAvailability);
  connect(m_viewModel.get(), &presentation::MainWindowViewModel::enhancedModeStatusChanged, this, [this] {
    refreshEnhancedModeIcon();
    updateInteractionAvailability();
  });
  connect(m_viewModel.get(), &presentation::MainWindowViewModel::enhancedModeAppearanceChanged, this, &MainWindow::refreshEnhancedModeIcon);
  m_viewModel->refreshEnhancedModeStatus();
  // Initial layout and data loading precede the first native show.
  setWindowFlags(windowFlags() | Qt::FramelessWindowHint);
  prepareWindowBackdrop(this);
  installWindowShadow(this);
  // Density is selected from the available client size. A standard-density
  // minimum must not prevent the resize that selects the compact layout.
  layout()->setSizeConstraint(QLayout::SetNoConstraint);
  setMinimumSize(design::smallMainWidth, design::smallMainHeight);
  setFocusPolicy(Qt::ClickFocus);
  setWindowTitle(I18n::applicationTitle());
  setWindowIcon(QIcon(":/icons/app.svg"));
  m_hoverHints = std::make_unique<HoverHintController>(this);
  m_chrome = std::make_unique<WindowChromeController>(this);

  m_tray = std::make_unique<TrayController>(this);
  connect(m_tray.get(), &TrayController::activateWindowRequested, this, &MainWindow::raiseToFront);
  connect(m_tray.get(), &TrayController::exitApplicationRequested, this, &MainWindow::requestExit);

  m_overlayPresentation =
      std::make_unique<OverlayPresentationController>(m_viewModel->overlay(), *m_tray, createDefaultOverlayHub(services.taskbarHubSupported));
  // Startup visibility is installed before snapshots; refresh and rebuild retain it.
  m_overlayPresentation->setHubEnabled(startup.hubVisible);
  connect(m_overlayPresentation.get(), &OverlayPresentationController::activateMainWindowRequested, this, &MainWindow::raiseToFront);
  connect(m_overlayPresentation.get(), &OverlayPresentationController::exitApplicationRequested, this, &MainWindow::requestExit);
  connect(m_overlayPresentation.get(), &OverlayPresentationController::safeShutdownRequested, this, &MainWindow::requestSafeShutdown);
  connect(m_overlayPresentation.get(), &OverlayPresentationController::safeRestartRequested, this, &MainWindow::requestSafeRestart);

  // Workflow activity gates window actions independently of usage polling.
  m_commit = m_workflowFactory->commit(
      [owner = QPointer(m_overlayPresentation.get())] {
        if (owner) owner->requestFreshUsage();
      },
      [owner = QPointer(m_viewModel.get())](const bool active) {
        if (owner) owner->setManualCommitActive(active);
      },
      this);
  updateInteractionAvailability();
  // DesktopComposition connects LanguageEvents::changed to m_viewModel->retranslate()
  // first; MainWindow::retranslateUi() handles only the follow-up widget pass.
  connect(&I18n::events(), &LanguageEvents::changed, this, &MainWindow::retranslateUi);
  connect(&ThemeManager::instance(), &ThemeManager::themeChanged, this, [this](app::Theme) {
    refreshThemedUi();
    m_chrome->applyTitleBarTheme();
  });
}

MainWindow::~MainWindow() {
  m_commit.reset();
  // Detach m_chrome before releasing capture so a synchronous WM_CAPTURECHANGED
  // dispatched during ReleaseCapture() cannot re-enter a dying controller.
  auto chrome = std::move(m_chrome);
  chrome.reset();
  disconnect(m_viewModel.get(), nullptr, this, nullptr);
  m_viewModel.reset();
  // Controllers remove application event filters before child-widget destruction.
}

void MainWindow::startInTray() { prepareInitialUi(); }

void MainWindow::prepareInitialUi() {
  if (m_initialUiPrepared) return;
  m_initialUiPrepared = true;
  m_systemInformation->loadSummary();
  ensurePolished();
  (void)winId();
  m_chrome->initializeGeometry();
  m_initialGeometryPending = true;
  buildUi();
  // The committed snapshot is restored before a replacement is requested.
  applyCommittedState();
  // Initialization has no user refresh intent. Internal post-write reconciliation
  // is owned by the ViewModel and also reads without a discard confirmation.
  m_viewModel->refresh();
  // Pending layout requests are delivered before completing initial presentation.
  QCoreApplication::sendPostedEvents(nullptr, QEvent::LayoutRequest);
  refreshWindowBackdrop(this);
}

void MainWindow::raiseToFront() { m_chrome->raiseToFront(); }

void MainWindow::setVisible(const bool visible) {
  if (visible) prepareInitialUi();
  if (visible && m_initialGeometryPending && m_viewModel->refreshing()) {
    m_showAfterRefresh = true;
    return;
  }
  m_showAfterRefresh = false;
  const bool firstShow = visible && m_initialGeometryPending;
  QMainWindow::setVisible(visible);
  if (firstShow) setFocus(Qt::OtherFocusReason);
}
void MainWindow::completeInitialShow() {
  if (m_showAfterRefresh) setVisible(true);
}

void MainWindow::buildUi() {
  setWindowTitle(I18n::applicationTitle());
  m_chrome->applyTitleBarTheme();

  auto* central = new Surface(design::Color::Window, this);
  central->setBackdropOpacity(0);
  central->setBorder(Qt::LeftEdge | Qt::TopEdge | Qt::RightEdge | Qt::BottomEdge, design::windowRadius);
  auto* centralLayout = new QVBoxLayout(central);
  centralLayout->setContentsMargins(1, 1, 1, 1);
  centralLayout->setSpacing(0);
  auto* titleBar = new WindowTitleBar(central);
  titleBar->setBackdropOpacity(0);
  centralLayout->addWidget(titleBar);
  auto* commands = new CommandBar(central);
  commands->setBackdropOpacity(0);
  m_commands = commands;
  commands->setObjectName(QStringLiteral("mainCommands"));
  centralLayout->addWidget(commands);

  m_actImport = commands->addCommand(QString{});
  m_actImport->setIcon(QIcon(QStringLiteral(":/icons/import.svg")));
  I18n::bind(m_actImport, [target = m_actImport] { target->setText(I18n::tr("Import")); });
  connect(m_actImport, &QAction::triggered, this, &MainWindow::showImport);
  m_actRefresh = commands->addCommand(QString{});
  m_actRefresh->setIcon(QIcon(QStringLiteral(":/icons/refresh.svg")));
  I18n::bind(m_actRefresh, [target = m_actRefresh] { target->setText(I18n::tr("Refresh")); });
  m_actRefresh->setShortcut(QKeySequence::Refresh);
  addAction(m_actRefresh);
  I18n::bind(m_actRefresh,
             [target = m_actRefresh] { target->setToolTip(I18n::tr("Re-read the current session state and next-session configuration of UWF.")); });
  connect(m_actRefresh, &QAction::triggered, this, &MainWindow::refresh);
  m_actPlan = commands->addCommand(QString{});
  m_actPlan->setIcon(QIcon(QStringLiteral(":/icons/apply.svg")));
  I18n::bind(m_actPlan, [target = m_actPlan] { target->setText(I18n::tr("Review and apply")); });
  connect(m_actPlan, &QAction::triggered, this, &MainWindow::showPlan);
  commands->addSeparator();
  m_actShutdown = commands->addCommand(QString{});
  m_actShutdown->setIcon(QIcon(QStringLiteral(":/icons/shutdown.svg")));
  I18n::bind(m_actShutdown, [target = m_actShutdown] { target->setText(I18n::tr("Safe shutdown")); });
  connect(m_actShutdown, &QAction::triggered, this, &MainWindow::requestSafeShutdown);
  m_actRestart = commands->addCommand(QString{});
  m_actRestart->setIcon(QIcon(QStringLiteral(":/icons/restart.svg")));
  I18n::bind(m_actRestart, [target = m_actRestart] { target->setText(I18n::tr("Safe restart")); });
  connect(m_actRestart, &QAction::triggered, this, &MainWindow::requestSafeRestart);
  commands->addStretch();
  if (m_viewModel->hasEnhancedMode()) {
    m_actEnhancedMode = commands->addCommand(QString{}, true);
    m_actEnhancedMode->setIcon(QIcon(QStringLiteral(":/icons/enhanced.svg")));
    I18n::bind(m_actEnhancedMode, [target = m_actEnhancedMode] { target->setText(I18n::tr("Enhanced mode")); });
    I18n::bind(m_actEnhancedMode,
               [target = m_actEnhancedMode] { target->setToolTip(I18n::tr("Coordinate automatic file staging with Windows shutdown and restart.")); });
    connect(m_actEnhancedMode, &QAction::triggered, this, &MainWindow::showEnhancedMode);
    refreshEnhancedModeIcon();
  }
  auto* logAction = commands->addCommand(QString{}, true);
  logAction->setIcon(QIcon(QStringLiteral(":/icons/log.svg")));
  I18n::bind(logAction, [target = logAction] { target->setText(I18n::tr("Log")); });
  I18n::bind(logAction, [target = logAction] { target->setToolTip(I18n::tr("View the internal log accumulated during this session, for troubleshooting.")); });
  connect(logAction, &QAction::triggered, this, &MainWindow::showLogs);
  auto* aboutAction = new QAction(QIcon(QStringLiteral(":/icons/info.svg")), QString{}, commands);
  I18n::bind(aboutAction, [target = aboutAction] { target->setText(I18n::tr("About")); });
  connect(aboutAction, &QAction::triggered, this, &MainWindow::showAbout);
  auto* more = commands->addCommand(QString{});
  I18n::bind(more, [target = more] { target->setText(I18n::tr("More")); });
  more->setIcon(QIcon(QStringLiteral(":/icons/more.svg")));
  auto* moreMenu = new CommandMenu(commands);
  moreMenu->setAnchor(commands->buttonForAction(more));
  auto* systemInformation = moreMenu->addAction(QIcon(QStringLiteral(":/icons/service.svg")), QString{});
  I18n::bind(systemInformation, [target = systemInformation] { target->setText(I18n::tr("System information")); });
  systemInformation->setObjectName(QStringLiteral("systemInformationAction"));
  connect(systemInformation, &QAction::triggered, this, &MainWindow::showSystemInformation);
  auto* servicing = moreMenu->addAction(QIcon(QStringLiteral(":/icons/settings.svg")), QString{});
  servicing->setObjectName(QStringLiteral("servicingModeAction"));
  I18n::bind(servicing, [servicing] { servicing->setText(I18n::tr("Windows Update servicing")); });
  connect(servicing, &QAction::triggered, this, &MainWindow::showServicingMode);
  moreMenu->addAction(aboutAction);
  more->setMenu(moreMenu);
  commands->buttonForAction(more)->setPopupMode(QToolButton::InstantPopup);

  auto* hubAction = new QAction(QStringLiteral("HUB"), titleBar);
  hubAction->setCheckable(true);
  I18n::bind(hubAction, [target = hubAction] { target->setToolTip(I18n::tr("Show or hide the overlay widget.")); });
  connect(hubAction, &QAction::toggled, m_overlayPresentation.get(), &OverlayPresentationController::setHubEnabled);
  auto* langAction = new QAction(QIcon(QStringLiteral(":/icons/language.svg")), QString{}, titleBar);
  I18n::bind(langAction, [target = langAction] { target->setText(I18n::tr("Language")); });
  I18n::bind(langAction, [target = langAction] { target->setToolTip(I18n::tr("Switch display language")); });
  auto* menu = new CommandMenu(titleBar);
  menu->setMaximumVisibleHeight(520);
  auto* languageHeading = menu->addAction(QString{});
  I18n::bind(languageHeading, [target = languageHeading] { target->setText(I18n::tr("Display language")); });
  languageHeading->setEnabled(false);
  setMenuHeading(languageHeading, true);
  auto languageHeadingFont = languageHeading->font();
  languageHeadingFont.setPixelSize(11);
  languageHeading->setFont(languageHeadingFont);
  // Native language names remain recognizable after a language switch.
  auto* langGroup = new QActionGroup(menu);
  langGroup->setExclusive(true);
  for (const auto& language : I18n::languages()) {
    auto* action = menu->addAction(language.nativeName.toString());
    action->setCheckable(true);
    action->setActionGroup(langGroup);
    action->setData(static_cast<int>(language.id));
    action->setChecked(I18n::instance().lang() == language.id);
  }
  connect(langGroup, &QActionGroup::triggered, this, [](const QAction* action) {
    const auto target = static_cast<I18n::Lang>(action->data().toInt());
    I18n::instance().requestLang(target);
  });
  I18n::bind(langGroup, [langGroup] {
    for (auto actions = langGroup->actions(); auto* item : std::as_const(actions))
      item->setChecked(item->data().toInt() == static_cast<int>(I18n::instance().lang()));
  });

  langAction->setMenu(menu);
  m_actTheme = new QAction(QString{}, titleBar);
  I18n::bind(m_actTheme, [target = m_actTheme] { target->setText(I18n::tr("Theme")); });
  I18n::bind(m_actTheme, [target = m_actTheme] { target->setToolTip(I18n::tr("Toggle light / dark theme")); });
  connect(m_actTheme, &QAction::triggered, this, [] { ThemeManager::instance().requestToggle(); });
  titleBar->addUtility(hubAction);
  titleBar->addUtility(langAction);
  titleBar->addUtility(m_actTheme);

  auto* mainRow = new QHBoxLayout();
  mainRow->setContentsMargins(0, 0, 0, 0);
  mainRow->setSpacing(0);
  m_tabs = new TabView(central);
  m_tabs->setObjectName(QStringLiteral("mainTabs"));
  m_tabs->setKind(TabView::Kind::Volumes);
  m_tabs->setDocumentMode(true);
  m_tabs->setElideMode(Qt::ElideNone);
  m_tabs->setUsesScrollButtons(true);
  connect(m_tabs, &QTabWidget::currentChanged, this, [this] { setStatusDetail({}); });
  m_tabs->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
  auto* workspace = new Surface(design::Color::Window, central);
  auto* workspaceLayout = new QVBoxLayout(workspace);
  workspaceLayout->setContentsMargins(24, 0, 24, 20);
  workspaceLayout->setSpacing(0);
  m_workspaceStack = new QStackedWidget(workspace);
  m_workspaceState = new ContentState(m_workspaceStack, ContentState::ScrollMode::SelfManaged);
  m_workspaceState->setObjectName(QStringLiteral("mainUnavailableState"));
  m_workspaceState->setIcon(QIcon(QStringLiteral(":/icons/enhanced.svg")));
  m_workspaceState->setAction(I18n::tr("Read again"), QIcon(QStringLiteral(":/icons/refresh.svg")));
  connect(m_workspaceState, &ContentState::actionRequested, this, &MainWindow::refresh);
  m_workspaceStack->addWidget(m_tabs);
  m_workspaceStack->addWidget(m_workspaceState);
  workspaceLayout->addWidget(m_workspaceStack);
  m_tabs->tabBar()->setFixedHeight(47);
  mainRow->addWidget(workspace, 1);

  auto* globalWrap = new Surface(design::Color::SurfaceSoft, central);
  globalWrap->setBackdropOpacity(50);
  m_settingsSurface = globalWrap;
  globalWrap->setObjectName(QStringLiteral("globalWrap"));
  globalWrap->setBorder(layoutDirection() == Qt::RightToLeft ? Qt::RightEdge : Qt::LeftEdge);
  globalWrap->setFixedWidth(width() <= design::compactWindowWidth ? design::compactSettingsWidth : design::settingsWidth);
  auto* globalLayout = new QVBoxLayout(globalWrap);
  globalLayout->setContentsMargins(0, 0, 0, 0);
  auto* settingsScroll = m_settingsScroll = new VerticalScrollArea(globalWrap);
  settingsScroll->setObjectName(QStringLiteral("globalSettingsScroll"));
  auto* settingsContent = new QWidget(settingsScroll);
  auto* settingsLayout = new QVBoxLayout(settingsContent);
  settingsLayout->setContentsMargins(22, 23, 21, 17);
  settingsLayout->setSpacing(18);
  globalLayout->addWidget(settingsScroll);
  m_global = new GlobalStatusPanel(m_viewModel->configuration()->global(), m_viewModel->configuration()->overlayPolicy(), globalWrap);
  connect(m_viewModel->configuration()->global().get(), &presentation::GlobalConfigurationViewModel::stateChanged, this, &MainWindow::updateLayoutDensity,
          Qt::UniqueConnection);
  connect(m_global, &GlobalStatusPanel::advancedSettingsRequested, this, [this] {
    OwnedModal<OverlayAdvancedDialog> dialog(m_viewModel->configuration()->overlayPolicy(), m_viewModel->overlayMaintenance(), this);
    dialog->exec();
  });
  m_overlayPresentation->bindAction(hubAction);
  connect(m_global, &GlobalStatusPanel::usageWarningChanged, this, [this] { updateStatusBaseline(); });
  m_global->setLayoutSize(size());
  settingsLayout->addWidget(m_global);
  settingsLayout->addStretch();
  m_systemBrief = new SummaryLabel(m_systemInformation->summaryParts(), globalWrap);
  connect(m_systemInformation.get(), &presentation::SystemInformationViewModel::summaryChanged, m_systemBrief, &SummaryLabel::setParts);
  m_systemBrief->setObjectName(QStringLiteral("systemBrief"));
  m_systemBrief->setColorRole(design::Color::Muted);
  m_systemBrief->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
  connect(m_systemBrief, &SummaryLabel::activated, this, &MainWindow::setStatusDetail);
  settingsLayout->addWidget(m_systemBrief);
  settingsScroll->setWidget(settingsContent);
  settingsContent->setAutoFillBackground(false);
  mainRow->addWidget(globalWrap);
  centralLayout->addLayout(mainRow, 1);

  m_statusSurface = new StatusSurface(central);
  m_statusSurface->setBackdropOpacity(50);
  m_statusCtl = new TransientLabel(m_statusSurface, m_statusSurface);
  m_hoverHints->setTarget(m_statusCtl);
  connect(m_statusSurface, &StatusSurface::copiedToClipboard, this,
          [this] { showTransientHint(I18n::tr("Copied to clipboard"), design::statusNoticeDurationMs); });
  centralLayout->addWidget(m_statusSurface);
  connect(m_statusSurface, &StatusSurface::discardRequested, this, [this] { discardPendingChangesIfConfirmed(); });
  setCentralWidget(central);
  refreshThemedUi();
  updateLayoutDensity();
}

void MainWindow::retranslateUi() {
  setWindowTitle(I18n::applicationTitle());
  if (!m_global || !m_tabs) return;
  updatePendingSummary();
  updateLayoutDensity();
  if (!m_viewModel->hasCommittedState()) return;
  for (const auto& page : m_viewModel->volumePages()) {
    for (int index = 0; index < m_tabs->count(); ++index) {
      if (m_tabs->tabBar()->tabData(index).toString() != page.identity) continue;
      m_tabs->setTabIcon(index, QIcon(page.icon));
      m_tabs->setTabText(index, page.title);
      m_tabs->setTabToolTip(index, page.tooltip);
      break;
    }
  }
}

void MainWindow::showTransientHint(const QString& text, const int msec) const {
  if (m_statusCtl) m_statusCtl->flash(text, msec);
}

void MainWindow::requestExit() {
  if (m_exitRequested || !m_viewModel->exitAllowed()) return;
  m_exitRequested = true;

  const QPointer<MainWindow> self(this);
  const auto finishExit = [self]() {
    if (!self) return;
    if (!self->close()) {
      if (!self) return;
      self->m_exitRequested = false;
      self->m_overlayPresentation->restoreHub();
      return;
    }
    QCoreApplication::quit();
  };

  if (m_global && pendingChangeCount() > 0 && !isVisible()) {
    m_overlayPresentation->hideHubTemporarily();
    raiseToFront();
    QTimer::singleShot(0, this, [this, finishExit]() { QTimer::singleShot(0, this, finishExit); });
    return;
  }

  m_overlayPresentation->hideHubTemporarily();
  finishExit();
}

bool MainWindow::promptDiscardPendingChanges() {
  if (m_viewModel->applyingConfiguration()) return false;
  if (!m_global) return true;
  if (QWidget* fw = QApplication::focusWidget()) fw->clearFocus();

  const std::size_t pending = pendingChangeCount();
  if (pending == 0) return true;

  if (isMinimized()) {
    showNormal();
    raise();
    activateWindow();
  }

  const QString discardMessage = I18n::tr("%n change(s) have not been applied.\n\nDiscard them and continue?", nullptr, static_cast<int>(pending));
  if (!dialogs::confirm(this, I18n::tr("Discard pending changes?"), discardMessage)) return false;
  return true;
}
bool MainWindow::discardPendingChangesIfConfirmed() {
  const QPointer self(this);
  if (!promptDiscardPendingChanges() || !self) return false;
  if (pendingChangeCount() == 0) return true;
  try {
    if (!m_viewModel->discardPendingChanges()) return false;
  } catch (const std::exception& error) {
    if (self) dialogs::warning(this, I18n::tr("File staging could not be saved"), QString::fromUtf8(error.what()));
    return false;
  }
  return true;
}

void MainWindow::changeEvent(QEvent* ev) {
  QMainWindow::changeEvent(ev);
  if (ev->type() == QEvent::LayoutDirectionChange && m_settingsSurface) {
    m_settingsSurface->setBorder(layoutDirection() == Qt::RightToLeft ? Qt::RightEdge : Qt::LeftEdge);
  }
  if (ev->type() != QEvent::WindowStateChange || !isMinimized() || !m_overlayPresentation->hubPresented()) return;

  // Deferred handling rechecks minimization without reentering window-state delivery.
  QTimer::singleShot(0, this, [this]() {
    if (isMinimized() && m_overlayPresentation->hubPresented()) hide();
  });
}

void MainWindow::closeEvent(QCloseEvent* ev) {
  if (!m_viewModel->exitAllowed()) {
    ev->ignore();
    return;
  }
  if (!m_exitRequested && m_overlayPresentation->hubPresented()) {
    hide();
    ev->ignore();
    return;
  }
  const QPointer self(this);
  if (!discardPendingChangesIfConfirmed() || !self) {
    if (self) m_exitRequested = false;
    ev->ignore();
    return;
  }
  QMainWindow::closeEvent(ev);
}

void MainWindow::showEvent(QShowEvent* ev) {
  QMainWindow::showEvent(ev);
  m_chrome->applyTitleBarTheme();
  if (m_initialGeometryPending) {
    m_initialGeometryPending = false;
    // The first show uses measured child geometry for final sizing and placement.
    m_chrome->initializeGeometry();
    QCoreApplication::sendPostedEvents(nullptr, QEvent::LayoutRequest);
    PagedWindowLayout::forWindow(this).fit(true);
  }
}

void MainWindow::resizeEvent(QResizeEvent* event) {
  QMainWindow::resizeEvent(event);
  const auto density = [](const QSize& size) {
    return std::tuple(size.width() <= design::compactWindowWidth, size.height() <= design::shortWindowHeight, size.height() <= design::smallWindowHeight);
  };
  PagedWindowLayout::forWindow(this).observeResize(event->size());
  const auto requested = PagedWindowLayout::forWindow(this).requestedSize();
  // Layout managers handle ordinary pixel changes. Reapplying all row sizes,
  // margins and spacers here invalidates the full layout on every native resize
  // step, including a top-edge resize that also changes the client origin.
  if (density(m_layoutDensitySize.isValid() ? m_layoutDensitySize : event->oldSize()) != density(requested)) updateLayoutDensity();
}
void MainWindow::updateLayoutDensity() {
  const auto requested = PagedWindowLayout::forWindow(this).requestedSize();
  const auto layoutSize = requested.isValid() ? requested : size();
  m_layoutDensitySize = layoutSize;
  const bool shortWindow = layoutSize.height() <= design::shortWindowHeight;
  const bool compact = layoutSize.width() <= design::compactWindowWidth;
  if (m_tabs) {
    m_tabs->tabBar()->setFixedHeight(shortWindow ? 38 : 47);
    m_tabs->setCompact(shortWindow);
    if (auto* workspace = m_workspaceStack ? m_workspaceStack->parentWidget() : m_tabs->parentWidget(); workspace && workspace->layout())
      workspace->layout()->setContentsMargins(compact ? 18 : 24, 0, compact ? 18 : 24, design::workspaceBottomPadding);
  }
  for (auto& tab : m_volumeTabs)
    if (tab) tab->setLayoutSize(layoutSize);
  if (m_global) m_global->setLayoutSize(layoutSize);
  if (auto* settings = m_settingsSurface) {
    const bool small = layoutSize.height() <= design::smallWindowHeight;
    const QMargins margins(compact ? 16 : 22, small ? 10 : shortWindow ? 13 : 23, compact ? 15 : 21, small ? 10 : shortWindow ? 13 : 17);
    auto* scroll = m_settingsScroll;
    if (auto* layout = scroll && scroll->widget() ? scroll->widget()->layout() : nullptr) {
      layout->setContentsMargins(margins);
      layout->setSpacing(shortWindow ? 10 : 18);
    }
    const int preferred = compact ? design::compactSettingsWidth : design::settingsWidth;
    const int contentMinimum = m_global ? m_global->minimumSizeHint().width() : 0;
    const int minimum = scroll ? scroll->minimumSizeHint().width() : contentMinimum + margins.left() + margins.right();
    settings->setFixedWidth(std::max(preferred, minimum));
  }
}

bool MainWindow::nativeEvent(const QByteArray& type, void* message, qintptr* result) {
  return (m_chrome && m_chrome->nativeEvent(message, result)) || QMainWindow::nativeEvent(type, message, result);
}

void MainWindow::refreshEnhancedModeIcon() {
  if (!m_actEnhancedMode) return;
  auto* button = m_commands ? m_commands->buttonForAction(m_actEnhancedMode) : nullptr;
  if (!button) return;
  using Tone = presentation::EnhancedModeStatusPresenter::IconTone;
  switch (m_viewModel->enhancedModeIconTone()) {
    case Tone::Default:
      clearButtonIconColor(button);
      break;
    case Tone::Accent:
      setButtonIconColorRole(button, design::Color::Accent);
      break;
    case Tone::Success:
      setButtonIconColorRole(button, design::Color::Success);
      break;
    case Tone::Warning:
      setButtonIconColorRole(button, design::Color::Warning);
      break;
  }
}

void MainWindow::refreshThemedUi() {
  m_overlayPresentation->refreshActionIcon();
  if (m_actTheme) {
    const bool isDark = ThemeManager::instance().current() == app::Theme::Dark;
    m_actTheme->setIcon(QIcon(isDark ? QStringLiteral(":/icons/theme_sun.svg") : QStringLiteral(":/icons/theme_moon.svg")));
  }
}

std::size_t MainWindow::pendingChangeCount() const { return m_viewModel->pendingChangeCount(); }

void MainWindow::updatePendingSummary() {
  const std::size_t pending = pendingChangeCount();
  if (m_statusSurface) m_statusSurface->setPending(pending);
  if (auto* commands = m_commands; commands && m_actPlan) {
    auto* button = commands->buttonForAction(m_actPlan);
    setButtonRole(button, pending > 0 ? ButtonRole::Primary : ButtonRole::Quiet);
  }
}

void MainWindow::rebuildTabs() {
  // Stable volume identities preserve hidden-partition selections separately.
  const QString prevIdentity = m_tabs->currentIndex() >= 0 ? m_tabs->tabBar()->tabData(m_tabs->currentIndex()).toString() : QString();
  QMap<QString, VolumeTab::InfoPage> prevInfoTab;
  for (const auto& t : std::as_const(m_volumeTabs))
    if (t) prevInfoTab.insert(t->volumeIdentity(), t->activeInfoPage());

  // QTabWidget::clear() does not destroy pages; deferred deletion preserves active signal senders.
  for (const auto& t : std::as_const(m_volumeTabs))
    if (t) t->deleteLater();
  m_tabs->clear();
  setAccentTab(m_tabs->tabBar(), -1);
  m_volumeTabs.clear();

  for (const auto& page : m_viewModel->volumePages()) {
    auto model = page.model;
    auto staging = page.hasStaging ? m_viewModel->fileStagingModel(model) : nullptr;
    auto* tab = new VolumeTab(std::move(model), *m_fileDialogs, std::move(staging), m_viewModelFactory, this, m_compatibilityMode);
    const int idx = m_tabs->addTab(tab, QIcon(page.icon), page.title);
    if (page.system) setAccentTab(m_tabs->tabBar(), idx);
    m_tabs->tabBar()->setTabData(idx, page.identity);
    m_tabs->setTabToolTip(idx, page.tooltip);
    if (const auto it = prevInfoTab.constFind(page.identity); it != prevInfoTab.constEnd()) {
      tab->setActiveInfoPage(it.value());
    }
    m_volumeTabs.push_back(tab);
    connect(tab, &VolumeTab::overlayFilesRequested, this, [this, identity = page.identity] { showOverlayFiles(identity); });
    connect(tab, &VolumeTab::refreshRequested, this, &MainWindow::refresh);
    connect(tab, &VolumeTab::statusHint, this, &MainWindow::showTransientHint);
    connect(tab, &VolumeTab::selectionDetailChanged, this, [this, tab](const QString& detail) {
      if (m_tabs->currentWidget() == tab) setStatusDetail(detail);
    });
    connect(tab, &VolumeTab::commitFileRequested, this, &MainWindow::commitFilePath);
    if (m_revealFile) connect(tab, &VolumeTab::revealFileRequested, this, m_revealFile);
    connect(tab, &VolumeTab::commitFileDeletionRequested, this, &MainWindow::commitFileDeletionPath);
    connect(tab, &VolumeTab::commitRegistryRequested, this, &MainWindow::commitRegistryKey);
    connect(tab, &VolumeTab::commitRegistryDeletionRequested, this, &MainWindow::commitRegistryDeletionKey);
    connect(tab, &VolumeTab::fullCommitRequested, this, [this] {
      if (!m_viewModel->overlayMaintenance()) return;
      OwnedModal<FullCommitDialog> dialog(m_viewModel->overlayMaintenance(), this);
      dialog->exec();
    });
  }

  if (!prevIdentity.isEmpty()) {
    for (int i = 0; i < m_tabs->count(); ++i) {
      if (m_tabs->tabBar()->tabData(i).toString() == prevIdentity) {
        m_tabs->setCurrentIndex(i);
        break;
      }
    }
  }
}

void MainWindow::showOverlayFiles(const QString& volumeIdentity) {
  const auto volume = m_viewModel->configuration()->volume(volumeIdentity);
  if (!volume) return;
  auto& dialog = m_overlayFiles[volumeIdentity];
  if (dialog) {
    dialog->show();
    dialog->raise();
    dialog->activateWindow();
    return;
  }
  auto next = createOverlayFilesDialog(volume->volume());
  if (!next) return;
  dialog = next.release();
  dialog->setAttribute(Qt::WA_DeleteOnClose);
  dialog->show();
}

std::unique_ptr<OverlayFilesDialog> MainWindow::createOverlayFilesDialog(const core::VolumeInfo& volume) {
  auto model = m_viewModel->overlayFilesModel(volume);
  if (!model) return {};
  auto dialog = std::make_unique<OverlayFilesDialog>(std::move(model), *m_fileDialogs, this);
  connect(dialog.get(), &OverlayFilesDialog::commitFileRequested, this,
          [this](const QString& path, const std::optional<app::FileCommitTarget>& target) { commitFilePath(path, target); });
  if (m_revealFile) connect(dialog.get(), &OverlayFilesDialog::revealFileRequested, this, m_revealFile);
  return dialog;
}

void MainWindow::refresh() {
  const QPointer self(this);
  if (!m_viewModel->interactionState().refreshEnabled || !promptDiscardPendingChanges() || !self) return;
  m_viewModel->refreshDiscardingChanges();
}

void MainWindow::applyCommittedState(const bool volumePagesReplaced) {
  if (!m_viewModel->hasCommittedState() || !m_global || !m_tabs) return;

  // An unavailable UWF capability is still a committed snapshot with volume inventory.
  QVector<QPointer<OverlayFilesDialog>> staleDialogs;
  m_overlayFiles.removeIf([this, &staleDialogs](auto entry) {
    const auto& dialog = entry.value();
    if (!dialog) return true;
    const auto volume = m_viewModel->configuration()->volume(entry.key());
    if (volume && volume->driveLetter() == dialog->driveLetter()) return false;
    staleDialogs.append(dialog);
    return true;
  });
  for (const auto& dialog : staleDialogs)
    if (dialog) dialog->close();
  if (volumePagesReplaced) rebuildTabs();
  updateInteractionAvailability();
  updateLayoutDensity();
  updateStatusBaseline();
}

void MainWindow::setStatusDetail(const QString& text) {
  if (m_statusSurface) m_statusSurface->setDetail(text);
  updateStatusBaseline();
  if (m_statusCtl) m_statusCtl->restoreAfter(0);
}

void MainWindow::updateStatusBaseline() {
  if (!m_statusCtl) return;
  if (m_statusSurface && !m_statusSurface->detail().isEmpty()) {
    m_statusCtl->setBaseline({});
  } else if (m_viewModel->hasCommittedState() && !m_viewModel->uwfAvailable()) {
    m_statusCtl->setBaseline(I18n::tr("UWF is not available"));
  } else if (const auto restriction = m_viewModel->configurationWriteRestriction(); !restriction.isEmpty()) {
    m_statusCtl->setBaseline(restriction);
  } else {
    m_statusCtl->setBaseline(m_global ? m_global->usageWarningText() : QString{});
  }
}

void MainWindow::updateInteractionAvailability() {
  const auto view = m_viewModel->interactionState();
  if (m_statusSurface) m_statusSurface->setRuntimeModes(m_viewModel->runtimeModesText(m_compatibilityMode));
  if (m_overlayPresentation) m_overlayPresentation->setOperationAvailability(view.powerEnabled, view.exitEnabled);
  if (!m_global) return;
  renderWorkspace();

  m_global->setToolTip(view.configurationHint);
  if (m_statusSurface && view.accessKnown) m_statusSurface->setAccess(view.elevated);
  if (m_actRefresh) m_actRefresh->setEnabled(view.refreshEnabled);
  if (m_actImport) {
    m_actImport->setEnabled(view.configurationEnabled);
    m_actImport->setToolTip(view.importHint);
  }
  if (m_actPlan) {
    m_actPlan->setEnabled(view.reviewEnabled);
    m_actPlan->setToolTip(view.reviewHint);
  }
  if (m_actShutdown) {
    m_actShutdown->setEnabled(view.powerEnabled);
    m_actShutdown->setToolTip(view.shutdownHint);
  }
  if (m_actRestart) {
    m_actRestart->setEnabled(view.powerEnabled);
    m_actRestart->setToolTip(view.restartHint);
  }
  // An unavailable UWF snapshot does not establish the process's access level.
  // Keep the independent service settings reachable until access is known.
  if (m_actEnhancedMode) m_actEnhancedMode->setEnabled(view.enhancedModeEnabled);

  // Page-level admission also blocks writes while reconciliation is required.
  // Keep the diagnostic's Read again button reachable; editors and commands
  // inside the page retain their separate failed-state admission.
  const bool retryAvailable = view.refreshEnabled && m_viewModel->workspaceDiagnostic().has_value();
  for (auto& tab : m_volumeTabs) {
    if (!tab) continue;
    tab->setToolTip(view.configurationHint);
    tab->setEnabled(view.volumePagesEnabled || retryAvailable);
  }
  updateStatusBaseline();
}

void MainWindow::requestSafeShutdown() { m_viewModel->safeShutdown(); }
void MainWindow::requestSafeRestart() { m_viewModel->safeRestart(); }
void MainWindow::requestDirectRestart() { m_viewModel->directRestart(); }

void MainWindow::renderWorkspace() {
  const auto diagnostic = m_viewModel->workspaceDiagnostic();
  m_workspaceState->setAction(I18n::tr("Read again"), QIcon(QStringLiteral(":/icons/refresh.svg")));
  m_workspaceState->setText(I18n::tr("UWF is currently unavailable"),
                            presentation::uwfUnavailableGuidanceText(m_compatibilityMode) + u'\n' + diagnostic.value_or(QString{}));
  m_workspaceStack->setCurrentWidget(diagnostic && m_volumeTabs.isEmpty() ? static_cast<QWidget*>(m_workspaceState) : m_tabs);
}

void MainWindow::showPlan() {
  if (!m_viewModel->configurationReviewAllowed()) return;
  // Toolbar clicks do not move focus; clearing it commits spinbox edits before plan collection.
  if (QWidget* fw = QApplication::focusWidget()) fw->clearFocus();

  m_viewModel->requestReview();
}

void MainWindow::showImport() {
  auto model = m_viewModel->importModel();
  if (!model) return;
  const QPointer self(this);
  OwnedModal<ImportDialog> dlg(std::move(model), *m_fileDialogs, this);
  dlg->exec();
  if (self && dlg && dlg->reviewRequested()) showPlan();
}

void MainWindow::showAbout() {
  const QPointer self(this);
  OwnedModal<AboutDialog> dlg(this);
  connect(dlg.get(), &AboutDialog::systemInformationRequested, dlg.get(), [self, owner = dlg.get()] {
    if (self) self->openSystemInformation(owner);
  });
  const auto exporter = m_viewModel->userConfigExportModel();
  if (exporter) {
    dlg->setConfigurationExportEnabled(exporter->canExport());
    connect(dlg.get(), &AboutDialog::configurationExportRequested, exporter.get(), [self, exporter = exporter.get()] {
      if (!self) return;
      app::UserConfig config;
      config.theme = ThemeManager::instance().configuredOverride();
      config.language = I18n::instance().configuredOverride();
      config.hubVisible = self->m_overlayPresentation->hubRequestedVisible();
      exporter->exportConfig(config);
    });
    connect(exporter.get(), &presentation::UserConfigExportViewModel::exportStarted, dlg.get(),
            [about = dlg.get()] { about->setConfigurationExportEnabled(false); });
    connect(exporter.get(), &presentation::UserConfigExportViewModel::exportFinished, dlg.get(), &AboutDialog::showConfigurationResult);
  }
  dlg->exec();
}

void MainWindow::showLogs() {
  OwnedModal<LogViewerDialog> dlg(m_viewModelFactory->log(), this);
  dlg->exec();
}

void MainWindow::showSystemInformation() { openSystemInformation(this); }

void MainWindow::openSystemInformation(QWidget* owner) {
  OwnedModal<SystemInformationDialog> dialog(SystemInformationDialog::LiveRequest{*m_systemInformation, m_viewModel->diagnosticContext(m_compatibilityMode)},
                                             owner);
  dialog->exec();
}

void MainWindow::showServicingMode() {
  const QPointer self(this);
  auto& model = *m_viewModel;
  OwnedModal<PanelDialog> dialog(this);
  dialog->setObjectName(QStringLiteral("servicingModeDialog"));
  dialog->setHeaderIcon(QIcon(QStringLiteral(":/icons/settings.svg")));
  auto* layout = new DialogLayout(dialog.get(), DialogContent::Form, {560, 0});
  layout->setAutoSizeToContent(true);
  auto* explanation = new TextLabel({}, TextStyle::Body, dialog.get());
  explanation->setWordWrap(true);
  auto* sessions = new TextLabel({}, TextStyle::Body, dialog.get());
  sessions->setWordWrap(true);
  auto* status = new TextLabel({}, TextStyle::Caption, dialog.get());
  status->setWordWrap(true);
  for (auto* label : {explanation, sessions, status}) {
    label->setTextFormat(Qt::PlainText);
    layout->body()->addWidget(label);
  }
  auto* actions = new QWidget(dialog.get());
  auto* row = new FlowLayout(actions);
  row->setContentsMargins(0, 0, 0, 0);
  auto* refresh = new QPushButton(actions);
  auto* enable = new QPushButton(actions);
  auto* disable = new QPushButton(actions);
  auto* restart = new QPushButton(actions);
  for (auto* button : {refresh, enable, disable, restart}) {
    setDialogAction(button, button == restart ? DialogAction::Primary : DialogAction::Secondary);
    button->setAutoDefault(false);
    row->addWidget(button);
  }
  layout->body()->addWidget(actions);
  dialog->closeButton()->setFocus(Qt::OtherFocusReason);

  const auto title = [] { return I18n::tr("Windows Update servicing"); };
  const auto description = [] { return I18n::tr("Windows temporarily suspends UWF protection during servicing and restores it after updates finish."); };
  const auto stateText = [](const std::optional<bool> value) { return !value ? I18n::tr("Unavailable") : *value ? I18n::tr("Enabled") : I18n::tr("Disabled"); };
  bool restartRequested = false;
  QString failure;
  const auto render = [&] {
    if (restartRequested && !model.refreshing()) {
      if (model.servicingMode(false) == true && model.powerActionsAllowed()) {
        dialog->accept();
        return;
      }
      restartRequested = false;
      failure = I18n::tr("Refresh and verify the next-session servicing state before restarting.");
    }
    dialog->setWindowTitle(title());
    explanation->setText(description());
    sessions->setText(I18n::tr("Current session: %1\nNext session: %2").arg(stateText(model.servicingMode(true)), stateText(model.servicingMode(false))));
    refresh->setText(I18n::tr("Refresh"));
    enable->setText(I18n::tr("Enable servicing…"));
    disable->setText(I18n::tr("Cancel servicing…"));
    restart->setText(I18n::tr("Enable and restart…"));
    refresh->setEnabled(model.interactionState().refreshEnabled && !model.refreshing());
    enable->setEnabled(model.servicingChangeAllowed(true));
    disable->setEnabled(model.servicingChangeAllowed(false));
    restart->setEnabled(model.servicingChangeAllowed(true, true));
    restart->setToolTip(model.pendingChangeCount() ? I18n::tr("Apply or discard pending changes before restarting.") : QString{});
    dialog->setRejectionEnabled(!model.changingServicingMode() && !restartRequested);
    const auto detail = model.changingServicingMode() || model.refreshing() ? I18n::tr("Please wait for the operation to finish.")
                        : !failure.isEmpty()                                ? failure
                        : !model.maintenanceActionsAllowed()                ? model.maintenanceActionRestriction()
                                                                            : QString{};
    status->setText(detail);
    status->setVisible(!detail.isEmpty());
  };
  const auto confirmChange = [&](const bool enabled, const bool restartAfter) {
    if (!model.servicingChangeAllowed(enabled, restartAfter)) return;
    const auto message = enabled ? (description() + u'\n' + I18n::tr("Save your work before restarting. Windows may restart more than once during servicing."))
                                 : I18n::tr("Turn off servicing mode for the next session?");
    const auto* action = restartAfter ? restart : enabled ? enable : disable;
    if (!dialogs::confirm(dialog.get(), {title(), message, action->text(), DialogAction::Primary}) || !self || !dialog) return;
    failure.clear();
    model.changeServicingMode(enabled, restartAfter);
  };
  connect(refresh, &QPushButton::clicked, dialog.get(), [&] {
    failure.clear();
    model.refresh();
  });
  connect(enable, &QPushButton::clicked, dialog.get(), [&] { confirmChange(true, false); });
  connect(disable, &QPushButton::clicked, dialog.get(), [&] { confirmChange(false, false); });
  connect(restart, &QPushButton::clicked, dialog.get(), [&] { confirmChange(true, true); });
  connect(&model, &presentation::MainWindowViewModel::interactionAvailabilityChanged, dialog.get(), render);
  connect(&model, &presentation::MainWindowViewModel::stateCommitted, dialog.get(), render);
  connect(&model, &presentation::MainWindowViewModel::servicingModeFinished, dialog.get(), [&](const QString& error, const bool shouldRestart) {
    if (!error.isEmpty()) failure = I18n::tr("Could not change servicing mode. %1").arg(error);
    restartRequested = shouldRestart;
    render();
  });
  I18n::bind(dialog.get(), render);
  if (!model.refreshing()) model.refresh();
  if (dialog && dialog->exec() == QDialog::Accepted && self && restartRequested)
    QTimer::singleShot(0, this, &MainWindow::requestSafeRestart);
}

void MainWindow::showEnhancedMode() {
  auto model = m_viewModel->enhancedModeModel();
  if (!model) return;
  const QPointer self(this);
  OwnedModal<EnhancedModeDialog> dialog(std::move(model), this);
  dialog->exec();
  if (self && dialog) m_viewModel->refreshEnhancedModeStatus();
}

void MainWindow::commitFilePath(const QString& path, const std::optional<app::FileCommitTarget>& fileTarget,
                                const std::optional<app::CommitTargetKind>& expectedKind) {
  const auto dispatcher = m_commit;
  if (m_viewModel->maintenanceActionsAllowed()) dispatcher->commitFilePath(path, fileTarget, expectedKind);
}
void MainWindow::commitFileDeletionPath(const QString& path, const std::optional<app::FileCommitTarget>& fileTarget,
                                        const std::optional<app::CommitTargetKind>& expectedKind) {
  const auto dispatcher = m_commit;
  if (m_viewModel->maintenanceActionsAllowed()) dispatcher->commitFileDeletionPath(path, fileTarget, expectedKind);
}
void MainWindow::commitRegistryKey(const QString& key, const std::optional<QString>& valueName) {
  const auto dispatcher = m_commit;
  if (m_viewModel->maintenanceActionsAllowed()) dispatcher->commitRegistryKey(key, valueName);
}
void MainWindow::commitRegistryDeletionKey(const QString& key, const std::optional<QString>& valueName) {
  const auto dispatcher = m_commit;
  if (m_viewModel->maintenanceActionsAllowed()) dispatcher->commitRegistryDeletionKey(key, valueName);
}

}  // namespace uwf::ui

#include "moc_MainWindow.cpp"
