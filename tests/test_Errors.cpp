/*
 * This file is part of Rooftree, under the GNU GPL, version 3 or later: see COPYING.
 */

#include "Errors.h"
#include "rooftree_catch2.h"

#ifdef _WIN32
#include <windows.h>

#include <cstdio>
#include <cstdlib>
#else
#include <sys/resource.h>
#include <sys/wait.h>
#include <unistd.h>

#include <csignal>
#endif

#include <string>
#include <string_view>

namespace {
[[gnu::noinline]] void FailingAssertion(int value) {
  ASSERT(value == 2, "value is %d", value);
}

struct ChildResult {
  bool Aborted = false;
  std::string Stderr;
};

#ifdef _WIN32
// The test of this name, hidden, in another process of this program: there is no fork
ChildResult RunInChild(char const* test) {
  char program[MAX_PATH];
  REQUIRE(GetModuleFileNameA(nullptr, program, MAX_PATH) < MAX_PATH);
  // cmd takes the outer quotes away
  std::string command = "\"\"" + std::string(program) + "\" \"" + test + "\" 2>&1\"";
  FILE* pipe = _popen(command.c_str(), "rb");
  REQUIRE(pipe);
  ChildResult result;
  char buffer[4096];
  for (std::size_t n; (n = std::fread(buffer, 1, sizeof(buffer), pipe)) > 0;)
    result.Stderr.append(buffer, n);
  result.Aborted = _pclose(pipe) == 3;  // what abort() exits with
  return result;
}
#else
// The assertion aborts: in a child, its stderr read through a pipe, no core dump
ChildResult RunInChild(void (*failing)()) {
  int fds[2];
  REQUIRE(pipe(fds) == 0);
  pid_t pid = fork();
  REQUIRE(pid >= 0);
  if (pid == 0) {
    // Catch2's own handler would report the abort as a failure of this test, from the child
    std::signal(SIGABRT, SIG_DFL);
    rlimit noCore{};
    setrlimit(RLIMIT_CORE, &noCore);
    dup2(fds[1], STDERR_FILENO);
    dup2(fds[1], STDOUT_FILENO);
    close(fds[0]);
    failing();
    _exit(0);
  }

  close(fds[1]);
  ChildResult result;
  char buffer[4096];
  for (ssize_t n; (n = read(fds[0], buffer, sizeof(buffer))) > 0;)
    result.Stderr.append(buffer, std::size_t(n));
  close(fds[0]);

  int status = 0;
  waitpid(pid, &status, 0);
  result.Aborted = WIFSIGNALED(status) && WTERMSIG(status) == SIGABRT;
  return result;
}
#endif
}  // namespace

#ifdef _WIN32
TEST_CASE("Errors: fails an ASSERT", "[.]") {
  // Neither the dialog nor the report of a crash
  _set_abort_behavior(0, _WRITE_ABORT_MSG | _CALL_REPORTFAULT);
  FailingAssertion(1);
}
#endif

TEST_CASE("A failed ASSERT writes where, what and the stack trace, then aborts", "[Errors]") {
#ifdef _WIN32
  ChildResult result = RunInChild("Errors: fails an ASSERT");
#else
  ChildResult result = RunInChild([] { FailingAssertion(1); });
#endif

  CHECK(result.Aborted);
  CHECK(result.Stderr.find("ASSERTION FAILED: value == 2") != std::string::npos);
  CHECK(result.Stderr.find("value is 1") != std::string::npos);
  // The function that asserted is a frame of the trace ("   1#  FailingAssertion at ..."), not only
  // the __func__ of the first line
  bool inTrace = false;
  for (std::size_t start = 0, end; start < result.Stderr.size(); start = end + 1) {
    end = result.Stderr.find('\n', start);
    if (end == std::string::npos)
      end = result.Stderr.size();
    std::string_view line(result.Stderr.data() + start, end - start);
    if (line.find("# ") != std::string_view::npos &&
        line.find("FailingAssertion") != std::string_view::npos)
      inTrace = true;
  }
  CHECK(inTrace);
}
