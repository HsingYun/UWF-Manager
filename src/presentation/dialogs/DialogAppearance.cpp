// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#include "presentation/dialogs/DialogAppearance.h"

#include <QAbstractButton>
#include <QAbstractScrollArea>
#include <QAbstractSlider>
#include <QAbstractSpinBox>
#include <QApplication>
#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QEvent>
#include <QHBoxLayout>
#include <QHash>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QMouseEvent>
#include <QPointer>
#include <QPushButton>
#include <QSplitterHandle>
#include <QToolButton>
#include <QVBoxLayout>
#include <utility>

#include "presentation/appearance/ThemeManager.h"
#include "presentation/controls/layout/AlignedGraphic.h"
#include "presentation/controls/layout/Surface.h"
#include "presentation/controls/text/IconView.h"
#include "presentation/controls/text/TextLabel.h"
#include "presentation/design/theme/DesignProperties.h"
#include "presentation/platform/WindowAppearance.h"

namespace uwf::ui {
void styleDialogIcon(Surface* surface, IconView* glyph, const bool warning) {
  surface->setFill(design::Color::SurfaceSoft);
  surface->setBorder(Qt::LeftEdge | Qt::TopEdge | Qt::RightEdge | Qt::BottomEdge, 7);
  surface->setBorderColor(design::Color::Line);
  glyph->setColorRole(warning ? design::Color::Warning : design::Color::Text);
}
DialogHero createDialogHero(QWidget* parent, const QIcon& icon, const bool warning) {
  auto* widget = new QWidget(parent);
  widget->setObjectName(QStringLiteral("dialogHero"));
  auto* row = new QHBoxLayout(widget);
  row->setContentsMargins(0, 0, 0, 0);
  row->setSpacing(12);
  auto* surface = new Surface(design::Color::SurfaceSoft, widget);
  surface->setObjectName(QStringLiteral("dialogHeroIcon"));
  surface->setFixedSize(40, 40);
  auto* iconLayout = new QVBoxLayout(surface);
  iconLayout->setContentsMargins(0, 0, 0, 0);
  auto* glyph = new IconView(icon, 21, design::Color::Text, surface);
  glyph->setFixedSize(surface->size());
  styleDialogIcon(surface, glyph, warning);
  iconLayout->addWidget(glyph, 0, Qt::AlignCenter);
  auto* copy = new QWidget(widget);
  copy->setObjectName(QStringLiteral("dialogHeroCopy"));
  auto* lines = new QVBoxLayout(copy);
  lines->setContentsMargins(0, 0, 0, 0);
  lines->setSpacing(1);
  const auto makeText = [copy](const int pixels, const design::Color color, const QFont::Weight weight) {
    auto* label = new TextLabel({}, TextStyle::Caption, copy);
    auto font = label->font();
    font.setPixelSize(pixels);
    font.setWeight(weight);
    label->setFont(font);
    label->setColorRole(color);
    label->setWordWrap(true);
    label->setLineHeight(1.85);
    label->setAlignment(Qt::AlignLeading | Qt::AlignVCenter);
    label->setVerticalReference(TextVerticalReference::GlyphBounds);
    return label;
  };
  auto* heading = makeText(14, design::Color::Text, QFont::Medium);
  heading->setObjectName(QStringLiteral("dialogHeroHeading"));
  lines->addWidget(heading);
  auto* technical = makeText(11, design::Color::Muted, QFont::Normal);
  technical->setObjectName(QStringLiteral("dialogHeroTechnical"));
  technical->hide();
  lines->addWidget(technical);
  row->addWidget(new AlignedGraphic(surface, copy, TextAnchor::VisibleBlock, widget));
  row->addWidget(copy, 1, Qt::AlignVCenter);
  return {widget, surface, heading, technical, glyph};
}
void updateDialogHeroText(const DialogHero& hero, const QString& heading, const QString& technical) {
  hero.heading->setText(heading);
  hero.technical->setText(technical);
  hero.technical->setVisible(!technical.trimmed().isEmpty() && heading.trimmed().toCaseFolded() != technical.trimmed().toCaseFolded());
}
namespace {

bool isDragTarget(const QDialog* dialog, QWidget* widget) {
  for (auto* current = widget; current && current != dialog; current = current->parentWidget()) {
    if (isDialogScrollHost(current)) continue;
    if (qobject_cast<QAbstractButton*>(current) || qobject_cast<QAbstractSlider*>(current) || qobject_cast<QLineEdit*>(current) ||
        qobject_cast<QAbstractSpinBox*>(current) || qobject_cast<QComboBox*>(current) || qobject_cast<QSplitterHandle*>(current))
      return false;
    if (qobject_cast<QAbstractScrollArea*>(current)) return false;
    if (const auto* label = qobject_cast<QLabel*>(current); label && label->textInteractionFlags() != Qt::NoTextInteraction) return false;
    if (current->focusPolicy() != Qt::NoFocus) return false;
  }
  return true;
}

class DialogEventDispatcher final : public QObject {
 public:
  static DialogEventDispatcher& instance() {
    static QPointer<DialogEventDispatcher> s_instance;
    if (!s_instance) s_instance = new DialogEventDispatcher(qApp);
    return *s_instance;
  }

