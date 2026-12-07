// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
// MinGW's shellapi.h requires Win32 declarations first.
// clang-format off
#include <windows.h>
#include <shellapi.h>
// clang-format on

#include "infrastructure/windows/service/WindowsEnhancedModeServiceControl.h"

#include <QDir>
#include <QScopeGuard>
#include <chrono>
#include <cstddef>
#include <cwchar>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include "foundation/text/ObjectNameComparison.h"
#include "infrastructure/windows/errors/WindowsSystemError.h"
#include "infrastructure/windows/ipc/EnhancedModeProtocol.h"
#include "infrastructure/windows/registry/RegistryCommitPlan.h"
#include "infrastructure/windows/registry/RegistryKey.h"
#include "infrastructure/windows/resources/UniqueHandle.h"
#include "infrastructure/windows/security/ExecutableIdentity.h"
#include "infrastructure/windows/security/ExecutablePathSecurity.h"

namespace uwf::windows {

EnhancedServiceCommand inspectEnhancedServiceCommand(const wchar_t* commandLine, const std::wstring_view expectedExecutable) {
  if (!commandLine || !*commandLine) return {};
  int argumentCount = 0;
  LPWSTR* arguments = CommandLineToArgvW(commandLine, &argumentCount);
  if (!arguments) return {};
  const LocalMemory<void> release(static_cast<void*>(arguments));
  EnhancedServiceCommand command{QString::fromWCharArray(arguments[0])};
  if (argumentCount == 2 && std::wstring_view(arguments[1]) == L"--service") {
    const auto current = QDir::cleanPath(QString::fromWCharArray(expectedExecutable.data(), static_cast<qsizetype>(expectedExecutable.size())));
    command.matches = compareObjectNames(QDir::cleanPath(command.executablePath).toStdU16String(), current.toStdU16String()) == 0;
  }
  return command;
}

namespace {

constexpr auto kServiceStateTimeout = std::chrono::seconds{30};
constexpr auto kServiceStatePollInterval = std::chrono::milliseconds{100};
constexpr DWORD kEnhancedPreshutdownTimeoutMs = static_cast<DWORD>(std::chrono::milliseconds(kEnhancedPreshutdownTimeout).count());

using ServiceHandle = UniqueServiceHandle;

class ServiceDeletionBarrier final : public app::EnhancedModeServiceControl::DeletionBarrier {
 public:
  explicit ServiceDeletionBarrier(ServiceHandle service) : m_service(std::move(service)) {}

