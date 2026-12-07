// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#include "presentation/views/files/FilePickerDialog.h"

#include <QAbstractButton>
#include <QDialogButtonBox>
#include <QDir>
#include <QGridLayout>
#include <QHeaderView>
#include <QIcon>
#include <QItemSelectionModel>
#include <QLineEdit>
#include <QListView>
#include <QMouseEvent>
#include <QPersistentModelIndex>
#include <QPointer>
#include <QPushButton>
#include <QScopedValueRollback>
#include <QSet>
#include <QShortcut>
#include <QSignalBlocker>
#include <QStackedWidget>
#include <QTableView>
#include <QVBoxLayout>
#include <utility>

#include "application/paths/PathPolicy.h"
#include "presentation/appearance/I18n.h"
#include "presentation/controls/clipboard/ClipboardText.h"
#include "presentation/controls/feedback/BusyIndicator.h"
#include "presentation/controls/inputs/SearchField.h"
#include "presentation/controls/inputs/SelectBox.h"
#include "presentation/controls/layout/AlignedGraphic.h"
#include "presentation/controls/layout/Surface.h"
#include "presentation/controls/navigation/CommandMenu.h"
#include "presentation/controls/navigation/NavigationListDelegate.h"
#include "presentation/controls/tables/SelectionListView.h"
#include "presentation/controls/tables/TablePresentation.h"
#include "presentation/controls/text/IconView.h"
#include "presentation/controls/text/TextLabel.h"
#include "presentation/design/theme/DesignProperties.h"
#include "presentation/design/theme/DesignSystem.h"
#include "presentation/dialogs/DialogLayout.h"
#include "presentation/dialogs/Dialogs.h"
#include "presentation/dialogs/ModalExecution.h"
#include "presentation/models/ItemRoles.h"
#include "presentation/viewmodels/files/FilePickerViewModel.h"

namespace uwf::ui {
class FilePickerState final : public QWidget {
 public:
  explicit FilePickerState(QWidget* parent)
      : QWidget(parent),
        m_symbols(new QStackedWidget(this)),
        m_icon(new IconView({}, 20, design::Color::Muted, m_symbols)),
        m_spinner(new BusyIndicator(m_symbols)),
        m_title(new TextLabel({}, TextStyle::Caption, this)),
        m_description(new TextLabel({}, TextStyle::Caption, this)),
        m_actions(new QWidget(this)),
        m_retry(new QPushButton(I18n::tr("Retry"), m_actions)),
        m_details(new QPushButton(I18n::tr("Error details"), m_actions)) {
    setObjectName(QStringLiteral("filePickerPlaceholder"));
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Ignored);
    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(20, 8, 20, 8);
    layout->setSpacing(6);
    layout->addStretch();
    auto* heading = new QWidget(this);
    heading->setMaximumWidth(420);
    auto* row = new QHBoxLayout(heading);
    row->setContentsMargins(0, 0, 0, 0);
    row->setSpacing(8);
    m_symbols->setFixedSize(20, 20);
    m_spinner->setStrokeWidth(1.3);
    m_spinner->setColorRole(design::Color::Muted);
    m_symbols->addWidget(m_icon);
    m_symbols->addWidget(m_spinner);
    auto titleFont = m_title->font();
    titleFont.setPixelSize(14);
    titleFont.setWeight(QFont::DemiBold);
    m_title->setFont(titleFont);
    m_title->setLineHeight(1.4);
    m_title->setWordWrap(true);
    m_title->setObjectName(QStringLiteral("filePickerStateTitle"));
    row->addWidget(new AlignedGraphic(m_symbols, m_title, heading));
    row->addWidget(m_title, 1);
    layout->addWidget(heading, 0, Qt::AlignHCenter);
    m_description->setObjectName(QStringLiteral("filePickerStateDescription"));
    m_description->setColorRole(design::Color::Muted);
    m_description->setWordWrap(true);
    m_description->setLineHeight(1.5);
    m_description->setAlignment(Qt::AlignHCenter | Qt::AlignTop);
    m_description->setMaximumWidth(420);
    layout->addWidget(m_description, 0, Qt::AlignHCenter);
    auto* actions = new QHBoxLayout(m_actions);
    actions->setContentsMargins(0, 0, 0, 0);
    actions->setSpacing(8);
    m_retry->setObjectName(QStringLiteral("filePickerRetry"));
    m_retry->setIcon(QIcon(QStringLiteral(":/icons/refresh.svg")));
    m_details->setObjectName(QStringLiteral("filePickerErrorDetails"));
    setButtonRole(m_details, ButtonRole::Quiet);
    for (auto* button : {m_retry, m_details}) {
      button->setFixedHeight(30);
      actions->addWidget(button);
    }
    layout->addWidget(m_actions, 0, Qt::AlignHCenter);
    layout->addStretch();
  }
  void render(const bool loading, const bool failed, const QIcon& icon, const QString& title, const QString& description) {
    m_symbols->setCurrentWidget(loading ? static_cast<QWidget*>(m_spinner) : m_icon);
    m_icon->setIcon(icon);
    m_icon->setColorRole(failed ? design::Color::Danger : design::Color::Muted);
    m_title->setText(title);
    m_description->setText(description);
    m_actions->setVisible(failed);
  }
  [[nodiscard]] QPushButton* retryButton() const { return m_retry; }
  [[nodiscard]] QPushButton* detailsButton() const { return m_details; }

