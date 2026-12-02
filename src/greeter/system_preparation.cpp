#include "greeter/system_preparation.h"

#include "greeter/state_paths.h"

#include <array>
#include <cctype>
#include <cerrno>
#include <fcntl.h>
#include <grp.h>
#include <optional>
#include <pwd.h>
#include <string_view>
#include <sys/stat.h>
#include <sys/wait.h>
#include <toml++/toml.hpp>
#include <unistd.h>
#include <utility>

namespace greeter {
  namespace {
    constexpr mode_t kDirectoryMode = 0750;
    constexpr mode_t kFileMode = 0644;
    constexpr mode_t kOtherWrite = S_IWGRP | S_IWOTH;

    class Fd {
    public:
      explicit Fd(int fd = -1) : m_fd(fd) {}
      ~Fd() {
        if (m_fd >= 0)
          ::close(m_fd);
      }
      Fd(const Fd&) = delete;
      Fd& operator=(const Fd&) = delete;
      Fd(Fd&& other) noexcept : m_fd(std::exchange(other.m_fd, -1)) {}
      Fd& operator=(Fd&& other) noexcept {
        if (this == &other)
          return *this;
        if (m_fd >= 0)
          ::close(m_fd);
        m_fd = std::exchange(other.m_fd, -1);
        return *this;
      }
      int get() const { return m_fd; }

    private:
      int m_fd;
    };

    bool fail(std::string& error, const std::string& message, const std::filesystem::path& path) {
      error = message + ": '" + path.string() + "'";
      return false;
    }

    bool absolutePath(const std::filesystem::path& path, std::string& error) {
      if (!path.is_absolute() || path == path.root_path() || path.filename().empty())
        return fail(error, "expected an absolute non-root path", path);
      for (const auto& part : path)
        if (part == ".." || part == ".")
          return fail(error, "path must not contain . or .. components", path);
      return true;
    }

    bool trustedChain(const std::filesystem::path& path, bool directory, std::string& error, int depth = 0) {
      if (depth > 40)
        return fail(error, "too many installation symlinks", path);
      std::filesystem::path current = path.root_path();
      for (const auto& part : path.relative_path()) {
        current /= part;
        struct stat link{}, target{};
        if (::lstat(current.c_str(), &link) != 0 || ::stat(current.c_str(), &target) != 0)
          return fail(error, "missing or inaccessible installation path", current);
        const bool isDirectory = current != path || directory;
        const bool stickyParent = isDirectory && (target.st_mode & S_ISVTX) != 0;
        if (link.st_uid != 0 || target.st_uid != 0 || (!stickyParent && (target.st_mode & kOtherWrite) != 0))
          return fail(error, "installation path must be root-owned and protected from other writers", current);
        if (isDirectory ? !S_ISDIR(target.st_mode) : !S_ISREG(target.st_mode))
          return fail(error, "unexpected installation file type", current);
        if (S_ISLNK(link.st_mode)) {
          std::error_code ec;
          auto destination = std::filesystem::read_symlink(current, ec);
          if (ec)
            return fail(error, "cannot read installation symlink", current);
          if (destination.is_relative())
            destination = current.parent_path() / destination;
          // Check every redirection, including paths hidden by canonicalization.
          if (!trustedChain(destination, isDirectory, error, depth + 1))
            return false;
        }
      }
      return true;
    }

    // Only the final state directory may belong to the greeter. Parents remain root-controlled.
    Fd stateParent(const std::filesystem::path& path, std::string& error) {
      Fd parent(::open("/", O_RDONLY | O_DIRECTORY | O_CLOEXEC));
      std::filesystem::path current = "/";
      for (const auto& part : path.parent_path().relative_path()) {
        current /= part;
        const bool created = ::mkdirat(parent.get(), part.c_str(), 0755) == 0;
        if (!created && errno != EEXIST) {
          fail(error, "cannot create state parent", current);
          return Fd{};
        }
        if (!checkRootControlledPath(current, true, error))
          return Fd{};
        Fd next(::openat(parent.get(), part.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC));
        if (next.get() < 0) {
          fail(error, "cannot open state parent", current);
          return Fd{};
        }
        if (created && ::fchmod(next.get(), 0755) != 0) {
          fail(error, "cannot initialize new state parent", current);
          return Fd{};
        }
        parent = std::move(next);
      }
      return parent;
    }

