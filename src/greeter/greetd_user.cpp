#include "greeter/greetd_user.h"

#include "core/log.h"
#include "greeter/appearance_sync.h"
#include "greeter/system_preparation.h"

#include <cctype>
#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <optional>
#include <pwd.h>
#include <string>
#include <string_view>
#include <sys/stat.h>
#include <toml++/toml.hpp>
#include <vector>

namespace {

  constexpr Logger kLog("greetd-user");

  [[nodiscard]] std::string trim(std::string_view value) {
    std::size_t begin = 0;
    while (begin < value.size() && std::isspace(static_cast<unsigned char>(value[begin])) != 0) {
      ++begin;
    }
    std::size_t end = value.size();
    while (end > begin && std::isspace(static_cast<unsigned char>(value[end - 1])) != 0) {
      --end;
    }
    return std::string(value.substr(begin, end - begin));
  }

  [[nodiscard]] std::string stripComment(std::string_view line) {
    const std::size_t hash = line.find('#');
    if (hash != std::string_view::npos) {
      line = line.substr(0, hash);
    }
    return trim(line);
  }

  [[nodiscard]] std::optional<std::string> unquoteTomlValue(std::string_view raw) {
    const std::string value = trim(raw);
    if (value.size() >= 2) {
      const char quote = value.front();
      if ((quote == '"' || quote == '\'') && value.back() == quote) {
        return value.substr(1, value.size() - 2);
      }
    }
    if (!value.empty()) {
      return value;
    }
    return std::nullopt;
  }

  [[nodiscard]] bool containsNoctaliaGreeter(std::string_view command) {
    return command.find("noctalia-greeter") != std::string_view::npos;
  }

  struct GreetdSessionScan {
    std::optional<std::string> defaultSessionUser;
    std::optional<std::string> noctaliaSessionUser;
  };

  [[nodiscard]] std::optional<GreetdSessionScan> scanGreetdConfig(const std::filesystem::path& path) {
    std::ifstream in(path);
    if (!in.is_open()) {
      return std::nullopt;
    }

    GreetdSessionScan result;
    std::string currentSection;
    bool sectionHasNoctaliaCommand = false;
    std::optional<std::string> sectionUser;

    const auto flushSection = [&]() {
      if (sectionHasNoctaliaCommand && sectionUser.has_value()) {
        result.noctaliaSessionUser = sectionUser;
      }
      if (currentSection == "default_session" && sectionUser.has_value()) {
        result.defaultSessionUser = sectionUser;
      }
      sectionHasNoctaliaCommand = false;
      sectionUser.reset();
    };

    std::string line;
    while (std::getline(in, line)) {
      line = stripComment(line);
      if (line.empty()) {
        continue;
      }

      if (line.front() == '[' && line.back() == ']') {
        flushSection();
        currentSection = trim(line.substr(1, line.size() - 2));
        continue;
      }

      const std::size_t eq = line.find('=');
      if (eq == std::string::npos) {
        continue;
      }

      const std::string key = trim(line.substr(0, eq));
      const auto value = unquoteTomlValue(line.substr(eq + 1));
      if (!value.has_value() || value->empty()) {
        continue;
      }

      if (key == "user") {
        sectionUser = value;
      } else if (key == "command" && containsNoctaliaGreeter(*value)) {
        sectionHasNoctaliaCommand = true;
      }
    }

    flushSection();
    return result;
  }

  [[nodiscard]] std::optional<std::string> readGreetdConfigGreeterUser(const std::filesystem::path& path) {
    const auto scan = scanGreetdConfig(path);
    if (!scan.has_value()) {
      return std::nullopt;
    }
    if (scan->noctaliaSessionUser.has_value()) {
      return scan->noctaliaSessionUser;
    }
    return scan->defaultSessionUser;
  }

  [[nodiscard]] std::vector<std::filesystem::path> greetdConfigPaths() {
    std::vector<std::filesystem::path> paths;
    if (const char* env = std::getenv("GREETD_CONFIG"); env != nullptr && env[0] != '\0') {
      paths.emplace_back(env);
    }
    paths.emplace_back("/etc/greetd/config.toml");
    return paths;
  }

  [[nodiscard]] bool accountExists(std::string_view name) { return ::getpwnam(std::string(name).c_str()) != nullptr; }

  [[nodiscard]] std::optional<std::string> accountNameFromDataDirOwner(const std::filesystem::path& dataDir) {
    std::error_code ec;
    if (!std::filesystem::exists(dataDir, ec) || ec) {
      return std::nullopt;
    }

    struct stat st{};
    if (::stat(dataDir.c_str(), &st) != 0 || st.st_uid == 0) {
      return std::nullopt;
    }

    struct passwd* pw = ::getpwuid(st.st_uid);
    if (pw == nullptr || pw->pw_name == nullptr || pw->pw_name[0] == '\0') {
      return std::nullopt;
    }
    return std::string(pw->pw_name);
  }

} // namespace