 private:
  QStackedWidget* m_symbols;
  IconView* m_icon;
  BusyIndicator* m_spinner;
  TextLabel* m_title;
  TextLabel* m_description;
  QWidget* m_actions;
  QPushButton* m_retry;
  QPushButton* m_details;
};

namespace {
using Mode = presentation::FilePickerViewModel::Mode;
using State = presentation::ContentLoadState;
class PickerTable final : public QTableView {
 public:
  explicit PickerTable(QWidget* parent) : QTableView(parent) {}

 protected:
  QItemSelectionModel::SelectionFlags selectionCommand(const QModelIndex& index, const QEvent* event) const override {
    if (selectionMode() == ExtendedSelection && index.isValid() && event && event->type() == QEvent::MouseButtonPress) {
      const auto* mouse = static_cast<const QMouseEvent*>(event);
      if (mouse->button() == Qt::LeftButton && mouse->modifiers() == Qt::NoModifier) return QItemSelectionModel::Toggle | QItemSelectionModel::Rows;
    }
    return QTableView::selectionCommand(index, event);
  }
};
QListView* createPlacesView(presentation::FilePickerViewModel& model, QWidget* parent) {
  auto* view = new SelectionListView(parent);
  view->setObjectName(QStringLiteral("filePickerPlaces"));
  view->setModel(model.placesModel());
  view->setItemDelegate(new NavigationListDelegate(view));
  view->setEditTriggers(QAbstractItemView::NoEditTriggers);
  view->setSelectionMode(QAbstractItemView::SingleSelection);
  view->setMouseTracking(true);
  view->setVerticalScrollMode(QAbstractItemView::ScrollPerPixel);
  view->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
  view->setFrameShape(QFrame::NoFrame);
  setTransparentSurface(view, true);
  const auto navigate = [&model](const QModelIndex& index) {
    const auto path = index.data(presentation::PathRole).toString();
    if (!path.isEmpty()) model.navigate(path);
  };
  QObject::connect(view, &QListView::clicked, &model, navigate);
  QObject::connect(view, &QListView::activated, &model, navigate);
  auto* activate = new QShortcut(QKeySequence(Qt::Key_Space), view);
  activate->setContext(Qt::WidgetShortcut);
  QObject::connect(activate, &QShortcut::activated, &model, [view, navigate] { navigate(view->currentIndex()); });
  return view;
}
QPushButton* navigationButton(const QString& resource, const QString& label, QWidget* parent) {
  auto* button = new QPushButton(QIcon(resource), {}, parent);
  button->setFixedSize(32, 32);
  setButtonRole(button, ButtonRole::Quiet);
  setAccessibleLabel(button, label);
  button->setToolTip(label);
  return button;
}
}  // namespace
FilePickerDialog::FilePickerDialog(std::shared_ptr<presentation::FilePickerViewModel> model, const QString& title, QWidget* parent)
    : PanelDialog(parent),
      m_model(std::move(model)),
      m_address(new QLineEdit(this)),
      m_search(new SearchField(this)),
      m_name(new QLineEdit(this)),
      m_filter(new SelectBox(this)),
      m_table(new PickerTable(this)),
      m_pages(new QStackedWidget(this)),
      m_state(new FilePickerState(this)),
      m_count(new TextLabel({}, TextStyle::Eyebrow, this)) {
  setObjectName(QStringLiteral("filePickerDialog"));
  setWindowTitle(title);
  const auto mode = m_model->mode();
  const bool folder = mode == Mode::Directory;
  const bool saving = mode == Mode::SaveFile;
  const bool mixed = mode == Mode::Mixed;
  auto* frame = new DialogLayout(this, DialogContent::Form, QSize(design::panelWidth, design::panelHeight), QSize(720, 550));
  auto* body = frame->body();
  body->setSpacing(17);

  buildNavigationToolbar(body);
  buildBrowserSurface(body, folder);
  buildSelectionFooter(body, frame, folder, saving, mixed);
  bindModelAndShortcuts();
  renderState();
}