    bool existingStateFile(
        int directoryFd, const char* name, GreeterAccountOwnership account, bool& missing,
        const std::filesystem::path& path, std::string& error
    ) {
      struct stat state{};
      if (::fstatat(directoryFd, name, &state, AT_SYMLINK_NOFOLLOW) != 0) {
        if (errno == ENOENT) {
          missing = true;
          return true;
        }
        return fail(error, "cannot inspect state file", path);
      }
      if (S_ISLNK(state.st_mode)) {
        // Never unlink or change a declarative target, including dangling links.
        if (::fstatat(directoryFd, name, &state, 0) != 0
            || !S_ISREG(state.st_mode)
            || state.st_uid != 0
            || (state.st_mode & kOtherWrite) != 0)
          return fail(error, "state symlink must point to a root-controlled regular file", path);
        std::error_code ec;
        // State belongs to the greeter, so its link may be relative to that directory.
        // Only inspect the resolved root-controlled target; never write through the link.
        const auto target = std::filesystem::canonical(path, ec);
        if (ec)
          return fail(error, "cannot resolve declarative state symlink", path);
        return checkRootControlledPath(target, false, error);
      }
      const bool administratorConfig = std::string_view(name) == appearance::kGreeterTomlFileName && state.st_uid == 0;
      if (!S_ISREG(state.st_mode)
          || (state.st_mode & kOtherWrite) != 0
          || (!administratorConfig && (state.st_uid != account.uid || state.st_gid != account.gid)))
        return fail(error, "state file ownership/type/permissions conflict; migrate it explicitly", path);
      return true;
    }

    bool safePamName(const std::string& name) {
      return !name.empty()
          && name != "."
          && name != ".."
          && name.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_.-")
          == std::string::npos;
    }

    std::string shellQuote(const std::string& value) {
      std::string quoted = "'";
      for (char c : value)
        quoted += c == '\'' ? "'\\''" : std::string(1, c);
      return quoted + "'";
    }

    bool sessionCommand(const std::string& command, const std::filesystem::path& session) {
      const auto startsWith = [&](const std::string& word) {
        return command.starts_with(word)
            && (command.size() == word.size() || std::isspace(static_cast<unsigned char>(command[word.size()])) != 0);
      };
      const auto path = session.string();
      const bool plainPath = path.find_first_of(" \t\r\n'\"`$\\;|&()<>{}*?![]~") == std::string::npos;
      return startsWith(shellQuote(path)) || (plainPath && startsWith(path));
    }
  } // namespace

  bool checkRootControlledPath(const std::filesystem::path& path, bool directory, std::string& errorOut) {
    if (!absolutePath(path, errorOut) || !trustedChain(path, directory, errorOut))
      return false;
    std::error_code ec;
    const auto resolved = std::filesystem::canonical(path, ec);
    if (ec)
      return fail(errorOut, "cannot resolve installation path", path);
    return trustedChain(resolved, directory, errorOut);
  }

