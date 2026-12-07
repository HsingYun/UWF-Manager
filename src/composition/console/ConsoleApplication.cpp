// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#include "composition/console/ConsoleApplication.h"

#include <exception>
#include <optional>
#include <utility>

#include "application/configuration/commands/UwfmgrCommandParser.h"
#include "application/console/ConsoleCommandExecutor.h"
#include "composition/uwf/SystemUwf.h"
#include "infrastructure/windows/console/ConsoleSession.h"
#include "infrastructure/windows/console/WindowsConsoleEnvironment.h"
#include "infrastructure/windows/text/UnicodeConversion.h"
#include "presentation/console/ConsoleDiagnostics.h"
#include "presentation/console/ConsoleRenderer.h"

namespace uwf::composition {
namespace {
class CommandOutput final {
 public:
  explicit CommandOutput(ConsoleGraphicalOutput display) : m_showGraphical(display) {
    if (!m_showGraphical) m_console.emplace();
  }

  int help(std::string text) const { return present(QStringLiteral("UWF Manager - Help"), {std::move(text), {}}); }
  int publish(const app::ConsoleCommandResult& result) const {
    console::logConsoleResult(result);
    return present(QStringLiteral("UWF Manager - Command result"), console::renderConsoleResult(result));
  }
  int failure(const compat::Failure& failure, const std::string& publicReason = {}) const {
    app::ConsoleCommandResult result;
    result.failure = app::ConsoleFailureSummary{failure, {}, publicReason};
    result.effect = failure.effect;
    result.exitCode = app::consoleFailureExitCode(failure.kind);
    return publish(result);
  }

 private:
  int present(const QString& title, console::ConsoleText text) const {
    if (!m_showGraphical)
      return console::writeConsoleStreams(
          text, [&](const std::string_view output) { m_console->writeOutput(output); }, [&](const std::string_view error) { m_console->writeError(error); });
    if (!text.error.empty()) {
      if (!text.output.empty()) text.output += '\n';
      text.output += text.error;
    }
    m_showGraphical(title, QString::fromStdString(text.output));
    return text.exitCode;
  }

  ConsoleGraphicalOutput m_showGraphical;
  std::optional<windows::ConsoleSession> m_console;
};
}  // namespace

int runConsoleApplication(const QStringList& arguments, ConsoleGraphicalOutput showGraphical) {
  const CommandOutput output(showGraphical);
  compat::Effect executedEffect = compat::Effect::None;
  try {
    std::vector<std::string> operands;
    for (qsizetype index = 1; index < arguments.size(); ++index) operands.push_back(windows::wideToUtf8(arguments[index].toStdWString()));
    const auto command = app::parseUwfmgrArguments(operands);
    if (command.parseError != app::ParseError::None)
      return output.failure({compat::ErrorKind::InvalidArgument, compat::Effect::None, app::uwfmgrParseErrorText(command), {}},
                            app::uwfmgrParseErrorText(command));
    if (command.kind == app::UwfmgrKind::Help) {
      return output.help(app::uwfmgrHelpText(command.args.empty() ? std::string_view{} : command.args.front()));
    }
    // Help and parse failures do not initialize a provider, request elevation
    // or acquire the main UI's single-instance channel.
    const windows::ConsoleCancellation cancellation;
    const compat::Context context{cancellation.token()};
    const auto system = createSystemUwf(context, app::consoleCommandRequiresInitialRefresh(command.kind));
    const windows::WindowsConsoleEnvironment environment;
    const auto result = app::executeConsoleCommand(command, *system, environment, context);
    executedEffect = result.effect;
    return output.publish(result);
  } catch (const compat::Error& error) {
    return output.failure(error.failure());
  } catch (const std::exception& error) {
    return output.failure({compat::ErrorKind::Failed, executedEffect, error.what(), {}});
  }
}
int reportConsoleStartupFailure(const QString& message, ConsoleGraphicalOutput showGraphical) noexcept {
  try {
    const CommandOutput output(showGraphical);
    return output.failure({compat::ErrorKind::Failed, compat::Effect::None, message.toUtf8().toStdString(), {}});
  } catch (...) {
    return 1;
  }
}
}  // namespace uwf::composition