void FilePickerDialog::buildNavigationToolbar(QVBoxLayout* body) {
  auto* toolbar = new QHBoxLayout();
  toolbar->setSpacing(12);
  auto* navigation = new QHBoxLayout();
  navigation->setSpacing(2);
  m_back = navigationButton(QStringLiteral(":/icons/page_previous.svg"), I18n::tr("Back"), this);
  m_up = navigationButton(QStringLiteral(":/icons/arrow_up.svg"), I18n::tr("Up one folder"), this);
  m_up->setObjectName(QStringLiteral("filePickerUp"));
  m_refresh = navigationButton(QStringLiteral(":/icons/refresh.svg"), I18n::tr("Refresh folder"), this);
  navigation->addWidget(m_back);
  navigation->addWidget(m_up);
  navigation->addWidget(m_refresh);
  toolbar->addLayout(navigation);
  m_address->setObjectName(QStringLiteral("pickerAddress"));
  setAccessibleLabel(m_address, I18n::tr("Folder address"));
  m_address->setFixedHeight(35);
  m_address->addAction(QIcon(QStringLiteral(":/icons/folder.svg")), QLineEdit::LeadingPosition);
  auto addressFont = m_address->font();
  addressFont.setPixelSize(13);
  addressFont.setFamilies(DesignSystem::monospaceFamilies());
  m_address->setFont(addressFont);
  toolbar->addWidget(m_address, 1);
  m_search->setObjectName(QStringLiteral("pickerSearch"));
  m_search->setPlaceholderText(I18n::tr("Search this folder"));
  setAccessibleLabel(m_search, m_search->placeholderText());
  m_search->setFixedHeight(35);
  m_search->setFixedWidth(207);
  toolbar->addWidget(m_search, 0);
  body->addLayout(toolbar);
}