namespace greeter {

  std::optional<std::string>
  resolveManagedGreeterAccountName(const std::filesystem::path& config, std::string& errorOut) {
    if (!checkRootControlledPath(config, false, errorOut))
      return std::nullopt;
    try {
      const auto table = toml::parse_file(config.string());
      const auto user = table["default_session"]["user"].value<std::string>();
      if (!user || user->empty() || user->find('\0') != std::string::npos) {
        errorOut = "managed greetd config must set default_session.user";
        return std::nullopt;
      }
      const auto* account = ::getpwnam(user->c_str());
      if (!account || account->pw_uid == 0) {
        errorOut = "managed greeter account must exist and must not have UID 0";
        return std::nullopt;
      }
      return user;
    } catch (const toml::parse_error& error) {
      errorOut = "invalid managed greetd config: " + std::string(error.description());
      return std::nullopt;
    }
  }

  std::optional<std::string> resolveGreeterAccountName() {
    if (std::string_view(appearance::kDeploymentGreetdConfig).size() != 0) {
      const auto config = appearance::kDeploymentGreetdConfig;
      if (const char* overrideConfig = std::getenv("GREETD_CONFIG");
          overrideConfig && overrideConfig[0] && std::string_view(overrideConfig) != config) {
        kLog.error(
            "GREETD_CONFIG conflicts with the package-selected deployment config '{}': {}", config, overrideConfig
        );
        return std::nullopt;
      }
      std::string error;
      const auto user = resolveManagedGreeterAccountName(config, error);
      if (!user) {
        kLog.error("{}", error);
        return std::nullopt;
      }
      if (const char* overrideUser = std::getenv(kGreeterUserEnv);
          overrideUser && overrideUser[0] && std::string_view(overrideUser) != *user) {
        kLog.error("GREETER_USER conflicts with managed default_session.user");
        return std::nullopt;
      }
      return user;
    }
    if (const char* env = std::getenv(kGreeterUserEnv); env != nullptr && env[0] != '\0') {
      kLog.debug("greeter account from {}: {}", kGreeterUserEnv, env);
      return std::string(env);
    }

    if (const auto fromOwner = accountNameFromDataDirOwner(appearance::syncedDataDirectory())) {
      kLog.debug("greeter account from state dir owner: {}", *fromOwner);
      return fromOwner;
    }

    for (const auto& path : greetdConfigPaths()) {
      if (const auto fromGreetd = readGreetdConfigGreeterUser(path)) {
        kLog.debug("greeter account from greetd config '{}': {}", path.string(), *fromGreetd);
        return fromGreetd;
      }
    }

    static constexpr const char* kFallbackUsers[] = {kDefaultGreeterUser, "greetd"};
    for (const char* candidate : kFallbackUsers) {
      if (accountExists(candidate)) {
        kLog.debug("greeter account from fallback: {}", candidate);
        return std::string(candidate);
      }
    }

    return std::nullopt;
  }

  std::optional<GreeterAccountOwnership>
  resolveDataDirOwnership(const std::filesystem::path& dataDir, std::string& errorOut) {
    errorOut.clear();
    if (std::string_view(appearance::kDeploymentGreetdConfig).size() != 0) {
      const auto name = resolveGreeterAccountName();
      const auto* account = name ? ::getpwnam(name->c_str()) : nullptr;
      if (!account) {
        errorOut = "cannot resolve the managed greeter account";
        return std::nullopt;
      }
      const GreeterAccountOwnership owner{account->pw_uid, account->pw_gid};
      struct stat state{};
      if (::lstat(dataDir.c_str(), &state) == 0) {
        if (!S_ISDIR(state.st_mode) || state.st_uid != owner.uid || state.st_gid != owner.gid) {
          errorOut = "state ownership conflicts with the managed greeter account; migrate it explicitly";
          return std::nullopt;
        }
      } else if (errno != ENOENT) {
        errorOut = "cannot inspect managed state ownership";
        return std::nullopt;
      }
      return owner;
    }
    std::error_code ec;
    if (std::filesystem::exists(dataDir, ec) && !ec) {
      struct stat st{};
      if (::stat(dataDir.c_str(), &st) == 0 && st.st_uid != 0) {
        return GreeterAccountOwnership{st.st_uid, st.st_gid};
      }
    }

    const auto account = resolveGreeterAccountName();
    if (!account.has_value()) {
      errorOut = "could not resolve greeter account for synced data ownership";
      return std::nullopt;
    }

    struct passwd* pw = ::getpwnam(account->c_str());
    if (pw == nullptr) {
      errorOut = "account '" + *account + "' does not exist";
      return std::nullopt;
    }
    return GreeterAccountOwnership{pw->pw_uid, pw->pw_gid};
  }

} // namespace greeter