  void registerDialog(QDialog* dialog) {
    if (!dialog || m_dialogs.contains(dialog)) return;
    m_dialogs.insert(dialog, dialog);
    if (!m_filterInstalled && qApp) {
      qApp->installEventFilter(this);
      m_filterInstalled = true;
    }
    connect(dialog, &QObject::destroyed, this, [this, dialog] { unregisterDialog(dialog); });
    applyWindowAppearance(dialog, design::Color::Window);
  }

 protected:
  bool eventFilter(QObject* object, QEvent* event) override {
    const auto type = event->type();
    if (type != QEvent::ToolTip && type != QEvent::Show && type != QEvent::WinIdChange && type != QEvent::KeyPress && type != QEvent::MouseButtonPress)
      return false;
    auto* widget = qobject_cast<QWidget*>(object);
    if (!widget) return false;
    auto* dialog = qobject_cast<QDialog*>(widget->window());
    if (!dialog || !m_dialogs.contains(dialog)) return false;

    if (type == QEvent::ToolTip) {
      if (const auto* button = qobject_cast<QAbstractButton*>(widget)) {
        const auto* tool = qobject_cast<const QToolButton*>(button);
        const bool iconOnly = button->text().isEmpty() || (tool && tool->toolButtonStyle() == Qt::ToolButtonIconOnly);
        const bool explainsDisabled = !button->isEnabled() && button->toolTip() != button->text();
        if (!iconOnly && !explainsDisabled && !isToolTipRequired(button)) return true;
      }
      if (const auto* label = qobject_cast<QLabel*>(widget); label && label->toolTip() == label->text()) {
        const bool fits = label->wordWrap() ? label->heightForWidth(label->width()) <= label->height()
                                            : label->fontMetrics().horizontalAdvance(label->text()) <= label->contentsRect().width();
        if (fits) return true;
      }
      return false;
    }
    if (widget == dialog && (type == QEvent::Show || (type == QEvent::WinIdChange && dialog->isVisible()))) {
      applyWindowAppearance(dialog, design::Color::Window);
      return false;
    }
    if (type == QEvent::KeyPress) {
      const auto* key = static_cast<QKeyEvent*>(event);
      const auto* focus = dialog->focusWidget();
      const auto* combo = qobject_cast<const QComboBox*>(focus);
      if (widget == dialog && (key->key() == Qt::Key_Return || key->key() == Qt::Key_Enter) &&
          (qobject_cast<const QLineEdit*>(focus) || (combo && combo->isEditable()))) {
        // The editor has already handled Enter and emitted returnPressed if
        // its input is acceptable. Do not also activate a dialog default.
        event->accept();
        return true;
      }
      if (key->key() == Qt::Key_Tab || key->key() == Qt::Key_Backtab) {
        // Qt rebuilds button-box focus proxies after style and visibility changes.
        // Traverse the buttons directly so entering a group cannot revisit its default button.
        for (auto boxes = dialog->findChildren<QDialogButtonBox*>(); auto* box : std::as_const(boxes)) box->setFocusProxy(nullptr);
      }
      return false;
    }
    if (type == QEvent::MouseButtonPress) {
      const auto* mouse = static_cast<QMouseEvent*>(event);
      if (mouse->button() == Qt::LeftButton) {
        if (!isDragTarget(dialog, widget)) return false;
        auto* hit = dialog->childAt(dialog->mapFromGlobal(mouse->globalPosition().toPoint()));
        if (hit && !isDragTarget(dialog, hit)) return false;
        startWindowDrag(dialog);
        return true;
      }
    }
    return false;
  }

 private:
  explicit DialogEventDispatcher(QObject* parent) : QObject(parent) {
    ThemeManager::instance().initialize();
    connect(&ThemeManager::instance(), &ThemeManager::themeChanged, this, [this] {
      for (const auto& dialog : std::as_const(m_dialogs))
        if (dialog) applyWindowAppearance(dialog, design::Color::Window);
    });
  }

  ~DialogEventDispatcher() override {
    if (m_filterInstalled && qApp) qApp->removeEventFilter(this);
  }

  void unregisterDialog(QDialog* dialog) {
    m_dialogs.remove(dialog);
    if (m_dialogs.isEmpty() && m_filterInstalled && qApp) {
      qApp->removeEventFilter(this);
      m_filterInstalled = false;
    }
  }

  QHash<QDialog*, QPointer<QDialog>> m_dialogs;
  bool m_filterInstalled = false;
};

}  // namespace

void configureDialogWindow(QDialog* dialog) { DialogEventDispatcher::instance().registerDialog(dialog); }

void setDialogAction(QPushButton* button, const DialogAction action) {
  if (!button) return;
  const auto role = action == DialogAction::Primary                ? ButtonRole::Primary
                    : action == DialogAction::Destructive          ? ButtonRole::Destructive
                    : action == DialogAction::DestructiveSecondary ? ButtonRole::DestructiveSecondary
                    : action == DialogAction::Close                ? ButtonRole::Close
                                                                   : ButtonRole::Secondary;
  setButtonRole(button, role);
}

}  // namespace uwf::ui
