// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#include "presentation/views/configuration/review/ApplyPlanList.h"

#include <QFontMetricsF>
#include <QHBoxLayout>
#include <QTextLayout>
#include <QVBoxLayout>
#include <algorithm>
#include <cmath>

#include "presentation/controls/feedback/ContentHintBox.h"
#include "presentation/controls/feedback/StatusBadge.h"
#include "presentation/controls/layout/AlignedGraphic.h"
#include "presentation/controls/layout/GroupedCardRow.h"
#include "presentation/controls/tables/RecyclingListView.h"
#include "presentation/controls/text/IconView.h"
#include "presentation/controls/text/TextLabel.h"
#include "presentation/design/theme/DesignSystem.h"
#include "presentation/viewmodels/configuration/ApplyPlanViewModel.h"

namespace uwf::ui {
namespace {
using Model = presentation::ApplyPlanViewModel;
QFont rowFont(const int pixels, const QFont::Weight weight = QFont::Normal, const bool path = false) {
  auto font = DesignSystem::defaultFont();
  font.setPixelSize(pixels);
  font.setWeight(weight);
  if (path) font.setFamilies(DesignSystem::monospaceFamilies());
  return font;
}
int textHeight(QString text, const QFont& font, const int width) {
  text.replace(QStringLiteral("\r\n"), QStringLiteral("\n"));
  text.replace(u'\r', u'\n');
  text.replace(u'\n', QChar(QChar::LineSeparator));
  if (!text.contains(QChar(QChar::LineSeparator)) && !text.contains(u'\t') && QFontMetricsF(font).horizontalAdvance(text) <= std::max(1, width))
    return static_cast<int>(std::ceil(font.pixelSize() * 1.6));
  QTextLayout layout(text, font);
  QTextOption option;
  option.setWrapMode(QTextOption::WrapAtWordBoundaryOrAnywhere);
  layout.setTextOption(option);
  layout.beginLayout();
  int lines = 0;
  while (true) {
    auto line = layout.createLine();
    if (!line.isValid()) break;
    line.setLineWidth(std::max(1, width));
    ++lines;
  }
  layout.endLayout();
  return static_cast<int>(std::ceil(lines * font.pixelSize() * 1.6));
}
class ChangeRow final : public GroupedCardRow {
 public:
  ChangeRow(const bool heading, QWidget* parent) : GroupedCardRow(heading, parent) {
    auto* layout = new QHBoxLayout(this);
    layout->setSpacing(heading ? 8 : 16);
    if (heading) {
      m_icon = new IconView({}, 16, design::Color::Muted, this);
      m_icon->setObjectName(QStringLiteral("applyPlanGroupIcon"));
      m_title = new TextLabel({}, TextStyle::Caption, this);
      m_title->setObjectName(QStringLiteral("applyPlanGroupTitle"));
      m_title->setFont(rowFont(12, QFont::DemiBold));
      layout->addWidget(m_icon);
      layout->addWidget(m_title, 1);
    } else {
      auto* name = new QVBoxLayout;
      name->setContentsMargins(0, 0, 0, 0);
      name->setSpacing(2);
      m_value = new ContentHintBox(this);
      m_value->setLineHeight(20.8);
      m_value->setTextInteractionFlags(Qt::TextSelectableByMouse);
      m_value->setFocusPolicy(Qt::ClickFocus);
      name->addWidget(m_value);
      m_description = new TextLabel({}, TextStyle::Eyebrow, this);
      m_description->setColorRole(design::Color::Faint);
      m_description->setWordWrap(true);
      name->addWidget(m_description);
      layout->addLayout(name, 1);
      m_before = new TextLabel({}, TextStyle::Caption, this);
      m_before->setObjectName(QStringLiteral("applyPlanBefore"));
      m_before->setColorRole(design::Color::Faint);
      m_before->setWordWrap(true);
      m_before->setFixedWidth(130);
      auto* arrow = new IconView(QIcon(QStringLiteral(":/icons/arrow.svg")), 20, design::Color::Faint, this);
      arrow->setObjectName(QStringLiteral("applyPlanChangeArrow"));
      m_arrowCell = new QWidget(this);
      m_arrowCell->setFixedWidth(24);
      auto* arrowLayout = new QHBoxLayout(m_arrowCell);
      arrowLayout->setContentsMargins(0, 0, 0, 0);
      arrowLayout->setAlignment(Qt::AlignLeading | Qt::AlignVCenter);
      m_after = new TextLabel({}, TextStyle::Label, this);
      m_after->setObjectName(QStringLiteral("applyPlanAfter"));
      m_after->setFont(rowFont(13, QFont::Medium));
      m_after->setWordWrap(true);
      m_after->setFixedWidth(155);
      arrowLayout->addWidget(new AlignedGraphic(arrow, m_after, TextAnchor::VisibleBlock, m_arrowCell));
      m_badge = new StatusBadge(this);
      layout->addWidget(m_before);
      layout->addWidget(m_arrowCell);
      layout->addWidget(m_after);
      layout->addWidget(m_badge);
    }
  }
  void bind(const QModelIndex& index) {
    if (isHeading()) {
      m_title->setText(index.data().toString());
      layout()->setContentsMargins(17, 11, 17, 10);
      m_icon->setIcon(QIcon(index.data(Qt::DecorationRole).toString()));
    } else {
      const bool path = index.data(Model::PathRole).toBool();
      const bool last = index.data(Model::LastRole).toBool();
      setLastInGroup(last);
      m_value->setFont(rowFont(13, QFont::Normal, path));
      const auto title = index.data().toString();
      if (m_value->toPlainText() != title) m_value->setPlainText(title);
      m_description->setText(index.data(Model::DescriptionRole).toString());
      m_description->setVisible(!m_description->text().isEmpty());
      m_before->setText(index.data(Model::BeforeRole).toString());
      m_after->setText(index.data(Model::AfterRole).toString());
      m_badge->setText(m_after->text());
      m_before->setVisible(!path);
      m_arrowCell->setVisible(!path);
      m_after->setVisible(!path);
      m_badge->setVisible(path);
      layout()->setContentsMargins(19, 11, 19, 11 + (last ? 17 : 0));
    }
    update();
  }

