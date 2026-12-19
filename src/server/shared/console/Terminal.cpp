/*
 * This file is part of Rooftree, under the GNU GPL, version 3 or later: see COPYING.
 */

#include "Terminal.h"

#include "Define.h"

#ifdef _WIN32
#include <windows.h>
#else
#include <poll.h>
#include <termios.h>
#include <unistd.h>

#include <cerrno>
#endif

namespace Rooftree::Server {
#ifdef _WIN32
struct EchoOff::Mode {
  DWORD Value = 0;
};

bool IsTerminal() {
  DWORD mode = 0;
  return GetConsoleMode(GetStdHandle(STD_INPUT_HANDLE), &mode);
}

EchoOff::EchoOff() {
  HANDLE input = GetStdHandle(STD_INPUT_HANDLE);
  Mode mode;
  if (GetConsoleMode(input, &mode.Value) &&
      SetConsoleMode(input, mode.Value & ~DWORD(ENABLE_ECHO_INPUT)))
    _saved = std::make_unique<Mode>(mode);
}

EchoOff::~EchoOff() {
  if (_saved)
    SetConsoleMode(GetStdHandle(STD_INPUT_HANDLE), _saved->Value);
}

TerminalReader::Result TerminalReader::Read(std::string& buffer, Milliseconds /*timeout*/) {
  // A whole line, edited with the console's own keys; a longer one comes in parts
  wchar_t text[1024];
  DWORD length = 0;
  SetLastError(ERROR_SUCCESS);
  if (!ReadConsoleW(GetStdHandle(STD_INPUT_HANDLE), text, DWORD(std::size(text)), &length, nullptr))
    return Result::End;
  // Ctrl+C, which is the signal handler's
  if (!length)
    return Result::Nothing;
  // Ctrl+Z and Enter, the end of the input there
  if (text[0] == L'\x1a')
    return Result::End;

  // A surrogate pair cut in two would need the next part: the console hands out whole lines first,
  // only one of more than 1024 characters can be cut
  int size = WideCharToMultiByte(CP_UTF8, 0, text, int(length), nullptr, 0, nullptr, nullptr);
  std::size_t old = buffer.size();
  buffer.resize(old + std::size_t(size));
  WideCharToMultiByte(CP_UTF8, 0, text, int(length), buffer.data() + old, size, nullptr, nullptr);
  return Result::Read;
}

// Presses Enter for the user: nothing else ends ReadConsole from outside
void TerminalReader::Wake() {
  INPUT_RECORD enter{};
  enter.EventType = KEY_EVENT;
  enter.Event.KeyEvent.bKeyDown = TRUE;
  enter.Event.KeyEvent.wRepeatCount = 1;
  enter.Event.KeyEvent.wVirtualKeyCode = 0x0D;  // VK_RETURN, which NOUSER leaves out
  enter.Event.KeyEvent.uChar.UnicodeChar = L'\r';
  DWORD written = 0;
  WriteConsoleInputW(GetStdHandle(STD_INPUT_HANDLE), &enter, 1, &written);
}
#else
struct EchoOff::Mode {
  termios Value{};
};

bool IsTerminal() {
  return isatty(STDIN_FILENO);
}

EchoOff::EchoOff() {
  Mode mode;
  if (tcgetattr(STDIN_FILENO, &mode.Value) != 0)
    return;
  termios silent = mode.Value;
  silent.c_lflag &= ~tcflag_t(ECHO);
  if (tcsetattr(STDIN_FILENO, TCSANOW, &silent) == 0)
    _saved = std::make_unique<Mode>(mode);
}

EchoOff::~EchoOff() {
  if (_saved)
    tcsetattr(STDIN_FILENO, TCSANOW, &_saved->Value);
}

TerminalReader::Result TerminalReader::Read(std::string& buffer, Milliseconds timeout) {
  pollfd input{.fd = STDIN_FILENO, .events = POLLIN, .revents = 0};
  int ready = poll(&input, 1, int(timeout.count()));
  if (ready == 0 || (ready < 0 && errno == EINTR))
    return Result::Nothing;
  if (ready < 0)
    return Result::End;

  char chunk[1024];
  ssize_t read = ::read(STDIN_FILENO, chunk, sizeof(chunk));
  if (read < 0 && errno == EINTR)
    return Result::Nothing;
  if (read <= 0)
    return Result::End;
  buffer.append(chunk, std::size_t(read));
  return Result::Read;
}

// Read has its timeout
void TerminalReader::Wake() {}
#endif
}  // namespace Rooftree::Server
