// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#pragma once

#include <QHash>
#include <QMainWindow>
#include <QPointer>
#include <QVector>
#include <functional>
#include <memory>
#include <optional>

#include "application/commit/contracts/CommitPlan.h"

namespace uwf::core {
struct VolumeInfo;
}

namespace uwf::presentation {
class CommitDispatcher;
class MainWindowViewModel;
class SystemInformationViewModel;
class ViewModelFactory;
}  // namespace uwf::presentation

class QStackedWidget;
class QAction;
class QCloseEvent;
class QEvent;

namespace uwf::ui {
namespace dialogs {
class FileDialogProvider;
}

class OverlayFilesDialog;
class VolumeTab;
class GlobalStatusPanel;
class HoverHintController;
class OverlayPresentationController;
class TabView;
class TrayController;
class TransientLabel;
class WindowChromeController;
class WindowWorkflowFactory;
class StatusSurface;
class ContentState;
class Surface;
class CommandBar;
class SummaryLabel;
class VerticalScrollArea;

struct MainWindowServices {
  std::shared_ptr<presentation::ViewModelFactory> viewModelFactory;
  std::shared_ptr<WindowWorkflowFactory> workflows;
  bool taskbarHubSupported;
  std::shared_ptr<dialogs::FileDialogProvider> fileDialogs;
  std::function<void(const QString&)> revealFile;
};

struct MainWindowStartup {
  bool compatibilityMode = false;
  bool hubVisible = true;
};

class MainWindow : public QMainWindow {
  Q_OBJECT
 public:
  MainWindow(MainWindowServices services, MainWindowStartup startup, QWidget* parent = nullptr);
  ~MainWindow() override;

  // Initializes the UI and workflows without showing the main window or a taskbar entry.
  void startInTray();

  void raiseToFront();
  void setVisible(bool visible) override;
  [[nodiscard]] std::unique_ptr<OverlayFilesDialog> createOverlayFilesDialog(const core::VolumeInfo& volume);

 public slots:
  // Every user refresh entry confirms discarding the draft. Initialization and
  // ViewModel-owned reconciliation read state directly without this UI prompt.
  void refresh();
  void showPlan();
  void showImport();
  void showAbout();
  void showSystemInformation();
  void showLogs();
  void showEnhancedMode();
  void showServicingMode();
  // Directory requests are traversed into individual file commits by the workflow.
  void commitFilePath(const QString& path, const std::optional<uwf::app::FileCommitTarget>& fileTarget = {},
                      const std::optional<uwf::app::CommitTargetKind>& expectedKind = {});
  void commitFileDeletionPath(const QString& path, const std::optional<uwf::app::FileCommitTarget>& fileTarget = {},
                              const std::optional<uwf::app::CommitTargetKind>& expectedKind = {});
  // nullopt selects the whole key; a present empty name selects its default value.
  void commitRegistryKey(const QString& key, const std::optional<QString>& valueName);
  void commitRegistryDeletionKey(const QString& key, const std::optional<QString>& valueName);

 protected:
  void changeEvent(QEvent* ev) override;
  void closeEvent(QCloseEvent* ev) override;
  void showEvent(QShowEvent* ev) override;
  void resizeEvent(QResizeEvent* event) override;
  bool nativeEvent(const QByteArray& type, void* message, qintptr* result) override;

 private:
  void openSystemInformation(QWidget* owner);
  void buildUi();
  void updateLayoutDensity();
  void retranslateUi();
  // Renders only complete snapshots committed by the window model.
  void applyCommittedState(bool volumePagesReplaced = true);
  void showOverlayFiles(const QString& volumeIdentity);
  void prepareInitialUi();
  void completeInitialShow();
  // Applies model admission, including the reconciliation requirement after attempted writes.
  void updateInteractionAvailability();
  void renderWorkspace();
  void rebuildTabs();
  void updatePendingSummary();
  [[nodiscard]] std::size_t pendingChangeCount() const;
  bool discardPendingChangesIfConfirmed();
  bool promptDiscardPendingChanges();
  void showTransientHint(const QString& text, int msec) const;
  void updateStatusBaseline();
  void setStatusDetail(const QString& text);

  void refreshThemedUi();
  void refreshEnhancedModeIcon();
  void requestExit();
  void requestSafeShutdown();
  void requestSafeRestart();
  void requestDirectRestart();

  TabView* m_tabs = nullptr;
  QStackedWidget* m_workspaceStack = nullptr;
  ContentState* m_workspaceState = nullptr;
  GlobalStatusPanel* m_global = nullptr;
  StatusSurface* m_statusSurface = nullptr;
  VerticalScrollArea* m_settingsScroll = nullptr;
  Surface* m_settingsSurface = nullptr;
  CommandBar* m_commands = nullptr;
  SummaryLabel* m_systemBrief = nullptr;
  // The status surface owns the transient hint lifetime.
  TransientLabel* m_statusCtl = nullptr;
  std::unique_ptr<HoverHintController> m_hoverHints;
  std::unique_ptr<WindowChromeController> m_chrome;

  QAction* m_actRefresh = nullptr;
  QAction* m_actImport = nullptr;
  QAction* m_actPlan = nullptr;
  QAction* m_actShutdown = nullptr;
  QAction* m_actRestart = nullptr;
  QAction* m_actEnhancedMode = nullptr;
  QAction* m_actTheme = nullptr;

  bool m_initialUiPrepared = false;
  bool m_initialGeometryPending = false;
  bool m_showAfterRefresh = false;
  QSize m_layoutDensitySize;
  bool m_exitRequested = false;

  // Declaration order releases Overlay before Tray, Chrome and Hover controllers.
  std::unique_ptr<TrayController> m_tray;
  std::unique_ptr<OverlayPresentationController> m_overlayPresentation;

  std::shared_ptr<presentation::ViewModelFactory> m_viewModelFactory;
  std::shared_ptr<WindowWorkflowFactory> m_workflowFactory;
  std::shared_ptr<presentation::SystemInformationViewModel> m_systemInformation;
  std::shared_ptr<dialogs::FileDialogProvider> m_fileDialogs;
  std::function<void(const QString&)> m_revealFile;

  std::unique_ptr<presentation::MainWindowViewModel> m_viewModel;
  QVector<QPointer<VolumeTab>> m_volumeTabs;

  std::shared_ptr<presentation::CommitDispatcher> m_commit;
  QHash<QString, QPointer<OverlayFilesDialog>> m_overlayFiles;

  bool m_compatibilityMode = false;
};

}  // namespace uwf::ui