void FilePickerDialog::buildBrowserSurface(QVBoxLayout* body, const bool folder) {
  auto* browser = new Surface(design::Color::Surface, this);
  browser->setBorder(Qt::LeftEdge | Qt::TopEdge | Qt::RightEdge | Qt::BottomEdge, 6);
  browser->setClipContent(true);
  browser->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Ignored);
  auto* browserRow = new QHBoxLayout(browser);
  browserRow->setContentsMargins(1, 1, 1, 1);
  browserRow->setSpacing(0);
  auto* places = m_placesSurface = new Surface(design::Color::SurfaceSoft, browser);
  places->setFixedWidth(177);
  syncDirectionalChrome();
  auto* placesLayout = new QVBoxLayout(places);
  placesLayout->setContentsMargins(7, 9, 7, 9);
  placesLayout->setSpacing(0);
  m_places = createPlacesView(*m_model, places);
  placesLayout->addWidget(m_places, 1);
  browserRow->addWidget(places);
  auto* content = new QWidget(browser);
  content->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Ignored);
  auto* contentLayout = new QVBoxLayout(content);
  contentLayout->setContentsMargins(0, 0, 0, 0);
  contentLayout->setSpacing(0);
  auto* listToolbar = new Surface(design::Color::Surface, content);
  listToolbar->setBorder(Qt::BottomEdge);
  listToolbar->setFixedHeight(43);
  auto* listCommands = new QHBoxLayout(listToolbar);
  listCommands->setContentsMargins(14, 0, 14, 0);
  auto* heading = new TextLabel(folder ? I18n::tr("Folders") : I18n::tr("Files and folders"), TextStyle::Caption, listToolbar);
  heading->setColorRole(design::Color::Muted);
  listCommands->addWidget(heading, 1);
  auto* create = new QPushButton(QIcon(QStringLiteral(":/icons/add.svg")), I18n::tr("New folder"), listToolbar);
  m_newFolder = create;
  setButtonRole(create, ButtonRole::Quiet);
  create->setFixedHeight(30);
  auto smallFont = create->font();
  smallFont.setPixelSize(12);
  create->setFont(smallFont);
  listCommands->addWidget(create);
  contentLayout->addWidget(listToolbar);
  configureReportTable(m_table, {.selectionMode = m_model->multiple() ? QAbstractItemView::ExtendedSelection : QAbstractItemView::SingleSelection,
                                 .rowHeight = design::tableRowHeight,
                                 .iconSize = QSize(18, 18)});
  m_table->setObjectName(QStringLiteral("pickerEntries"));
  m_table->setContextMenuPolicy(Qt::CustomContextMenu);
  connect(m_table, &QWidget::customContextMenuRequested, this, [this](const QPoint& point) {
    if (m_model->busy()) return;
    const auto index = m_table->indexAt(point);
    OwnedModal<CommandMenu> menu(this);
    if (index.isValid()) {
      if (!m_table->selectionModel()->isRowSelected(index.row(), {})) m_table->selectRow(index.row());
      const QPersistentModelIndex persistent(index);
      const int row = index.row();
      menu->addAction(QIcon(m_model->isDirectory(row) ? QStringLiteral(":/icons/folder.svg") : QStringLiteral(":/icons/file.svg")),
                      m_model->isDirectory(row) ? I18n::tr("Open folder") : I18n::tr("Select this file"), menu.get(), [this, persistent] {
                        if (!persistent.isValid()) return;
                        if (m_model->isDirectory(persistent.row())) {
                          m_model->navigate(m_model->entryPath(persistent.row()));
                        } else {
                          m_table->selectRow(persistent.row());
                          m_model->selectRows({persistent.row()});
                          acceptSelection();
                        }
                      });
      menu->addAction(QIcon(QStringLiteral(":/icons/copy.svg")), I18n::tr("Copy path"), menu.get(),
                      [this] { static_cast<void>(writeClipboardText(m_model->selectedEntries().join(u'\n'))); });
      menu->addAction(QIcon(QStringLiteral(":/icons/file.svg")), I18n::tr("Rename…"), menu.get(), [this, persistent] {
        if (persistent.isValid()) renameEntry(persistent);
      });
      menu->addSeparator();
    }
    menu->addAction(QIcon(QStringLiteral(":/icons/refresh.svg")), I18n::tr("Refresh"), m_model.get(), &presentation::FilePickerViewModel::refresh);
    auto* createAction = menu->addAction(QIcon(QStringLiteral(":/icons/folder.svg")), I18n::tr("New folder"), this, &FilePickerDialog::createDirectory);
    createAction->setEnabled(m_newFolder && m_newFolder->isEnabled());
    menu->exec(m_table->viewport()->mapToGlobal(point));
  });
  m_table->setModel(m_model.get());
  m_table->horizontalHeader()->setStretchLastSection(false);
  m_table->horizontalHeader()->setSectionResizeMode(0, QHeaderView::Stretch);
  m_table->setColumnWidth(1, 150);
  m_table->setColumnWidth(2, 140);
  m_table->setColumnWidth(3, 75);
  m_table->sortByColumn(0, Qt::AscendingOrder);
  m_table->setSortingEnabled(true);
  m_pages->addWidget(m_table);
  m_pages->addWidget(m_state);
  m_pages->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Ignored);
  contentLayout->addWidget(m_pages, 1);
  auto* count = new Surface(design::Color::Surface, content);
  count->setBorder(Qt::TopEdge);
  auto* countRow = new QHBoxLayout(count);
  countRow->setContentsMargins(15, 10, 15, 10);
  m_count->setColorRole(design::Color::Faint);
  m_count->setVerticalReference(TextVerticalReference::FontMetrics);
  countRow->addWidget(m_count);
  contentLayout->addWidget(count);
  browserRow->addWidget(content, 1);
  body->addWidget(browser, 1);
}

