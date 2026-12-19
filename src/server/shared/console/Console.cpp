/*
 * This file is part of Rooftree, under the GNU GPL, version 3 or later: see COPYING.
 */

#include "Console.h"

#include "Log.h"
#include "SessionMgr.h"
#include "Terminal.h"

#include <cstdio>
#include <mutex>
#include <optional>
#include <typeinfo>

namespace Rooftree::Server {
namespace {
std::string const TerminalSessionKey = "<console>";
}

ConsoleMessage::ConsoleMessage(
    MessageType const& type,
    std::string sessionKey,
    std::shared_ptr<ConsoleOutput> output,
    CommandTable const& commands,
    std::string line,
    Kind kind)
    : Message(type, std::move(sessionKey), boost::asio::ip::address_v4::loopback()),
      _output(std::move(output)),
      _commands(commands),
      _line(std::move(line)),
      _kind(kind) {}

void ConsoleMessage::Process(Session& session) {
  ConsoleSession* console = dynamic_cast<ConsoleSession*>(&session);
  if (!console) {
    RT_LOG_ERROR(
        "server.console",
        "The console's messages went to a {}, CreateSession must make a ConsoleSession for them",
        typeid(session).name());
    return;
  }

  if (_kind == Kind::Closed) {
    // A running command still finishes, into an output nobody reads
    console->_answer = nullptr;
    console->Close();
    return;
  }

  if (console->_answer)
    return std::exchange(console->_answer, nullptr)(std::move(_line));

  // Until the handler is gone, asynchronous work included
  console->_running = true;
  std::shared_ptr<ConsoleOutput> output = _output;
  auto handler = std::make_shared<CommandHandler>(
      session, [output](std::string_view text) { output->Print(text); },
      [console, output] {
        console->_running = false;
        output->Ready();
      },
      [console,
       output](std::string_view prompt, bool secret, std::function<void(std::string)> answer) {
        console->_answer = std::move(answer);
        output->Ask(prompt, secret);
      });

  std::string name = _commands.Execute(*handler, _line);
  if (!name.empty())
    RT_LOG_INFO("server.console", "Console {}: {}", GetSessionKey(), name);
}

void ConsoleMessage::Reject(RejectReason /*reason*/) {
  if (_kind == Kind::Closed)
    return;

  _output->Print("The server is busy, the command did not run");
  _output->Ready();
}

bool IsConsoleMessage(Message const& message) {
  return dynamic_cast<ConsoleMessage const*>(&message) != nullptr;
}

// stdout, and a secret answer typed with the terminal's echo off
class ConsoleThread::TerminalOutput final : public ConsoleOutput {
 public:
  explicit TerminalOutput(std::string prompt) : _prompt(std::move(prompt)) {}

  void Print(std::string_view text) override {
    std::scoped_lock lock(_mutex);
    std::fwrite(text.data(), 1, text.size(), stdout);
    std::fputc('\n', stdout);
    std::fflush(stdout);
  }

  void Ask(std::string_view prompt, bool secret) override {
    std::scoped_lock lock(_mutex);
    if (secret)
      _echoOff.emplace();
    _asking = true;
    std::fwrite(prompt.data(), 1, prompt.size(), stdout);
    std::fflush(stdout);
  }

  void Ready() override {
    std::scoped_lock lock(_mutex);
    std::fwrite(_prompt.data(), 1, _prompt.size(), stdout);
    std::fflush(stdout);
  }

  // The console thread, after a line: whether it answers a question. The echo is back on
  bool TakeAnswer() {
    std::scoped_lock lock(_mutex);
    RestoreEcho();
    return std::exchange(_asking, false);
  }

  void RestoreEcho() {
    bool wasOff = _echoOff && *_echoOff;
    _echoOff.reset();
    if (!wasOff)
      return;

    // The Enter of the answer wasn't echoed either
    std::fputc('\n', stdout);
    std::fflush(stdout);
  }

 private:
  std::mutex _mutex;
  std::string _prompt;
  bool _asking = false;
  std::optional<EchoOff> _echoOff;
};

ConsoleThread::ConsoleThread(
    SessionMgr& sessionMgr,
    CommandTable const& commands,
    std::string prompt)
    : _sessionMgr(sessionMgr),
      _type(sessionMgr.GetMessageTypes().Register("console")),
      _commands(commands),
      _output(std::make_shared<TerminalOutput>(std::move(prompt))) {}

ConsoleThread::~ConsoleThread() {
  Stop();
}

bool ConsoleThread::CanStart() {
  return IsTerminal();
}

void ConsoleThread::Start() {
  _stopped = false;
  _thread = std::thread([this] { Run(); });
}

void ConsoleThread::Stop() {
  _stopped = true;
  if (_thread.joinable()) {
    if (_reading)
      _reader.Wake();
    _thread.join();
  }
  _output->TakeAnswer();
}

void ConsoleThread::Run() {
  _output->Ready();

  // With a timeout, or woken by Stop(): it is noticed
  std::string buffer;
  _reading = true;
  while (!_stopped) {
    TerminalReader::Result result = _reader.Read(buffer, 100ms);
    if (_stopped)
      break;
    if (result == TerminalReader::Result::Nothing)
      continue;
    if (result == TerminalReader::Result::End) {
      RT_LOG_INFO("server.console", "End of the console's input, the console stops");
      break;
    }

    for (std::size_t end = buffer.find('\n'); end != std::string::npos; end = buffer.find('\n')) {
      std::string line = buffer.substr(0, end);
      buffer.erase(0, end + 1);
      if (!line.empty() && line.back() == '\r')
        line.pop_back();

      // An answer may be empty, a command may not
      if (!_output->TakeAnswer() && line.find_first_not_of(" \t") == std::string::npos) {
        _output->Ready();
        continue;
      }

      _sessionMgr.Enqueue(
          std::make_unique<ConsoleMessage>(
              _type, TerminalSessionKey, _output, _commands, std::move(line)));
    }
  }
  _reading = false;
}
}  // namespace Rooftree::Server