  bool checkGreeterAccess(
      const std::string& user, GreeterAccountOwnership account,
      const std::vector<GreeterAccessRequirement>& requirements, std::string& errorOut
  ) {
    if (requirements.size() >= 250) {
      errorOut = "too many access checks";
      return false;
    }
    int count = 16;
    std::vector<gid_t> groups(static_cast<std::size_t>(count));
    if (::getgrouplist(user.c_str(), account.gid, groups.data(), &count) < 0) {
      if (count <= 0 || count > 65536) {
        errorOut = "cannot resolve supplementary groups";
        return false;
      }
      groups.resize(static_cast<std::size_t>(count));
      if (::getgrouplist(user.c_str(), account.gid, groups.data(), &count) < 0) {
        errorOut = "cannot resolve supplementary groups";
        return false;
      }
    }
    const pid_t child = ::fork();
    if (child < 0) {
      errorOut = "cannot fork greeter access check";
      return false;
    }
    if (child == 0) {
      const bool alreadyRoot = account.uid == 0 && ::getuid() == 0 && ::getgid() == account.gid;
      if (!alreadyRoot
          && (::setgroups(static_cast<std::size_t>(count), groups.data()) != 0
              || ::setresgid(account.gid, account.gid, account.gid) != 0
              || ::setresuid(account.uid, account.uid, account.uid) != 0))
        ::_exit(250);
      for (std::size_t i = 0; i < requirements.size(); ++i)
        if (::access(requirements[i].path.c_str(), requirements[i].mode) != 0)
          ::_exit(static_cast<int>(i + 1));
      ::_exit(0);
    }
    int status = 0;
    while (::waitpid(child, &status, 0) < 0) {
      if (errno != EINTR) {
        errorOut = "cannot wait for greeter access check";
        return false;
      }
    }
    if (!WIFEXITED(status) || WEXITSTATUS(status) == 250) {
      errorOut = "cannot check access as greeter account '" + user + "'";
      return false;
    }
    const auto result = static_cast<std::size_t>(WEXITSTATUS(status));
    if (result != 0)
      return fail(errorOut, "greeter account '" + user + "' cannot access", requirements[result - 1].path);
    return true;
  }

  bool ensureGreeterState(
      const std::filesystem::path& directory, const std::string& user, GreeterAccountOwnership account,
      std::string& errorOut
  ) {
    if (::geteuid() != 0) {
      errorOut = "state preparation requires root";
      return false;
    }
    if (!absolutePath(directory, errorOut))
      return false;
    const Fd parent = stateParent(directory, errorOut);
    if (parent.get() < 0)
      return false;
    const bool created = ::mkdirat(parent.get(), directory.filename().c_str(), kDirectoryMode) == 0;
    if (!created && errno != EEXIST)
      return fail(errorOut, "cannot create state directory", directory);
    const Fd state(
        ::openat(parent.get(), directory.filename().c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW)
    );
    if (state.get() < 0)
      return fail(errorOut, "state must be a real directory, not a symlink", directory);
    if (created && (::fchown(state.get(), account.uid, account.gid) != 0 || ::fchmod(state.get(), kDirectoryMode) != 0))
      return fail(errorOut, "cannot initialize new state directory", directory);
    struct stat info{};
    if (::fstat(state.get(), &info) != 0
        || info.st_uid != account.uid
        || info.st_gid != account.gid
        || (info.st_mode & kOtherWrite) != 0
        || (info.st_mode & S_IRWXU) != S_IRWXU)
      return fail(errorOut, "state directory ownership/permissions conflict; migrate it explicitly", directory);
    constexpr std::array names{appearance::kGreeterTomlFileName, appearance::kSyncTomlFileName};
    std::array<bool, names.size()> missing{};
    std::vector<GreeterAccessRequirement> access{{directory, R_OK | W_OK | X_OK}};
    for (std::size_t i = 0; i < names.size(); ++i) {
      if (!existingStateFile(state.get(), names[i], account, missing[i], directory / names[i], errorOut))
        return false;
      if (!missing[i])
        access.push_back({directory / names[i], R_OK});
    }
    if (!checkGreeterAccess(user, account, access, errorOut))
      return false;
    // The runtime migration uses absence of sync.toml as its initialization marker.
    // Leave it absent for existing/legacy installations instead of shadowing old preferences.
    struct stat legacy{};
    const bool deferSync = !missing[0]
        || ::fstatat(state.get(), "state.toml", &legacy, AT_SYMLINK_NOFOLLOW) == 0
        || ::fstatat(state.get(), "appearance.json", &legacy, AT_SYMLINK_NOFOLLOW) == 0;
    for (std::size_t i = 0; i < names.size(); ++i) {
      if (!missing[i] || (i == 1 && deferSync))
        continue;
      // An empty TOML document means defaults. Never open an existing entry for writing.
      const Fd file(::openat(state.get(), names[i], O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600));
      if (file.get() < 0)
        return fail(errorOut, "cannot exclusively create missing state file; retry preparation", directory / names[i]);
      if (::fchown(file.get(), account.uid, account.gid) != 0 || ::fchmod(file.get(), kFileMode) != 0)
        return fail(errorOut, "cannot initialize new state file", directory / names[i]);
    }
    return true;
  }

