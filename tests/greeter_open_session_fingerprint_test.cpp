// The padlock's session policy and the fingerprint helper's process handling.
#include "greeter/fingerprint_helper.h"
#include "greeter/open_sessions.h"

#include <cerrno>
#include <chrono>
#include <csignal>
#include <iostream>
#include <poll.h>
#include <string>
#include <thread>
#include <vector>

namespace {

  int g_failures = 0;

  void check(bool condition, const char* what) {
    if (!condition) {
      std::cerr << "FAIL: " << what << '\n';
      ++g_failures;
    }
  }

  greeter::SessionSummary graphical(const std::string& user, const std::string& seat = "seat0") {
    return {.user = user, .seat = seat, .sessionClass = "user", .state = "online", .type = "wayland", .remote = false};
  }

  void sessionPolicy() {
    using greeter::isResumableSession;
    check(isResumableSession(graphical("alice"), "seat0"), "a local wayland session counts");
    auto x11 = graphical("alice");
    x11.type = "x11";
    x11.state = "active";
    check(isResumableSession(x11, "seat0"), "an active x11 session counts");
    auto text = graphical("alice");
    text.type = "tty";
    check(!isResumableSession(text, "seat0"), "a text login on a VT does not count");
    auto closing = graphical("alice");
    closing.state = "closing";
    check(!isResumableSession(closing, "seat0"), "a closing session does not count");
    auto remote = graphical("alice");
    remote.remote = true;
    check(!isResumableSession(remote, "seat0"), "a remote session does not count");
    auto greeterSession = graphical("greeter");
    greeterSession.sessionClass = "greeter";
    check(!isResumableSession(greeterSession, "seat0"), "a greeter session does not count");
    check(!isResumableSession(graphical("alice", "seat1"), "seat0"), "another seat's session does not count");

    const auto counts = greeter::countResumableSessions(
        {graphical("alice"), graphical("bob"), graphical("bob"), text, graphical("carol", "seat1")}, "seat0"
    );
    check(counts.size() == 2, "two users with sessions on seat0");
    check(counts.contains("alice") && counts.at("alice") == 1, "alice has one session");
    check(counts.contains("bob") && counts.at("bob") == 2, "bob has two sessions (ambiguous)");
    check(!counts.contains("carol"), "carol is on another seat");
  }

  // Reads lines until the run is over or the time runs out.
  std::vector<std::string> readAll(FingerprintHelper& helper, std::chrono::milliseconds limit) {
    std::vector<std::string> lines;
    const auto deadline = std::chrono::steady_clock::now() + limit;
    while (helper.fd() >= 0 && std::chrono::steady_clock::now() < deadline) {
      pollfd pfd{.fd = helper.fd(), .events = POLLIN, .revents = 0};
      ::poll(&pfd, 1, 50);
      for (auto& line : helper.readLines()) {
        lines.push_back(std::move(line));
      }
    }
    return lines;
  }

  bool reapWithin(FingerprintHelper& helper, pid_t pid, std::chrono::milliseconds limit) {
    const auto deadline = std::chrono::steady_clock::now() + limit;
    while (std::chrono::steady_clock::now() < deadline) {
      helper.reap();
      if (::kill(pid, 0) != 0 && errno == ESRCH) {
        return true;
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    return false;
  }

  void helperReportsLines() {
    FingerprintHelper helper;
    check(helper.start("printf 'ready\\nmatched\\n'; echo", "alice"), "the command starts");
    const auto lines = readAll(helper, std::chrono::seconds(3));
    check(lines.size() >= 2 && lines[0] == "ready" && lines[1] == "matched", "the reports arrive line by line");
    check(!helper.running(), "the run is over at the end of its output");
  }

  void helperGetsTheUser() {
    FingerprintHelper helper;
    check(helper.start("printf '%s\\n'", "o'hara; true"), "the command starts");
    const auto lines = readAll(helper, std::chrono::seconds(3));
    check(lines.size() == 1 && lines[0] == "o'hara; true", "the user is one argument, not shell text");
  }

  void stopDoesNotWait() {
    FingerprintHelper helper;
    // Ignores SIGTERM: only the SIGKILL from reap() ends it.
    check(helper.start("trap '' TERM; echo ready; while :; do sleep 0.1; done; :", "alice"), "the command starts");
    const auto first = readAll(helper, std::chrono::milliseconds(300));
    check(!first.empty() && first[0] == "ready", "it started");
    helper.reap();
    const auto before = std::chrono::steady_clock::now();
    helper.stop();
    const auto took = std::chrono::steady_clock::now() - before;
    check(took < std::chrono::milliseconds(100), "stop() returns without waiting for the process");
    check(!helper.running() && helper.fd() < 0, "stopped");
  }

  void stopReachesTheGroup() {
    FingerprintHelper helper;
    // The child writes the pid of a grandchild, which must go with the group.
    check(helper.start("sleep 30 & echo $!; wait; :", "alice"), "the command starts");
    std::vector<std::string> lines;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    while (lines.empty() && std::chrono::steady_clock::now() < deadline) {
      pollfd pfd{.fd = helper.fd(), .events = POLLIN, .revents = 0};
      ::poll(&pfd, 1, 50);
      lines = helper.readLines();
    }
    check(!lines.empty(), "the grandchild's pid arrived");
    if (lines.empty()) {
      return;
    }
    const pid_t grandchild = static_cast<pid_t>(std::stoi(lines[0]));
    helper.stop();
    check(reapWithin(helper, grandchild, std::chrono::seconds(3)), "the whole process group is gone");
  }

} // namespace

int main() {
  std::signal(SIGPIPE, SIG_IGN);
  sessionPolicy();
  helperReportsLines();
  helperGetsTheUser();
  stopDoesNotWait();
  stopReachesTheGroup();
  if (g_failures == 0) {
    std::cout << "ok\n";
  }
  return g_failures == 0 ? 0 : 1;
}
