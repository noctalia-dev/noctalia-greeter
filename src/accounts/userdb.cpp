#include "accounts/userdb.h"

#include <algorithm>
#include <cerrno>
#include <cstddef>
#include <cstring>
#include <nlohmann/json.hpp>
#include <string>
#include <sys/socket.h>
#include <sys/time.h>
#include <sys/un.h>
#include <system_error>
#include <unistd.h>
#include <vector>

namespace accounts {

  namespace {

    using json = nlohmann::json;

    constexpr std::string_view kMultiplexerService = "io.systemd.Multiplexer";
    constexpr std::string_view kNameServiceSwitchService = "io.systemd.NameServiceSwitch";
    // Upper bound for one Varlink message; user records are a few KiB.
    constexpr std::size_t kMaxMessageSize = 4 * 1024 * 1024;
    // The list is loaded before the first frame: a stuck service must not hold
    // the login screen for long.
    constexpr time_t kSocketTimeoutSeconds = 2;

    class FileDescriptor {
    public:
      explicit FileDescriptor(int fd) : m_fd(fd) {}
      FileDescriptor(const FileDescriptor&) = delete;
      FileDescriptor& operator=(const FileDescriptor&) = delete;
      ~FileDescriptor() {
        if (m_fd >= 0) {
          ::close(m_fd);
        }
      }

      [[nodiscard]] int get() const { return m_fd; }

    private:
      int m_fd;
    };

    [[nodiscard]] bool sendAll(int fd, std::string_view data) {
      while (!data.empty()) {
        const ssize_t written = ::send(fd, data.data(), data.size(), MSG_NOSIGNAL);
        if (written < 0) {
          if (errno == EINTR) {
            continue;
          }
          return false;
        }
        data.remove_prefix(static_cast<std::size_t>(written));
      }
      return true;
    }

    void
    queryService(const std::filesystem::path& socketPath, const std::string& service, std::vector<std::string>& names) {
      sockaddr_un address{};
      address.sun_family = AF_UNIX;
      const std::string pathString = socketPath.string();
      if (pathString.size() >= sizeof(address.sun_path)) {
        return;
      }
      std::memcpy(address.sun_path, pathString.c_str(), pathString.size() + 1);

      const FileDescriptor socket(::socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0));
      if (socket.get() < 0) {
        return;
      }
      const timeval timeout{.tv_sec = kSocketTimeoutSeconds, .tv_usec = 0};
      ::setsockopt(socket.get(), SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));
      ::setsockopt(socket.get(), SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof(timeout));
      if (::connect(socket.get(), reinterpret_cast<const sockaddr*>(&address), sizeof(address)) != 0) {
        return;
      }

      const json request = {
          {"method", "io.systemd.UserDatabase.GetUserRecord"},
          {"parameters", {{"service", service}}},
          {"more", true},
      };
      std::string payload = request.dump();
      payload.push_back('\0');
      if (!sendAll(socket.get(), payload)) {
        return;
      }

      std::string buffer;
      char chunk[16384];
      while (true) {
        const auto terminator = buffer.find('\0');
        if (terminator != std::string::npos) {
          const auto reply = parseUserdbReply(std::string_view(buffer).substr(0, terminator));
          buffer.erase(0, terminator + 1);
          if (!reply.has_value()) {
            return;
          }
          if (reply->userName.has_value()) {
            names.push_back(*reply->userName);
          }
          if (!reply->continues) {
            return;
          }
          continue;
        }
        if (buffer.size() > kMaxMessageSize) {
          return;
        }

        const ssize_t received = ::recv(socket.get(), chunk, sizeof(chunk), 0);
        if (received < 0 && errno == EINTR) {
          continue;
        }
        if (received <= 0) {
          return;
        }
        buffer.append(chunk, static_cast<std::size_t>(received));
      }
    }

  } // namespace

  std::optional<UserdbReply> parseUserdbReply(std::string_view message) {
    const json reply = json::parse(message, nullptr, false);
    if (reply.is_discarded() || !reply.is_object() || reply.contains("error")) {
      return std::nullopt;
    }

    UserdbReply result;
    const auto continues = reply.find("continues");
    result.continues = continues != reply.end() && continues->is_boolean() && continues->get<bool>();

    const auto parameters = reply.find("parameters");
    if (parameters == reply.end() || !parameters->is_object()) {
      return result;
    }
    const auto record = parameters->find("record");
    if (record == parameters->end() || !record->is_object()) {
      return result;
    }
    const auto userName = record->find("userName");
    if (userName == record->end() || !userName->is_string() || userName->get_ref<const std::string&>().empty()) {
      return result;
    }
    const auto disposition = record->find("disposition");
    if (disposition != record->end()
        && (!disposition->is_string() || disposition->get_ref<const std::string&>() != "regular")) {
      return result;
    }
    result.userName = userName->get<std::string>();
    return result;
  }

  std::vector<std::string> listUserdbUserNames(const std::filesystem::path& directory) {
    std::vector<std::string> services;
    std::error_code error;
    for (std::filesystem::directory_iterator it(directory, error), end; !error && it != end; it.increment(error)) {
      const std::string service = it->path().filename().string();
      if (service == kMultiplexerService || service == kNameServiceSwitchService) {
        continue;
      }
      services.push_back(service);
    }
    std::sort(services.begin(), services.end());

    std::vector<std::string> names;
    for (const auto& service : services) {
      queryService(directory / service, service, names);
    }
    return names;
  }

} // namespace accounts
