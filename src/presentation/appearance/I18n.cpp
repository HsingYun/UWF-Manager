// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#include "presentation/appearance/I18n.h"

#include <QApplicationStatic>
#include <QCoreApplication>
#include <QGuiApplication>
#include <QLocale>
#include <QTranslator>
#include <algorithm>

#include "foundation/logging/Log.h"
#include "presentation/appearance/AppearanceTransition.h"

namespace uwf::ui {

namespace detail {
struct I18nHolder {
  I18n instance;
};
}  // namespace detail

namespace {
using Lang = I18n::Lang;
}  // namespace

Q_APPLICATION_STATIC(detail::I18nHolder, i18nHolder)

I18n::Lang I18n::applyLang(const Lang requested) {
  auto& t = m_translator;
  auto& qt = m_qtBaseTranslator;
  QCoreApplication::removeTranslator(&t);
  QCoreApplication::removeTranslator(&qt);
  const auto language = std::ranges::find(app::languages(), requested, &I18n::Language::id);
  Lang actual = Lang::En;
  if (language != app::languages().end() && requested != Lang::En) {
    const QString code(language->code);
    if (t.load(QStringLiteral(":/i18n/%1.qm").arg(code))) {
      if (qt.load(QStringLiteral(":/i18n/qtbase_%1.qm").arg(code))) QCoreApplication::installTranslator(&qt);
      QCoreApplication::installTranslator(&t);
      actual = requested;
    } else {
      UWF_LOG_W("i18n") << "language catalog unavailable: language=" << code.toStdString();
    }
  }
  if (actual == Lang::En && t.load(QStringLiteral(":/i18n/en.qm"))) QCoreApplication::installTranslator(&t);
  QGuiApplication::setLayoutDirection(actual == Lang::Ar ? Qt::RightToLeft : Qt::LeftToRight);
  return actual;
}

I18n& I18n::instance() { return i18nHolder->instance; }

LanguageEvents& I18n::events() {
  auto& i18n = instance();
  i18n.ensureApplied();
  return i18n.m_events;
}

void I18n::bind(QObject* owner, std::function<void()> render) {
  QObject::connect(&events(), &LanguageEvents::changed, owner, render);
  render();
}

QString I18n::applicationTitle() { return tr("Unified Write Filter (UWF) Manager"); }

I18n::Lang I18n::lang() const { return m_lang.value_or(detectSystemLang()); }

std::span<const I18n::Language> I18n::languages() { return app::languages(); }

std::optional<I18n::Lang> I18n::parseLanguageCode(const QStringView code) { return app::parseLanguageCode(code); }

I18n::Lang I18n::matchLanguage(const QStringList& preferredLanguages) { return app::matchLanguage(preferredLanguages); }

I18n::Lang I18n::detectSystemLang() {
  const auto locale = QLocale::system();
  const auto preferred = locale.uiLanguages();
  return matchLanguage(preferred.isEmpty() ? QStringList{locale.name()} : preferred);
}

void I18n::ensureApplied() {
  if (m_lang) return;
  m_lang = applyLang(detectSystemLang());
}

void I18n::setLang(const Lang l) {
  const bool changed = m_lang != l;
  if (changed) m_lang = applyLang(l);
  m_override = lang();
  if (changed) emit m_events.changed();
}

void I18n::requestLang(const Lang l) {
  ensureApplied();
  AppearanceTransition::request(&events(), [this, l] { setLang(l); }, [this, l] { return m_lang != l; });
}

void I18n::applyStartupLanguage(const std::optional<Lang> overrideLanguage) {
  const Lang target = overrideLanguage ? *overrideLanguage : detectSystemLang();
  const bool changed = m_lang != target;
  if (changed) m_lang = applyLang(target);
  m_override = overrideLanguage ? std::optional{lang()} : std::nullopt;
  if (changed) emit m_events.changed();
}

}  // namespace uwf::ui
#include "moc_I18n.cpp"
