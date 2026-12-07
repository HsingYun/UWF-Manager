// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSaveFile>
#include <QSet>
#include <QTextStream>
#include <cmath>
#include <limits>

namespace {
bool writeIfChanged(const QString& path, const QByteArray& bytes) {
  {
    QFile current(path);
    if (current.open(QIODevice::ReadOnly) && current.readAll() == bytes) return true;
  }
  if (!QDir().mkpath(QFileInfo(path).absolutePath())) return false;
  QSaveFile output(path);
  return output.open(QIODevice::WriteOnly) && output.write(bytes) == bytes.size() && output.commit();
}
bool isAsciiAlpha(const QChar ch) {
  const char16_t u = ch.unicode();
  return (u >= u'A' && u <= u'Z') || (u >= u'a' && u <= u'z');
}
bool isAsciiDigit(const QChar ch) {
  const char16_t u = ch.unicode();
  return u >= u'0' && u <= u'9';
}
bool isAsciiHexDigit(const QChar ch) {
  const char16_t u = ch.unicode();
  return isAsciiDigit(ch) || (u >= u'a' && u <= u'f') || (u >= u'A' && u <= u'F');
}
bool isValidCppIdentifier(const QString& text) {
  if (text.isEmpty()) return false;
  if (!isAsciiAlpha(text[0]) && text[0] != QLatin1Char('_')) return false;
  for (qsizetype i = 1; i < text.size(); ++i) {
    if (!isAsciiAlpha(text[i]) && !isAsciiDigit(text[i]) && text[i] != QLatin1Char('_')) return false;
  }
  return true;
}
bool isValidHexColor(const QString& text) {
  if (text.size() != 7 || text[0] != QLatin1Char('#')) return false;
  for (qsizetype i = 1; i < 7; ++i) {
    if (!isAsciiHexDigit(text[i])) return false;
  }
  return true;
}
bool isValidColorRoleName(const QString& name) {
  if (name.isEmpty()) return false;
  for (const auto ch : name) {
    if (ch == QLatin1Char('-')) continue;
    if (!isAsciiAlpha(ch) && !isAsciiDigit(ch) && ch != QLatin1Char('_')) return false;
  }
  return true;
}
QString identifier(const QString& name) {
  QString result;
  bool capitalize = true;
  for (const auto ch : name) {
    if (ch == QLatin1Char('-')) {
      capitalize = true;
      continue;
    }
    result += capitalize ? ch.toUpper() : ch;
    capitalize = false;
  }
  return result;
}
}  // namespace
int main(int argc, char** argv) {
  QCoreApplication application(argc, argv);
  const auto args = application.arguments();
  if (args.size() != 3) {
    QTextStream(stderr) << "Usage: UwfDesignCompiler design.json header.h\n";
    return 2;
  }
  QFile input(args[1]);
  if (!input.open(QIODevice::ReadOnly)) {
    QTextStream(stderr) << "Cannot read design source\n";
    return 1;
  }
  QJsonParseError error;
  const auto document = QJsonDocument::fromJson(input.readAll(), &error);
  if (error.error != QJsonParseError::NoError || !document.isObject()) {
    QTextStream(stderr) << "Invalid design JSON\n";
    return 1;
  }
  const auto root = document.object();
  if (!root["schema"].isDouble() || root["schema"].toDouble() != 1.0) {
    QTextStream(stderr) << "Unsupported design JSON schema version\n";
    return 1;
  }
  if (!root["colors"].isObject() || !root["metrics"].isObject()) {
    QTextStream(stderr) << "Design JSON must contain colors and metrics objects\n";
    return 1;
  }
  const auto palettes = root["colors"].toObject();
  if (!palettes["light"].isObject() || !palettes["dark"].isObject()) {
    QTextStream(stderr) << "Theme palettes must be objects\n";
    return 1;
  }
  const auto light = palettes["light"].toObject(), dark = palettes["dark"].toObject();
  const auto names = light.keys();
  if (names.isEmpty() || names != dark.keys()) {
    QTextStream(stderr) << "Theme color roles must match\n";
    return 1;
  }
  QSet<QString> seenIdentifiers;
  QString header = QStringLiteral(
      "// Generated from resources/styles/design.json.\n#pragma once\n#include <array>\n#include <cstdint>\nnamespace uwf::ui::design {\nenum class Color {\n");
  for (const auto& name : names) {
    const auto id = identifier(name);
    if (!isValidColorRoleName(name) || !isValidCppIdentifier(id) || id == QLatin1String("Count") || seenIdentifiers.contains(id)) {
      QTextStream(stderr) << "Invalid or duplicate color role identifier: " << name << '\n';
      return 1;
    }
    seenIdentifiers.insert(id);
    header += id + QStringLiteral(",\n");
  }
  header += QStringLiteral("Count };\n");
  for (const auto& theme : {QStringLiteral("light"), QStringLiteral("dark")}) {
    header += QStringLiteral("inline constexpr std::array<std::uint32_t, %1> %2Colors{\n").arg(names.size()).arg(theme);
    const auto values = palettes[theme].toObject();
    for (const auto& name : names) {
      if (!values[name].isString()) {
        QTextStream(stderr) << "Theme color value must be a string: " << name << '\n';
        return 1;
      }
      const auto text = values[name].toString();
      if (!isValidHexColor(text)) {
        QTextStream(stderr) << "Invalid theme color: " << name << '\n';
        return 1;
      }
      bool valid = false;
      const auto rgb = text.mid(1).toUInt(&valid, 16);
      if (!valid) {
        QTextStream(stderr) << "Invalid theme color: " << name << '\n';
        return 1;
      }
      header += QStringLiteral("0xFF%1u,\n").arg(rgb, 6, 16, QLatin1Char('0'));
    }
    header += QStringLiteral("};\n");
  }
  const auto metrics = root["metrics"].toObject();
  for (auto it = metrics.begin(); it != metrics.end(); ++it) {
    if (!isValidCppIdentifier(it.key())) {
      QTextStream(stderr) << "Invalid metric identifier: " << it.key() << '\n';
      return 1;
    }
    const double raw = it.value().toDouble();
    if (!it.value().isDouble() || !std::isfinite(raw) || raw < static_cast<double>(std::numeric_limits<int>::min()) ||
        raw > static_cast<double>(std::numeric_limits<int>::max()) || std::trunc(raw) != raw) {
      QTextStream(stderr) << "Design metrics must be integers: " << it.key() << '\n';
      return 1;
    }
    header += QStringLiteral("inline constexpr int %1 = %2;\n").arg(it.key()).arg(static_cast<int>(raw));
  }
  header += QStringLiteral("}\n");
  if (!writeIfChanged(args[2], header.toUtf8())) {
    QTextStream(stderr) << "Cannot write generated design header\n";
    return 1;
  }
  return 0;
}