 private:
  TextLabel* m_title = nullptr;
  ContentHintBox* m_value = nullptr;
  TextLabel* m_description = nullptr;
  TextLabel* m_before = nullptr;
  TextLabel* m_after = nullptr;
  IconView* m_icon = nullptr;
  QWidget* m_arrowCell = nullptr;
  StatusBadge* m_badge = nullptr;
};
}  // namespace
RecyclingListView* createApplyPlanList(Model& model, QWidget* commands, QWidget* parent) {
  auto factory = [commands](const int kind, QWidget* viewport) -> QWidget* {
    if (kind == Model::Commands) {
      commands->setParent(viewport);
      return commands;
    }
    return new ChangeRow(kind == Model::Heading, viewport);
  };
  auto bind = [](QWidget* widget, const QModelIndex& index) {
    if (index.data(Model::KindRole).toInt() != Model::Commands) static_cast<ChangeRow*>(widget)->bind(index);
  };
  auto measure = [commands](const QModelIndex& index, const int width) {
    const int kind = index.data(Model::KindRole).toInt();
    if (kind == Model::Heading) return QSize(width, 41);
    if (kind == Model::Commands) {
      auto* layout = commands->layout();
      return QSize(width, layout->hasHeightForWidth() ? layout->totalHeightForWidth(width) : layout->sizeHint().height());
    }
    const bool path = index.data(Model::PathRole).toBool();
    const int trailing = path ? StatusBadge::measureSize(index.data(Model::AfterRole).toString(), rowFont(11)).width() + 16 : 130 + 24 + 155 + 48;
    const int nameWidth = std::max(1, width - 38 - trailing);
    int height = textHeight(index.data().toString(), rowFont(13, QFont::Normal, path), nameWidth);
    const auto description = index.data(Model::DescriptionRole).toString();
    if (!description.isEmpty()) height += 2 + textHeight(description, rowFont(11), nameWidth);
    if (!path)
      height = std::max({height, textHeight(index.data(Model::BeforeRole).toString(), rowFont(12), 130),
                         textHeight(index.data(Model::AfterRole).toString(), rowFont(13, QFont::Medium), 155)});
    return QSize(width, std::max(61, height + 22) + (index.data(Model::LastRole).toBool() ? 17 : 0));
  };
  auto* view = new RecyclingListView(Model::KindRole, std::move(factory), std::move(bind), std::move(measure), parent);
  commands->setParent(view->viewport());
  commands->hide();
  view->setObjectName(QStringLiteral("applyChangesList"));
  view->setModel(&model);
  return view;
}
}  // namespace uwf::ui