 private:
  ServiceHandle m_service;
};

std::wstring serviceCommandLine() {
  const std::wstring verifiedPath = validateServiceExecutablePathSecurity(currentExecutablePath());
  return L"\"" + verifiedPath + L"\" --service";
}

ServiceHandle openServiceManager(const DWORD access) {
  ServiceHandle manager(OpenSCManagerW(nullptr, nullptr, access));
  if (!manager) throwLastWindowsError("open service control manager");
  return manager;
}

ServiceHandle findEnhancedService(const SC_HANDLE manager, const DWORD access) {
  ServiceHandle service(OpenServiceW(manager, kEnhancedServiceName, access));
  if (!service) {
    const DWORD error = GetLastError();
    if (error != ERROR_SERVICE_DOES_NOT_EXIST) throw WindowsSystemError(error, "open enhanced mode service");
  }
  return service;
}

std::vector<std::byte> queryServiceConfig(const SC_HANDLE service) {
  DWORD bytesNeeded = 0;
  if (!QueryServiceConfigW(service, nullptr, 0, &bytesNeeded)) {
    const DWORD error = GetLastError();
    if (error != ERROR_INSUFFICIENT_BUFFER) throw WindowsSystemError(error, "measure enhanced mode service configuration");
  }
  if (bytesNeeded < sizeof(QUERY_SERVICE_CONFIGW)) {
    throw std::runtime_error("enhanced mode service configuration buffer size is invalid");
  }
  std::vector<std::byte> storage(bytesNeeded);
  auto* config = reinterpret_cast<QUERY_SERVICE_CONFIGW*>(storage.data());
  if (!QueryServiceConfigW(service, config, bytesNeeded, &bytesNeeded)) throwLastWindowsError("read enhanced mode service configuration");
  return storage;
}

std::vector<std::byte> queryServiceConfig2(const SC_HANDLE service, const DWORD informationLevel, const std::size_t minimumBytes) {
  DWORD bytesNeeded = 0;
  if (!QueryServiceConfig2W(service, informationLevel, nullptr, 0, &bytesNeeded)) {
    const DWORD error = GetLastError();
    if (error != ERROR_INSUFFICIENT_BUFFER) throw WindowsSystemError(error, "measure enhanced mode extended service configuration");
  }
  if (bytesNeeded < minimumBytes) {
    throw std::runtime_error("enhanced mode extended service configuration buffer size is invalid");
  }
  std::vector<std::byte> storage(bytesNeeded);
  if (!QueryServiceConfig2W(service, informationLevel, reinterpret_cast<LPBYTE>(storage.data()), bytesNeeded, &bytesNeeded)) {
    throwLastWindowsError("read enhanced mode extended service configuration");
  }
  return storage;
}

bool configuredForLocalSystem(const wchar_t* accountName) {
  if (!accountName || accountName[0] == L'\0') return false;

  // SCM recognizes LocalSystem aliases that LookupAccountNameW does not resolve
  // as ordinary accounts. Compare their locale-independent spellings directly.
  const auto configured = QString::fromWCharArray(accountName).toStdU16String();
  if (compareObjectNames(configured, u"LocalSystem") == 0 || compareObjectNames(configured, u".\\LocalSystem") == 0 ||
      compareObjectNames(configured, u"NT AUTHORITY\\SYSTEM") == 0 || compareObjectNames(configured, u"NT AUTHORITY\\LocalSystem") == 0 ||
      compareObjectNames(configured, u"SYSTEM") == 0) {
    return true;
  }

  std::wstring computerName(static_cast<std::size_t>(MAX_COMPUTERNAME_LENGTH) + 1, L'\0');
  DWORD length = static_cast<DWORD>(computerName.size());
  if (!GetComputerNameW(computerName.data(), &length)) return false;
  computerName.resize(length);
  const QString qualifiedName = QString::fromStdWString(computerName) + QStringLiteral("\\LocalSystem");
  return compareObjectNames(configured, qualifiedName.toStdU16String()) == 0;
}

bool privilegeListContains(const wchar_t* values, const std::wstring_view expected) {
  if (!values) return false;
  const auto expectedU16 = QString::fromWCharArray(expected.data(), static_cast<qsizetype>(expected.size())).toStdU16String();
  for (const wchar_t* item = values; item[0] != L'\0'; item += std::wcslen(item) + 1) {
    if (compareObjectNames(QString::fromWCharArray(item).toStdU16String(), expectedU16) == 0) return true;
  }
  return false;
}

bool configuredWithRequiredPrivileges(const SC_HANDLE service) {
  const auto storage = queryServiceConfig2(service, SERVICE_CONFIG_REQUIRED_PRIVILEGES_INFO, sizeof(SERVICE_REQUIRED_PRIVILEGES_INFOW));
  const auto* config = reinterpret_cast<const SERVICE_REQUIRED_PRIVILEGES_INFOW*>(storage.data());
  return privilegeListContains(config->pmszRequiredPrivileges, SE_TCB_NAME) &&
         privilegeListContains(config->pmszRequiredPrivileges, SE_ASSIGNPRIMARYTOKEN_NAME) &&
         privilegeListContains(config->pmszRequiredPrivileges, SE_INCREASE_QUOTA_NAME);
}

bool configuredWithPreshutdownTimeout(const SC_HANDLE service) {
  const auto storage = queryServiceConfig2(service, SERVICE_CONFIG_PRESHUTDOWN_INFO, sizeof(SERVICE_PRESHUTDOWN_INFO));
  const auto* config = reinterpret_cast<const SERVICE_PRESHUTDOWN_INFO*>(storage.data());
  return config->dwPreshutdownTimeout == kEnhancedPreshutdownTimeoutMs;
}

SERVICE_STATUS_PROCESS queryStatus(const SC_HANDLE service) {
  SERVICE_STATUS_PROCESS status{};
  DWORD bytesNeeded = 0;
  if (!QueryServiceStatusEx(service, SC_STATUS_PROCESS_INFO, reinterpret_cast<LPBYTE>(&status), sizeof(status), &bytesNeeded)) {
    throwLastWindowsError("read enhanced mode service status");
  }
  return status;
}

void waitForState(const SC_HANDLE service, const DWORD desiredState, const std::chrono::seconds timeout) {
  const auto deadline = std::chrono::steady_clock::now() + timeout;
  for (;;) {
    const auto status = queryStatus(service);
    if (status.dwCurrentState == desiredState) return;
    if (status.dwCurrentState == SERVICE_STOPPED && desiredState != SERVICE_STOPPED) {
      throw std::runtime_error("enhanced mode service stopped before reaching the requested state");
    }
    if (std::chrono::steady_clock::now() >= deadline) throw std::runtime_error("timed out waiting for enhanced mode service state");
    std::this_thread::sleep_for(kServiceStatePollInterval);
  }
}

SERVICE_STATUS_PROCESS waitForStartToSettle(const SC_HANDLE service, const std::chrono::seconds timeout) {
  const auto deadline = std::chrono::steady_clock::now() + timeout;
  for (;;) {
    const auto status = queryStatus(service);
    if (status.dwCurrentState != SERVICE_START_PENDING) return status;
    if (std::chrono::steady_clock::now() >= deadline) {
      throw std::runtime_error("timed out waiting for enhanced mode service startup to settle");
    }
    std::this_thread::sleep_for(kServiceStatePollInterval);
  }
}

void stopService(const SC_HANDLE service) {
  auto status = queryStatus(service);
  if (status.dwCurrentState == SERVICE_STOPPED) return;
  if (status.dwCurrentState == SERVICE_STOP_PENDING) {
    waitForState(service, SERVICE_STOPPED, kServiceStateTimeout);
    return;
  }
  if (status.dwCurrentState == SERVICE_START_PENDING) {
    status = waitForStartToSettle(service, kServiceStateTimeout);
    if (status.dwCurrentState == SERVICE_STOPPED) return;
    if (status.dwCurrentState == SERVICE_STOP_PENDING) {
      waitForState(service, SERVICE_STOPPED, kServiceStateTimeout);
      return;
    }
  }
  SERVICE_STATUS ignored{};
  if (!ControlService(service, SERVICE_CONTROL_STOP, &ignored) && GetLastError() != ERROR_SERVICE_NOT_ACTIVE) {
    throwLastWindowsError("stop enhanced mode service");
  }
  waitForState(service, SERVICE_STOPPED, kServiceStateTimeout);
}

app::EnhancedModeServiceObservation inspectInstalledService(const SC_HANDLE service, const std::wstring& executable) {
  app::EnhancedModeServiceObservation observation;
  observation.exists = true;
  const auto storage = queryServiceConfig(service);
  const auto* config = reinterpret_cast<const QUERY_SERVICE_CONFIGW*>(storage.data());
  observation.config.ownProcess = config->dwServiceType == SERVICE_WIN32_OWN_PROCESS;
  observation.config.automaticStart = config->dwStartType == SERVICE_AUTO_START;
  observation.config.startupDisabled = config->dwStartType == SERVICE_DISABLED;
  observation.config.localSystemAccount = configuredForLocalSystem(config->lpServiceStartName);
  const auto command = inspectEnhancedServiceCommand(config->lpBinaryPathName, executable);
  observation.serviceName = QString::fromWCharArray(kEnhancedServiceName);
  observation.executablePath = command.executablePath;
  observation.config.executableMatches = command.matches;
  observation.config.preshutdownTimeoutConfigured = configuredWithPreshutdownTimeout(service);
  observation.config.requiredPrivilegesConfigured = configuredWithRequiredPrivileges(service);
  return observation;
}

void validateInstalledServiceContract(const SC_HANDLE service, const std::wstring& executable) {
  const auto observation = inspectInstalledService(service, executable);
  if (!observation.config.executableMatches) throw std::runtime_error("the installed enhanced mode service does not refer to this executable");
  if (!observation.config.ownProcess) throw std::runtime_error("the installed enhanced mode service is not configured as an independent process");
  if (!observation.config.localSystemAccount) throw std::runtime_error("the installed enhanced mode service is not configured to run as LocalSystem");
  if (!observation.config.preshutdownTimeoutConfigured)
    throw std::runtime_error("the installed enhanced mode service preshutdown timeout is not configured correctly");
  if (!observation.config.requiredPrivilegesConfigured)
    throw std::runtime_error("the installed enhanced mode service does not declare the required privileges");
  (void)validateServiceExecutablePathSecurity(observation.executablePath.toStdWString());
  (void)validateServiceExecutablePathSecurity(executable);
}

}  // namespace

app::EnhancedModeStatus WindowsEnhancedModeServiceControl::query() const {
  app::EnhancedModeStatus result;
  auto& observation = result.service.emplace();
  observation.registryPresent = regkey::probeKeyNoLinks(kEnhancedServiceRegistryKey) != regkey::ProbeStatus::Missing;

  const auto manager = openServiceManager(SC_MANAGER_CONNECT);
  const auto service = findEnhancedService(manager.get(), SERVICE_QUERY_CONFIG | SERVICE_QUERY_STATUS);
  if (!service) {
    result.state = observation.registryPresent ? app::EnhancedModeState::RepairRequired : app::EnhancedModeState::Disabled;
    return result;
  }

  const bool registryPresent = observation.registryPresent;
  observation = inspectInstalledService(service.get(), currentExecutablePath());
  observation.registryPresent = registryPresent;

  const auto state = queryStatus(service.get());
  observation.runtime.running = state.dwCurrentState == SERVICE_RUNNING;
  observation.runtime.preshutdownAccepted = observation.runtime.running && (state.dwControlsAccepted & SERVICE_ACCEPT_PRESHUTDOWN) != 0;
  if (result.serviceContractSatisfied()) {
    result.state = app::EnhancedModeState::Enabled;
  } else if (result.serviceInstallationSatisfied() && observation.config.startupDisabled && state.dwCurrentState == SERVICE_STOPPED) {
    result.state = app::EnhancedModeState::Disabled;
  } else if (result.serviceConfigurationSatisfied() && !observation.runtime.running) {
    result.state = app::EnhancedModeState::Stopped;
  } else {
    result.state = app::EnhancedModeState::RepairRequired;
  }
  return result;
}

void WindowsEnhancedModeServiceControl::installAndStart(const QString& description) {
  if (description.trimmed().isEmpty()) throw std::invalid_argument("enhanced mode service description cannot be empty");
  const auto manager = openServiceManager(SC_MANAGER_CONNECT | SC_MANAGER_CREATE_SERVICE);
  ServiceHandle service = findEnhancedService(manager.get(), SERVICE_CHANGE_CONFIG | SERVICE_QUERY_STATUS | SERVICE_START | SERVICE_STOP);
  const std::wstring commandLine = serviceCommandLine();
  bool createdNew = false;
  if (!service) {
    // Create initially disabled so a partial configuration failure cannot leave
    // an unhardened auto-start LocalSystem service behind.
    service = ServiceHandle(CreateServiceW(manager.get(), kEnhancedServiceName, kEnhancedServiceDisplayName,
                                           SERVICE_CHANGE_CONFIG | SERVICE_QUERY_STATUS | SERVICE_START | DELETE, SERVICE_WIN32_OWN_PROCESS, SERVICE_DISABLED,
                                           SERVICE_ERROR_NORMAL, commandLine.c_str(), nullptr, nullptr, nullptr, L"LocalSystem", nullptr));
    if (!service) throwLastWindowsError("create enhanced mode service");
    createdNew = true;
  } else {
    // Restart even when the path matches: the executable may have been replaced
    // while the service still runs the old image.
    stopService(service.get());
    if (!ChangeServiceConfigW(service.get(), SERVICE_WIN32_OWN_PROCESS, SERVICE_DISABLED, SERVICE_NO_CHANGE, commandLine.c_str(), nullptr, nullptr, nullptr,
                              L"LocalSystem", nullptr, kEnhancedServiceDisplayName)) {
      const DWORD error = GetLastError();
      if (error == ERROR_SERVICE_MARKED_FOR_DELETE) {
        throw WindowsSystemError(error, "enhanced mode service is marked for deletion and requires a reboot or handle release before reinstallation");
      }
      throw WindowsSystemError(error, "repair enhanced mode service configuration");
    }
  }
  auto rollbackNewService = qScopeGuard([&] {
    if (createdNew && service) (void)DeleteService(service.get());
  });

  std::wstring descriptionText = description.toStdWString();
  SERVICE_DESCRIPTIONW descriptionConfig{descriptionText.data()};
  if (!ChangeServiceConfig2W(service.get(), SERVICE_CONFIG_DESCRIPTION, &descriptionConfig)) {
    throwLastWindowsError("configure enhanced mode service description");
  }

  SERVICE_PRESHUTDOWN_INFO preshutdown{kEnhancedPreshutdownTimeoutMs};
  if (!ChangeServiceConfig2W(service.get(), SERVICE_CONFIG_PRESHUTDOWN_INFO, &preshutdown)) {
    throwLastWindowsError("configure enhanced mode preshutdown timeout");
  }

  wchar_t requiredPrivileges[] = SE_TCB_NAME L"\0" SE_ASSIGNPRIMARYTOKEN_NAME L"\0" SE_INCREASE_QUOTA_NAME L"\0";
  SERVICE_REQUIRED_PRIVILEGES_INFOW privileges{requiredPrivileges};
  if (!ChangeServiceConfig2W(service.get(), SERVICE_CONFIG_REQUIRED_PRIVILEGES_INFO, &privileges)) {
    throwLastWindowsError("configure enhanced mode service privileges");
  }

  if (!ChangeServiceConfigW(service.get(), SERVICE_NO_CHANGE, SERVICE_AUTO_START, SERVICE_NO_CHANGE, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr,
                            nullptr)) {
    throwLastWindowsError("enable enhanced mode service automatic startup");
  }
  rollbackNewService.dismiss();

  if (!StartServiceW(service.get(), 0, nullptr) && GetLastError() != ERROR_SERVICE_ALREADY_RUNNING) {
    throwLastWindowsError("start enhanced mode service");
  }
  waitForState(service.get(), SERVICE_RUNNING, kServiceStateTimeout);
}

void WindowsEnhancedModeServiceControl::start() {
  const auto manager = openServiceManager(SC_MANAGER_CONNECT);
  const auto service = findEnhancedService(manager.get(), SERVICE_QUERY_CONFIG | SERVICE_QUERY_STATUS | SERVICE_START);
  if (!service) throw std::runtime_error("enhanced mode service does not exist");
  validateInstalledServiceContract(service.get(), currentExecutablePath());
  if (!StartServiceW(service.get(), 0, nullptr) && GetLastError() != ERROR_SERVICE_ALREADY_RUNNING) {
    throwLastWindowsError("start enhanced mode service");
  }
  waitForState(service.get(), SERVICE_RUNNING, kServiceStateTimeout);
}

void WindowsEnhancedModeServiceControl::disable() {
  const auto manager = openServiceManager(SC_MANAGER_CONNECT);
  const auto service = findEnhancedService(manager.get(), SERVICE_STOP | SERVICE_QUERY_STATUS | SERVICE_CHANGE_CONFIG);
  if (!service) throw std::runtime_error("enhanced mode service does not exist");
  stopService(service.get());
  if (!ChangeServiceConfigW(service.get(), SERVICE_NO_CHANGE, SERVICE_DISABLED, SERVICE_NO_CHANGE, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr,
                            nullptr)) {
    throwLastWindowsError("disable enhanced mode service startup");
  }
}

std::vector<app::RegistryCommitTarget> WindowsEnhancedModeServiceControl::planRegistryCommit() const {
  return windows::planRegistryTreeCommit(kEnhancedServiceRegistryKey);
}

std::vector<app::RegistryCommitTarget> WindowsEnhancedModeServiceControl::planRegistryDeletion() const {
  return windows::planRegistryTreeDeletion(kEnhancedServiceRegistryKey);
}

void WindowsEnhancedModeServiceControl::deleteRegistryRemnants() { regkey::deleteTree(kEnhancedServiceRegistryKey); }

app::EnhancedModeServiceControl::Removal WindowsEnhancedModeServiceControl::stopAndMarkForDeletion() {
  const auto manager = openServiceManager(SC_MANAGER_CONNECT);
  auto service = findEnhancedService(manager.get(), SERVICE_STOP | SERVICE_QUERY_STATUS | DELETE);
  if (!service) return {RemovalState::Absent, {}};

  stopService(service.get());
  if (!DeleteService(service.get())) {
    const DWORD error = GetLastError();
    if (error == ERROR_SERVICE_MARKED_FOR_DELETE) {
      return {RemovalState::AlreadyMarkedForDeletion, std::make_unique<ServiceDeletionBarrier>(std::move(service))};
    }
    throw WindowsSystemError(error, "delete enhanced mode service");
  }
  // Retain a service handle after DeleteService so SCM cannot remove the
  // registry subtree before its persistent deletion commits finish.
  return {RemovalState::MarkedForDeletion, std::make_unique<ServiceDeletionBarrier>(std::move(service))};
}

}  // namespace uwf::windows