void FilePickerDialog::buildSelectionFooter(QVBoxLayout* body, DialogLayout* frame, const bool folder, const bool saving, const bool mixed) {
  auto* fields = new QGridLayout();
  fields->setHorizontalSpacing(12);
  fields->setVerticalSpacing(10);
  auto* nameLabel = new TextLabel(mixed ? I18n::tr("Selection") : folder ? I18n::tr("Folder") : I18n::tr("File name"), TextStyle::Caption, this);
  nameLabel->setColorRole(design::Color::Muted);
  nameLabel->setBuddy(m_name);
  fields->addWidget(nameLabel, 0, 0);
  m_name->setObjectName(QStringLiteral("pickerFilename"));
  setAccessibleLabel(m_name, nameLabel->text());
  m_name->setReadOnly(folder || mixed);
  m_name->setPlaceholderText(folder   ? I18n::tr("Select the current folder")
                             : mixed  ? I18n::tr("Select files or folders")
                             : saving ? I18n::tr("Enter a file name")
                                      : I18n::tr("Select a file or enter its name"));
  auto nameFont = m_name->font();
  nameFont.setPixelSize(13);
  m_name->setFont(nameFont);
  m_name->setFixedHeight(36);
  fields->addWidget(m_name, 0, 1);
  fields->setColumnStretch(1, 1);
  if (!folder) {
    auto* type = new TextLabel(I18n::tr("File type"), TextStyle::Caption, this);
    type->setColorRole(design::Color::Muted);
    type->setBuddy(m_filter);
    fields->addWidget(type, 0, 2);
    m_filter->setObjectName(QStringLiteral("pickerFileType"));
    for (auto filters = m_model->filters(); const auto& filter : std::as_const(filters)) {
      const int pattern = static_cast<int>(filter.lastIndexOf(QStringLiteral(" (")));
      m_filter->addItem(pattern > 0 ? filter.left(pattern) : filter);
      m_filter->setItemData(m_filter->count() - 1, filter, Qt::ToolTipRole);
    }
    m_filter->setCurrentIndex(m_model->filterIndex());
    m_filter->setFixedWidth(182);
    m_filter->setFixedHeight(36);
    fields->addWidget(m_filter, 0, 3);
  } else
    m_filter->hide();
  body->addLayout(fields);
  auto* note = new QWidget(this);
  note->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
  auto* noteRow = new QHBoxLayout(note);
  noteRow->setContentsMargins(0, 0, 0, 0);
  noteRow->setSpacing(8);
  auto* hintIcon = new IconView(QIcon(QStringLiteral(":/icons/folder.svg")), 16, design::Color::Muted, note);
  auto* hint = new TextLabel(mixed                 ? I18n::tr("Files and folders can be selected together.")
                             : folder              ? I18n::tr("Select folders only.")
                             : saving              ? I18n::tr("Choose a location to save the file.")
                             : m_model->multiple() ? I18n::tr("Multiple files can be selected.")
                                                   : I18n::tr("Select a file to open."),
                             TextStyle::Caption, note);
  hint->setColorRole(design::Color::Muted);
  hint->setWordWrap(true);
  noteRow->addWidget(new AlignedGraphic(hintIcon, hint, note));
  noteRow->addWidget(hint, 1);
  auto* buttons = new QDialogButtonBox(this);
  m_accept = buttons->addButton(saving   ? I18n::tr("Save")
                                : mixed  ? I18n::tr("Add selected items")
                                : folder ? I18n::tr("Select folder")
                                         : I18n::tr("Open"),
                                QDialogButtonBox::AcceptRole);
  m_accept->setObjectName(QStringLiteral("pickerAccept"));
  setDialogAction(m_accept, DialogAction::Primary);
  m_accept->setAutoDefault(false);
  auto* cancel = buttons->addButton(I18n::tr("Cancel"), QDialogButtonBox::RejectRole);
  cancel->setDefault(true);
  cancel->setFocus(Qt::OtherFocusReason);
  frame->setActions(buttons, note);
  connect(buttons, &QDialogButtonBox::accepted, this, &FilePickerDialog::acceptSelection);
  connect(buttons, &QDialogButtonBox::rejected, this, &FilePickerDialog::reject);
}

