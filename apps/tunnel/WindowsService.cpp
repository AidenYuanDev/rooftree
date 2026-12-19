/*
 * This file is part of Rooftree, under the GNU GPL, version 3 or later: see COPYING.
 */

#include "WindowsService.h"

#ifdef _WIN32
#include <windows.h>
#include <winsvc.h>

#include <filesystem>
#include <memory>
#include <print>
#include <system_error>
#include <type_traits>
#endif

namespace Tunnel {
#ifdef _WIN32
namespace {
constexpr wchar_t const* ServiceName = L"RooftreeTunnel";
constexpr DWORD StopTimeout = 10000;

struct CloseService {
  void operator()(SC_HANDLE handle) const { CloseServiceHandle(handle); }
};
using ServiceHandle = std::unique_ptr<std::remove_pointer_t<SC_HANDLE>, CloseService>;

auto Failed(char const* what) {
  return std::unexpected(
      std::string(what) + ": " + std::system_category().message(int(GetLastError())));
}

// The running service: there is one in a process, and Windows gives its callbacks no argument
struct {
  std::filesystem::path ConfigFile;
  ServiceMain Run = nullptr;
  Rooftree::Asio::IoContext IoContext{1};
  SERVICE_STATUS_HANDLE Handle = nullptr;
} Service;

void Report(DWORD state, DWORD exitCode = NO_ERROR) {
  SERVICE_STATUS status = {};
  status.dwServiceType = SERVICE_WIN32_OWN_PROCESS;
  status.dwCurrentState = state;
  status.dwControlsAccepted =
      state == SERVICE_RUNNING ? SERVICE_ACCEPT_STOP | SERVICE_ACCEPT_SHUTDOWN : 0;
  status.dwWin32ExitCode = exitCode;
  status.dwWaitHint = state == SERVICE_STOP_PENDING ? StopTimeout : 0;
  SetServiceStatus(Service.Handle, &status);
}

DWORD WINAPI OnControl(DWORD control, DWORD, void*, void*) {
  switch (control) {
    case SERVICE_CONTROL_STOP:
    case SERVICE_CONTROL_SHUTDOWN:
      Report(SERVICE_STOP_PENDING);
      Service.IoContext.stop();
      return NO_ERROR;
    case SERVICE_CONTROL_INTERROGATE:
      return NO_ERROR;
    default:
      return ERROR_CALL_NOT_IMPLEMENTED;
  }
}

void WINAPI OnStart(DWORD, wchar_t**) {
  Service.Handle = RegisterServiceCtrlHandlerExW(ServiceName, OnControl, nullptr);
  if (!Service.Handle)
    return;
  Report(SERVICE_RUNNING);
  std::error_code error;
  std::filesystem::current_path(Service.ConfigFile.parent_path(), error);
  int result = Service.Run(Service.ConfigFile.string(), Service.IoContext);
  Report(SERVICE_STOPPED, result == 0 ? NO_ERROR : ERROR_INVALID_DATA);
}

Rooftree::Result<ServiceHandle> OpenManager() {
  ServiceHandle manager(OpenSCManagerW(nullptr, nullptr, SC_MANAGER_ALL_ACCESS));
  if (!manager)
    return Failed("Can't change the services (run this as administrator)");
  return manager;
}
}  // namespace

Rooftree::Result<> InstallService(std::string const& configFile) {
  std::error_code error;
  std::filesystem::path config = std::filesystem::canonical(configFile, error);
  if (error)
    return std::unexpected(configFile + ": " + error.message());
  wchar_t program[32768];
  DWORD size = GetModuleFileNameW(nullptr, program, DWORD(std::size(program)));
  if (!size || size == std::size(program))
    return Failed("Where is this program");

  auto manager = OpenManager();
  if (!manager)
    return std::unexpected(manager.error());
  std::wstring command = L"\"" + std::wstring(program) + L"\" service \"" + config.wstring() +
                         L"\"";
  ServiceHandle service(CreateServiceW(
      manager->get(),
      ServiceName,
      L"Rooftree tunnel client",
      SERVICE_ALL_ACCESS,
      SERVICE_WIN32_OWN_PROCESS,
      SERVICE_AUTO_START,
      SERVICE_ERROR_NORMAL,
      command.c_str(),
      nullptr,
      nullptr,
      L"Tcpip\0Dnscache\0",
      L"NT AUTHORITY\\LocalService",
      nullptr));
  if (!service)
    return Failed("Can't create the service");

  // After a crash: again, 5 seconds later
  SC_ACTION restart = {SC_ACTION_RESTART, 5000};
  SERVICE_FAILURE_ACTIONSW actions = {};
  actions.dwResetPeriod = 24 * 60 * 60;
  actions.cActions = 1;
  actions.lpsaActions = &restart;
  if (!ChangeServiceConfig2W(service.get(), SERVICE_CONFIG_FAILURE_ACTIONS, &actions))
    return Failed("Can't set the service to restart");

  if (!StartServiceW(service.get(), 0, nullptr))
    return Failed("The service is installed but doesn't start");
  std::print("The service is installed and started: sc query RooftreeTunnel\n");
  return {};
}

Rooftree::Result<> UninstallService() {
  auto manager = OpenManager();
  if (!manager)
    return std::unexpected(manager.error());
  ServiceHandle service(OpenServiceW(manager->get(), ServiceName, SERVICE_ALL_ACCESS));
  if (!service)
    return Failed("Can't open the service");

  // Deleted once it has stopped
  SERVICE_STATUS status;
  ControlService(service.get(), SERVICE_CONTROL_STOP, &status);
  if (!DeleteService(service.get()))
    return Failed("Can't delete the service");
  std::print("The service is gone\n");
  return {};
}

Rooftree::Result<> RunAsService(std::string const& configFile, ServiceMain run) {
  Service.ConfigFile = configFile;
  Service.Run = run;
  std::wstring name = ServiceName;
  SERVICE_TABLE_ENTRYW table[] = {{name.data(), OnStart}, {nullptr, nullptr}};
  if (!StartServiceCtrlDispatcherW(table))
    return Failed("Only Windows starts this as a service, see tunnel_client install");
  return {};
}
#else
namespace {
auto OnlyWindows() {
  return std::unexpected<std::string>(
      "Only on Windows. Here systemd starts it, see apps/tunnel/README.md");
}
}  // namespace

Rooftree::Result<> InstallService(std::string const&) {
  return OnlyWindows();
}

Rooftree::Result<> UninstallService() {
  return OnlyWindows();
}

Rooftree::Result<> RunAsService(std::string const&, ServiceMain) {
  return OnlyWindows();
}
#endif
}  // namespace Tunnel
