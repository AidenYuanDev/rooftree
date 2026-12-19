/*
 * This file is part of Rooftree, under the GNU GPL, version 3 or later: see COPYING.
 */

#include "ConsoleSocketFile.h"

#ifdef _WIN32
// clang-format off: the order matters
#include <winsock2.h>
#include <windows.h>
#include <afunix.h>
#include <sddl.h>
// clang-format on

#include <filesystem>
#include <memory>
#include <vector>
#else
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cerrno>
#include <cstring>
#endif

namespace Rooftree::Server {
#ifdef _WIN32
namespace {
struct CloseHandleOf {
  void operator()(HANDLE handle) const { CloseHandle(handle); }
};
using UniqueHandle = std::unique_ptr<void, CloseHandleOf>;

std::string ErrorText(DWORD error) {
  return std::error_code(int(error), std::system_category()).message();
}

// A SID and what it points into
using Sid = std::vector<std::byte>;

Sid GetUser(HANDLE token) {
  DWORD size = 0;
  GetTokenInformation(token, TokenUser, nullptr, 0, &size);
  std::vector<std::byte> user(size);
  if (!size || !GetTokenInformation(token, TokenUser, user.data(), size, &size))
    return {};
  PSID sid = reinterpret_cast<TOKEN_USER*>(user.data())->User.Sid;
  Sid copy(GetLengthSid(sid));
  return CopySid(DWORD(copy.size()), copy.data(), sid) ? copy : Sid();
}

Sid GetWellKnown(WELL_KNOWN_SID_TYPE type) {
  Sid sid(SECURITY_MAX_SID_SIZE);
  DWORD size = DWORD(sid.size());
  return CreateWellKnownSid(type, nullptr, sid.data(), &size) ? sid : Sid();
}

Sid GetOwnUser() {
  HANDLE token = nullptr;
  if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token))
    return {};
  return GetUser(UniqueHandle(token).get());
}
}  // namespace

SocketFile FindSocketFile(std::string const& path) {
  WIN32_FIND_DATAW data{};
  HANDLE find = FindFirstFileW(std::filesystem::path(path).c_str(), &data);
  if (find == INVALID_HANDLE_VALUE)
    return SocketFile::None;
  FindClose(find);
  bool socket = (data.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) &&
                data.dwReserved0 == IO_REPARSE_TAG_AF_UNIX;
  return socket ? SocketFile::Socket : SocketFile::SomethingElse;
}

void RemoveSocketFile(std::string const& path) {
  DeleteFileW(std::filesystem::path(path).c_str());
}

Rooftree::Result<> RestrictSocketFile(std::string const& path) {
  auto failed = [](DWORD error) {
    return std::unexpected("access control list: " + ErrorText(error));
  };
  Sid user = GetOwnUser();
  wchar_t* name = nullptr;
  if (user.empty() || !ConvertSidToStringSidW(user.data(), &name))
    return failed(GetLastError());
  // All access for the user, the system (SY) and the administrators (BA). Protected (P): nothing is
  // inherited from the directory
  std::wstring text = L"D:P(A;;FA;;;" + std::wstring(name) + L")(A;;FA;;;SY)(A;;FA;;;BA)";
  LocalFree(name);
  PSECURITY_DESCRIPTOR descriptor = nullptr;
  if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(
          text.c_str(), SDDL_REVISION_1, &descriptor, nullptr))
    return failed(GetLastError());

  // The socket's file itself, it can't be opened otherwise
  HANDLE file = CreateFileW(
      std::filesystem::path(path).c_str(), READ_CONTROL | WRITE_DAC,
      FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
      FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
  DWORD error = ERROR_SUCCESS;
  if (file == INVALID_HANDLE_VALUE) {
    error = GetLastError();
  } else {
    if (!SetKernelObjectSecurity(
            file, DACL_SECURITY_INFORMATION | PROTECTED_DACL_SECURITY_INFORMATION, descriptor))
      error = GetLastError();
    CloseHandle(file);
  }
  LocalFree(descriptor);
  if (error)
    return failed(error);
  return {};
}

SocketPeer GetSocketPeer(boost::asio::local::stream_protocol::socket& socket) {
  DWORD process = 0;
  DWORD size = 0;
  if (WSAIoctl(
          socket.native_handle(),
          SIO_AF_UNIX_GETPEERPID,
          nullptr,
          0,
          &process,
          sizeof(process),
          &size,
          nullptr,
          nullptr) != 0)
    return {.Allowed = false, .Name = "an unknown process"};

  SocketPeer peer{.Allowed = false, .Name = "process " + std::to_string(process)};
  // Another user's can't be opened by one who is no administrator: not allowed then
  UniqueHandle handle(OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, process));
  HANDLE token = nullptr;
  if (!handle || !OpenProcessToken(handle.get(), TOKEN_QUERY | TOKEN_DUPLICATE, &token))
    return peer;
  UniqueHandle owned(token);

  Sid user = GetUser(token);
  Sid own = GetOwnUser();
  if (!user.empty() && !own.empty() && EqualSid(user.data(), own.data())) {
    peer.Allowed = true;
    return peer;
  }
  // Running as administrator, the system included: checked on a copy to impersonate with
  HANDLE copy = nullptr;
  if (!DuplicateToken(token, SecurityIdentification, &copy))
    return peer;
  UniqueHandle ownedCopy(copy);
  Sid administrators = GetWellKnown(WinBuiltinAdministratorsSid);
  BOOL administrator = FALSE;
  peer.Allowed = !administrators.empty() &&
                 CheckTokenMembership(copy, administrators.data(), &administrator) && administrator;
  return peer;
}
#else
SocketFile FindSocketFile(std::string const& path) {
  struct stat existing{};
  if (lstat(path.c_str(), &existing) != 0)
    return SocketFile::None;
  return S_ISSOCK(existing.st_mode) ? SocketFile::Socket : SocketFile::SomethingElse;
}

void RemoveSocketFile(std::string const& path) {
  ::unlink(path.c_str());
}

Rooftree::Result<> RestrictSocketFile(std::string const& path) {
  if (::chmod(path.c_str(), S_IRUSR | S_IWUSR) != 0)
    return std::unexpected(std::string("chmod: ") + std::strerror(errno));
  return {};
}

SocketPeer GetSocketPeer(boost::asio::local::stream_protocol::socket& socket) {
  ucred peer{};
  socklen_t length = sizeof(peer);
  if (getsockopt(socket.native_handle(), SOL_SOCKET, SO_PEERCRED, &peer, &length) != 0)
    return {.Allowed = false, .Name = "an unknown user"};
  return {
      .Allowed = peer.uid == 0 || peer.uid == geteuid(), .Name = "uid " + std::to_string(peer.uid)};
}
#endif
}  // namespace Rooftree::Server