void FilePickerDialog::bindModelAndShortcuts() {
  connect(m_back, &QAbstractButton::clicked, m_model.get(), &presentation::FilePickerViewModel::goBack);
  connect(m_up, &QAbstractButton::clicked, m_model.get(), &presentation::FilePickerViewModel::goUp);
  connect(m_refresh, &QAbstractButton::clicked, m_model.get(), &presentation::FilePickerViewModel::refresh);
  connect(m_newFolder, &QAbstractButton::clicked, this, &FilePickerDialog::createDirectory);
  connect(m_search, &QLineEdit::textChanged, this, [this](const QString& text) {
    if (!m_syncingQuery) m_model->setQuery(text);
  });
  connect(m_name, &QLineEdit::textEdited, this, [this](QString value) { m_model->setFilename(value); });
  connect(m_filter, &QComboBox::currentIndexChanged, m_model.get(), &presentation::FilePickerViewModel::setFilterIndex);
  connect(m_table->selectionModel(), &QItemSelectionModel::selectionChanged, this, [this] {
    QList<int> rows;
    if (m_resetting) return;
    for (auto selected = m_table->selectionModel()->selectedRows(); const auto& index : std::as_const(selected)) rows.append(index.row());
    m_model->selectRows(rows);
  });
  connect(m_model.get(), &QAbstractItemModel::modelAboutToBeReset, this, [this] { m_resetting = true; });
  connect(m_model.get(), &QAbstractItemModel::modelReset, this, [this] {
    const auto& selected = m_model->selectedEntries();
    const QSet<QString> selectedSet(selected.cbegin(), selected.cend());
    for (int row = 0; row < m_model->rowCount(); ++row)
      if (selectedSet.contains(m_model->entryPath(row)))
        m_table->selectionModel()->select(m_model->index(row, 0), QItemSelectionModel::Select | QItemSelectionModel::Rows);
    m_resetting = false;
  });
  connect(m_table, &QTableView::doubleClicked, this, [this](const QModelIndex& index) {
    if (!index.isValid()) return;
    if (m_model->isDirectory(index.row())) {
      m_model->navigate(m_model->entryPath(index.row()));
    } else {
      m_table->selectRow(index.row());
      m_model->selectRows({index.row()});
      acceptSelection();
    }
  });
  connect(m_state->retryButton(), &QPushButton::clicked, m_model.get(), &presentation::FilePickerViewModel::refresh);
  connect(m_state->detailsButton(), &QPushButton::clicked, this, [this] { dialogs::information(this, I18n::tr("Error details"), m_model->error()); });
  connect(&I18n::events(), &LanguageEvents::changed, m_model.get(), &presentation::FilePickerViewModel::retranslate);
  connect(m_model.get(), &presentation::FilePickerViewModel::stateChanged, this, &FilePickerDialog::renderState);
  connect(m_model.get(), &presentation::FilePickerViewModel::selectionChanged, this, &FilePickerDialog::renderSelection);
  connect(m_model.get(), &presentation::FilePickerViewModel::validationFailed, this,
          [this](const QString& error) { dialogs::warning(this, I18n::tr("Unable to select this item"), error); });
  connect(m_model.get(), &presentation::FilePickerViewModel::acceptanceFinished, this, [this](const auto status) {
    const QPointer self(this);
    if (status == presentation::FilePickerViewModel::Acceptance::Replace) {
      if (!dialogs::confirm(
              this, {I18n::tr("Replace the existing file?"),
                     I18n::tr("A file already exists at this location:\n%1\n\nSaving will replace its contents.").arg(m_model->selectedPaths().value(0)),
                     I18n::tr("Replace file"), DialogAction::Destructive}))
        return;
    } else if (status != presentation::FilePickerViewModel::Acceptance::Ready)
      return;
    if (self) accept();
  });
  for (const auto& [key, action] : {std::pair{QKeySequence(Qt::AltModifier | Qt::Key_Left), &presentation::FilePickerViewModel::goBack},
                                    std::pair{QKeySequence(Qt::AltModifier | Qt::Key_Right), &presentation::FilePickerViewModel::goForward},
                                    std::pair{QKeySequence(Qt::AltModifier | Qt::Key_Up), &presentation::FilePickerViewModel::goUp},
                                    std::pair{QKeySequence(Qt::Key_F5), &presentation::FilePickerViewModel::refresh}}) {
    auto* shortcut = new QShortcut(key, this);
    connect(shortcut, &QShortcut::activated, m_model.get(), action);
  }
  auto* addressShortcut = new QShortcut(QKeySequence(Qt::ControlModifier | Qt::Key_L), this);
  connect(addressShortcut, &QShortcut::activated, this, [this] {
    m_address->setFocus();
    m_address->selectAll();
  });
  // Consume each field's Enter action before it can fall through to the dialog
  // default button. Starting asynchronous I/O can move focus by disabling it.
  const auto bindEnter = [this](QWidget* field, auto action) {
    auto* shortcut = new QShortcut(field);
    shortcut->setKeys({QKeySequence(Qt::Key_Return), QKeySequence(Qt::Key_Enter)});
    shortcut->setContext(Qt::WidgetShortcut);
    connect(shortcut, &QShortcut::activated, this, std::move(action));
  };
  bindEnter(m_address, [this] { m_model->navigate(m_address->text()); });
  bindEnter(m_name, [this] { acceptSelection(); });
  bindEnter(m_places, [this] {
    const auto path = m_places->currentIndex().data(presentation::PathRole).toString();
    if (!path.isEmpty()) m_model->navigate(path);
  });
  bindEnter(m_table, [this] { acceptSelection(); });
}
void FilePickerDialog::changeEvent(QEvent* event) {
  PanelDialog::changeEvent(event);
  if (event->type() == QEvent::LayoutDirectionChange) syncDirectionalChrome();
}
void FilePickerDialog::syncDirectionalChrome() {
  const bool rtl = layoutDirection() == Qt::RightToLeft;
  if (m_placesSurface) m_placesSurface->setBorder(rtl ? Qt::LeftEdge : Qt::RightEdge);
  if (m_back) m_back->setIcon(QIcon(rtl ? QStringLiteral(":/icons/page_next.svg") : QStringLiteral(":/icons/page_previous.svg")));
}
void FilePickerDialog::renderState() {
  const bool busy = m_model->busy();
  const bool reading = m_model->loadState() == State::Loading && !m_model->canEditQuery();
  const bool loading = busy && m_model->progressVisible();
  const bool failed = m_model->loadState() == State::Failed;
  const QSignalBlocker block(m_address);
  if (const QString nextPath = QDir::toNativeSeparators(m_model->path()); m_address->text() != nextPath) m_address->setText(nextPath);
  {
    const QScopedValueRollback<bool> syncing(m_syncingQuery, true);
    if (const QString nextQuery = m_model->query(); m_search->text() != nextQuery) m_search->setText(nextQuery);
  }
  m_back->setEnabled(m_model->canGoBack());
  m_up->setEnabled(m_model->canGoUp());
  m_refresh->setEnabled(!busy);
  m_places->setEnabled(!busy);
  m_address->setEnabled(!busy);
  m_search->setEnabled(m_model->canEditQuery());
  m_name->setEnabled(m_model->canEditQuery());
  m_filter->setEnabled(m_model->canEditQuery());
  m_newFolder->setEnabled(!busy && !failed);
  m_table->setEnabled(!busy && !failed);
  const bool empty = m_model->rowCount() == 0;
  m_pages->setCurrentWidget(loading || failed || (!busy && empty) ? static_cast<QWidget*>(m_state) : m_table);
  m_state->render(loading, failed,
                  QIcon(failed                       ? QStringLiteral(":/icons/lock.svg")
                        : m_search->text().isEmpty() ? QStringLiteral(":/icons/folder.svg")
                                                     : QStringLiteral(":/icons/search.svg")),
                  loading                      ? reading ? I18n::tr("Reading folder") : I18n::tr("Working…")
                  : failed                     ? I18n::tr("Unable to access this folder")
                  : m_search->text().isEmpty() ? I18n::tr("This folder is empty")
                                               : I18n::tr("No matching items"),
                  loading  ? reading ? I18n::tr("Reading files and subfolders in this location…") : I18n::tr("Please wait for the operation to finish.")
                  : failed ? I18n::tr("Choose another folder, or check access permissions and retry.")
                  : m_search->text().isEmpty() ? I18n::tr("Go up one folder or choose another location.")
                                               : I18n::tr("Try another search term."));
  renderSelection();
}
void FilePickerDialog::renderSelection() {
  if (m_model->selectedEntries().isEmpty()) {
    const QScopedValueRollback<bool> resetting(m_resetting, true);
    m_table->clearSelection();
  }
  const QSignalBlocker blocker(m_name);
  const auto folderName = app::paths::fileName(m_model->path());
  const bool rootBlocked =
      m_model->mode() == Mode::Directory && !m_model->allowVolumeRoot() && m_model->selectedEntries().isEmpty() && app::paths::isDriveRoot(m_model->path());
  const QString nextName = rootBlocked ? QString{}
                           : m_model->mode() == Mode::Directory && m_model->filename().isEmpty()
                               ? folderName.isEmpty() ? QDir::toNativeSeparators(m_model->path()) : folderName
                               : m_model->filename();
  if (m_name->text() != nextName) m_name->setText(nextName);
  m_accept->setEnabled(m_model->canAccept());
  const auto selected = m_table->selectionModel()->selectedRows().count();
  const int total = m_model->rowCount();
  m_count->setText(I18n::tr("%n item(s)", nullptr, total) + (selected ? I18n::tr(" · %1 selected").arg(selected) : QString{}));
}
void FilePickerDialog::acceptSelection() { m_model->requestAcceptance(); }
std::optional<QString> FilePickerDialog::promptForName(const QString& title, const QString& accessibleName, const QString& initialText,
                                                       const QString& acceptText) {
  OwnedModal<PanelDialog> dialog(this);
  dialog->setWindowTitle(title);
  auto* frame = new DialogLayout(dialog.get(), DialogContent::Form, QSize(440, 0));
  auto* name = new QLineEdit(initialText, dialog.get());
  setAccessibleLabel(name, accessibleName);
  name->selectAll();
  frame->body()->addWidget(name);
  auto* buttons = new QDialogButtonBox(dialog.get());
  auto* acceptButton = buttons->addButton(acceptText, QDialogButtonBox::AcceptRole);
  setDialogAction(acceptButton, DialogAction::Primary);
  buttons->addButton(I18n::tr("Cancel"), QDialogButtonBox::RejectRole);
  frame->setActions(buttons);
  connect(buttons, &QDialogButtonBox::accepted, dialog.get(), &QDialog::accept);
  connect(buttons, &QDialogButtonBox::rejected, dialog.get(), &QDialog::reject);
  connect(name, &QLineEdit::returnPressed, dialog.get(), &QDialog::accept);
  const QPointer self(this);
  if (dialog->exec() != QDialog::Accepted || !self || !dialog) return std::nullopt;
  return name->text();
}
void FilePickerDialog::createDirectory() {
  if (m_model->busy()) return;
  if (const auto entered = promptForName(I18n::tr("New folder"), I18n::tr("Folder name"), I18n::tr("New folder"), I18n::tr("Create")))
    m_model->createDirectory(*entered);
}
void FilePickerDialog::renameEntry(const QPersistentModelIndex& index) {
  if (m_model->busy() || !index.isValid()) return;
  const QString originalPath = m_model->entryPath(index.row());
  if (originalPath.isEmpty()) return;
  const auto entered = promptForName(I18n::tr("Rename"), I18n::tr("File name"), app::paths::fileName(originalPath), I18n::tr("Rename"));
  if (entered && index.isValid() && m_model->entryPath(index.row()) == originalPath) m_model->renameEntry(index.row(), *entered);
}
QStringList FilePickerDialog::selectedPaths() const { return m_model->selectedPaths(); }
QVector<app::FileBrowserEntry> FilePickerDialog::selectedItems() const { return m_model->selectedItems(); }
bool FilePickerDialog::requestRejection() {
  m_model->cancel();
  return true;
}
}  // namespace uwf::ui
#include "moc_FilePickerDialog.cpp"