  bool prepareGreeterDeployment(const GreeterPreparationOptions& options, std::string& errorOut) {
    if (::geteuid() != 0) {
      errorOut = "deployment preparation requires root";
      return false;
    }
    if (!checkRootControlledPath(options.config, false, errorOut))
      return false;
    toml::table config;
    try {
      config = toml::parse_file(options.config.string());
    } catch (const toml::parse_error& error) {
      errorOut = "invalid greetd configuration: " + std::string(error.description());
      return false;
    }
    const auto user = config["default_session"]["user"].value<std::string>();
    if (!user || user->empty() || user->find('\0') != std::string::npos) {
      errorOut = "selected greetd config must set default_session.user";
      return false;
    }
    if (!options.accountOverride.empty() && options.accountOverride != *user) {
      errorOut = "GREETER_USER conflicts with selected default_session.user";
      return false;
    }
    const auto* entry = ::getpwnam(user->c_str());
    if (!entry) {
      errorOut = "missing greeter account '" + *user + "'; provision it through the package/platform";
      return false;
    }
    const GreeterAccountOwnership account{entry->pw_uid, entry->pw_gid};
    if (account.uid == 0) {
      errorOut = "default_session.user must not resolve to UID 0";
      return false;
    }
    const auto* group = ::getgrnam(options.expectedGroup.c_str());
    if (!group || group->gr_gid != account.gid) {
      errorOut = "expected group must match the greeter account's actual primary GID";
      return false;
    }
    const auto vt = config["terminal"]["vt"].value<int>();
    if (!vt || *vt < 1 || *vt > 63 || *vt != options.expectedVt) {
      errorOut = "terminal.vt must match the service's expected VT (1..63)";
      return false;
    }
    const auto command = config["default_session"]["command"].value<std::string>();
    // The managed profile runs the installed wrapper directly. No shell is executed by preflight.
    if (!command || !sessionCommand(*command, options.session)) {
      errorOut = "default_session.command must be the installed noctalia-greeter-session path";
      return false;
    }
    if (!checkRootControlledPath(options.greetd, false, errorOut))
      return false;
    if (::access(options.greetd.c_str(), X_OK) != 0)
      return fail(errorOut, "greetd is not executable", options.greetd);
    for (const auto& role : std::array{std::pair{"general", "service"}, std::pair{"default_session", "service"}}) {
      const auto service = config[role.first][role.second].value<std::string>();
      if (!service || !safePamName(*service)) {
        errorOut = std::string("selected config must set a valid ") + role.first + ".service PAM name";
        return false;
      }
      bool found = false;
      for (const auto& directory : options.pamDirectories) {
        std::error_code ec;
        if (!std::filesystem::exists(directory / *service, ec))
          continue;
        if (!checkRootControlledPath(directory / *service, false, errorOut))
          return false;
        found = true;
        break;
      }
      if (!found) {
        errorOut = "missing PAM service '" + *service + "'; install the platform's greetd PAM integration";
        return false;
      }
    }
    std::vector<GreeterAccessRequirement> access;
    for (const auto& executable : {options.session, options.greeter, options.compositor}) {
      if (!checkRootControlledPath(executable, false, errorOut))
        return false;
      access.push_back({executable, R_OK | X_OK});
    }
    for (const auto* asset : {"noctalia.svg", "library/fonts/noctalia-tabler.ttf", "library/fonts/tabler.json"}) {
      const auto path = options.assets / asset;
      if (!checkRootControlledPath(path, false, errorOut))
        return false;
      access.push_back({path, R_OK});
    }
    if (!checkGreeterAccess(*user, account, access, errorOut))
      return false;
    return ensureGreeterState(options.state, *user, account, errorOut);
  }
} // namespace greeter
