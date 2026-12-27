#include "accounts/userdb.h"

#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <iostream>
#include <nlohmann/json.hpp>
#include <string>
#include <string_view>
#include <sys/socket.h>
#include <sys/un.h>
#include <thread>
#include <unistd.h>
#include <utility>
#include <vector>

namespace {

  bool g_ok = true;

  void expect(bool condition, std::string_view what) {
    if (!condition) {
      std::cerr << "FAIL: " << what << '\n';
      g_ok = false;
    }
  }

  // Serves one Varlink connection on socketPath: reads one NUL-terminated
  // request, stores it and answers with the given NUL-terminated replies.
  class FakeService {
  public:
    FakeService(const std::filesystem::path& socketPath, std::vector<std::string> replies)
        : m_replies(std::move(replies)) {
      m_listener = ::socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
      sockaddr_un address{};
      address.sun_family = AF_UNIX;
      std::strncpy(address.sun_path, socketPath.c_str(), sizeof(address.sun_path) - 1);
      if (::bind(m_listener, reinterpret_cast<const sockaddr*>(&address), sizeof(address)) != 0
          || ::listen(m_listener, 1) != 0) {
        std::cerr << "cannot listen on " << socketPath << ": " << std::strerror(errno) << '\n';
        std::exit(1);
      }
      m_thread = std::thread([this] { serve(); });
    }

    FakeService(const FakeService&) = delete;
    FakeService& operator=(const FakeService&) = delete;

    ~FakeService() {
      m_thread.join();
      ::close(m_listener);
    }

    [[nodiscard]] const std::string& request() const { return m_request; }

  private:
    void serve() {
      const int client = ::accept(m_listener, nullptr, nullptr);
      if (client < 0) {
        return;
      }
      char byte = 0;
      while (::recv(client, &byte, 1, 0) == 1 && byte != '\0') {
        m_request.push_back(byte);
      }
      for (const auto& reply : m_replies) {
        ::send(client, reply.c_str(), reply.size() + 1, MSG_NOSIGNAL);
      }
      ::close(client);
    }

    int m_listener = -1;
    std::vector<std::string> m_replies;
    std::string m_request;
    std::thread m_thread;
  };

  std::string recordReply(std::string_view userName, std::string_view disposition, bool continues) {
    nlohmann::json record = {{"userName", userName}};
    if (!disposition.empty()) {
      record["disposition"] = disposition;
    }
    nlohmann::json reply = {{"parameters", {{"record", record}, {"incomplete", false}}}};
    if (continues) {
      reply["continues"] = true;
    }
    return reply.dump();
  }

  // Unblocks a FakeService that listUserdbUserNames must not have queried.
  void poke(const std::filesystem::path& socketPath) {
    const int fd = ::socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    sockaddr_un address{};
    address.sun_family = AF_UNIX;
    std::strncpy(address.sun_path, socketPath.c_str(), sizeof(address.sun_path) - 1);
    ::connect(fd, reinterpret_cast<const sockaddr*>(&address), sizeof(address));
    ::close(fd);
  }

  void testParse() {
    const auto regular = accounts::parseUserdbReply(recordReply("alice", "regular", true));
    expect(regular.has_value() && regular->userName == "alice" && regular->continues, "regular record");

    const auto noDisposition = accounts::parseUserdbReply(recordReply("bob", "", false));
    expect(
        noDisposition.has_value() && noDisposition->userName == "bob" && !noDisposition->continues,
        "record without disposition"
    );

    const auto system = accounts::parseUserdbReply(recordReply("daemon", "system", true));
    expect(system.has_value() && !system->userName.has_value() && system->continues, "system record is skipped");

    const auto error = accounts::parseUserdbReply(R"({"error":"io.systemd.UserDatabase.NoRecordFound"})");
    expect(!error.has_value(), "error reply");

    expect(!accounts::parseUserdbReply("{not json").has_value(), "malformed reply");

    const auto empty = accounts::parseUserdbReply(R"({"parameters":{}})");
    expect(empty.has_value() && !empty->userName.has_value(), "reply without record");
  }

  void testListing() {
    char templ[] = "/tmp/userdb-test-XXXXXX";
    const char* dir = ::mkdtemp(templ);
    if (dir == nullptr) {
      std::cerr << "mkdtemp: " << std::strerror(errno) << '\n';
      std::exit(1);
    }
    const std::filesystem::path directory(dir);

    std::vector<std::string> names;
    std::string homeRequest;
    std::string dynamicRequest;
    {
      FakeService home(
          directory / "io.systemd.Home",
          {recordReply("alice", "regular", true), recordReply("carol", "intrinsic", true),
           recordReply("dave", "regular", false)}
      );
      FakeService dynamicUser(
          directory / "io.systemd.DynamicUser", {R"({"error":"io.systemd.UserDatabase.NoRecordFound"})"}
      );
      FakeService multiplexer(directory / "io.systemd.Multiplexer", {recordReply("multiplexed", "regular", false)});
      FakeService nss(directory / "io.systemd.NameServiceSwitch", {recordReply("nss", "regular", false)});

      names = accounts::listUserdbUserNames(directory);

      poke(directory / "io.systemd.Multiplexer");
      poke(directory / "io.systemd.NameServiceSwitch");
      expect(multiplexer.request().empty(), "multiplexer is not queried");
      expect(nss.request().empty(), "NSS bridge is not queried");
      homeRequest = home.request();
      dynamicRequest = dynamicUser.request();
    }

    expect(names == std::vector<std::string>{"alice", "dave"}, "regular users from io.systemd.Home");

    const auto request = nlohmann::json::parse(homeRequest, nullptr, false);
    expect(
        !request.is_discarded()
            && request.value("method", "") == "io.systemd.UserDatabase.GetUserRecord"
            && request.value("more", false)
            && request["parameters"].value("service", "") == "io.systemd.Home",
        "GetUserRecord request names the service"
    );
    expect(dynamicRequest.find("io.systemd.DynamicUser") != std::string::npos, "every service is queried");

    expect(accounts::listUserdbUserNames(directory / "missing").empty(), "missing directory");

    std::filesystem::remove_all(directory);
  }

} // namespace

int main() {
  testParse();
  testListing();
  return g_ok ? 0 : 1;
}
