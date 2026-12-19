/*
 * This file is part of Rooftree, under the GNU GPL, version 3 or later: see COPYING.
 *
 * The terminal on stdin, termios on Unix and the console on Windows, for both consoles (Console.h,
 * ConsoleSocket.h).
 */

#pragma once

#include "Duration.h"

#include <memory>
#include <string>

namespace Rooftree::Server {
// stdin is a terminal. On Windows not the pipe an MSYS terminal (mintty) gives a program
bool IsTerminal();

// What is typed isn't shown while one lives
class EchoOff {
 public:
  EchoOff();
  EchoOff(EchoOff const&) = delete;
  EchoOff& operator=(EchoOff const&) = delete;
  ~EchoOff();

  // False: stdin is no terminal, or it wouldn't
  explicit operator bool() const { return _saved != nullptr; }

 private:
  struct Mode;
  std::unique_ptr<Mode> _saved;
};

// The terminal's input in UTF-8, as the lines are typed, for one thread at a time
class TerminalReader {
 public:
  enum class Result { Read, Nothing, End };

  // Adds what there is to buffer. Nothing: nothing came within timeout, or Wake. On Windows there is
  // no timeout, a line being typed can't be left halfway
  Result Read(std::string& buffer, Milliseconds timeout);

  // Any thread: a Read that has no timeout returns soon
  void Wake();
};
}  // namespace Rooftree::Server
