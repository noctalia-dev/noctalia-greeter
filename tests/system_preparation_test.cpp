#include "greeter/system_preparation.h"

#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <grp.h>
#include <pwd.h>
#include <stdexcept>
#include <string_view>
#include <sys/stat.h>
#include <unistd.h>

namespace {
  void require(bool condition, const std::string& message) {
    if (!condition)
      throw std::runtime_error(message);
  }

  struct stat metadata(const std::filesystem::path& path) {
    struct stat value{};
    require(::lstat(path.c_str(), &value) == 0, "cannot stat fixture");
    return value;
  }

  void unchanged(const std::filesystem::path& path, const struct stat& before) {
    const auto after = metadata(path);
    require(
        before.st_ino == after.st_ino
            && before.st_mode == after.st_mode
            && before.st_uid == after.st_uid
            && before.st_gid == after.st_gid
            && before.st_size == after.st_size
            && before.st_mtim.tv_sec == after.st_mtim.tv_sec
            && before.st_mtim.tv_nsec == after.st_mtim.tv_nsec
            && before.st_ctim.tv_sec == after.st_ctim.tv_sec
            && before.st_ctim.tv_nsec == after.st_ctim.tv_nsec,
        "preparation changed existing entry: " + path.string()
    );
  }

  class Fixture {
  public:
    Fixture() {
      const auto* user = ::getpwnam("nobody");
      require(user && user->pw_uid != 0, "fixture requires a non-root nobody account");
      account = {user->pw_uid, user->pw_gid};
      const auto* group = ::getgrgid(account.gid);
      require(group != nullptr, "fixture requires the account's primary group");
      options.expectedGroup = group->gr_name;
      char pattern[] = "/tmp/noctalia-preparation-XXXXXX";
      const auto* created = ::mkdtemp(pattern);
      require(created != nullptr, "cannot create fixture");
      root = created;
      require(::chmod(root.c_str(), 0755) == 0, "cannot chmod fixture");
      options.config = root / "greetd.toml";
      options.state = root / "state";
      options.session = root / "noctalia-greeter-session";
      options.greeter = root / "noctalia-greeter";
      options.compositor = root / "noctalia-greeter-compositor";
      options.greetd = root / "greetd";
      options.assets = root / "assets";
      options.pamDirectories = {root / "pam.d", root / "vendor-pam.d"};
      options.expectedVt = 7;
      for (const auto& executable : {options.session, options.greeter, options.compositor, options.greetd})
        write(executable, "#!/bin/sh\nexit 99\n", 0755);
      for (const auto* asset : {"noctalia.svg", "library/fonts/noctalia-tabler.ttf", "library/fonts/tabler.json"})
        write(options.assets / asset, "fixture\n");
      write(root / "pam.d/greetd", "auth include platform-auth\n");
      write(root / "vendor-pam.d/greetd-greeter", "session include platform-session\n");
      config();
    }
    ~Fixture() {
      std::error_code ec;
      std::filesystem::remove_all(root, ec);
    }
    Fixture(const Fixture&) = delete;
    Fixture& operator=(const Fixture&) = delete;

    static void write(const std::filesystem::path& path, std::string_view content, mode_t mode = 0644) {
      std::filesystem::create_directories(path.parent_path());
      std::ofstream out(path);
      out << content;
      out.close();
      require(!out.fail() && ::chmod(path.c_str(), mode) == 0, "cannot write fixture");
    }
    void config(std::string_view user = "nobody", int vt = 7, std::string_view extra = "") {
      write(
          options.config,
          "[terminal]\nvt="
              + std::to_string(vt)
              + "\n[general]\nservice='greetd'\n[default_session]\nuser='"
              + std::string(user)
              + "'\ncommand=\"'"
              + options.session.string()
              + "'\"\nservice='greetd-greeter'\n"
              + std::string(extra)
      );
    }
    void state() {
      std::filesystem::create_directory(options.state);
      require(
          ::chown(options.state.c_str(), account.uid, account.gid) == 0 && ::chmod(options.state.c_str(), 0750) == 0,
          "cannot prepare fixture state"
      );
    }
    void ownedFile(const char* name, std::string_view content) {
      write(options.state / name, content);
      require(::chown((options.state / name).c_str(), account.uid, account.gid) == 0, "cannot chown fixture");
    }
    void prepare() {
      std::string error;
      const bool ready = greeter::prepareGreeterDeployment(options, error);
      require(ready, "preparation failed: " + error);
    }
    void rejected(std::string_view message) {
      std::string error;
      require(!greeter::prepareGreeterDeployment(options, error), "invalid deployment accepted");
      require(error.find(message) != std::string::npos, "unexpected refusal: " + error);
    }
    std::filesystem::path root;
    greeter::GreeterPreparationOptions options;
    greeter::GreeterAccountOwnership account;
  };

  void cleanAndRepeated() {
    Fixture f;
    // An autologin account is unrelated to the unprivileged greeter identity.
    f.config("nobody", 7, "\n[initial_session]\nuser='root'\ncommand='/unrelated/session'\n");
    f.prepare();
    const auto directory = metadata(f.options.state);
    require(
        directory.st_uid == f.account.uid && directory.st_gid == f.account.gid && (directory.st_mode & 07777) == 0750,
        "new state has wrong ownership/mode"
    );
    for (const auto* name : {"greeter.toml", "sync.toml"}) {
      const auto path = f.options.state / name;
      const auto file = metadata(path);
      require(
          file.st_uid == f.account.uid
              && file.st_gid == f.account.gid
              && (file.st_mode & 07777) == 0644
              && file.st_size == 0,
          "new TOML defaults have wrong metadata/content"
      );
      f.prepare();
      unchanged(path, file);
    }
    unchanged(f.options.state, directory);
  }

  void preserveExisting() {
    Fixture f;
    f.state();
    Fixture::write(f.root / "declarative.toml", "[invalid\n", 0444);
    std::filesystem::create_symlink("../declarative.toml", f.options.state / "greeter.toml");
    f.ownedFile("sync.toml", "invalid optional UI TOML\n");
    const auto target = metadata(f.root / "declarative.toml");
    const auto link = metadata(f.options.state / "greeter.toml");
    const auto sync = metadata(f.options.state / "sync.toml");
    f.prepare();
    unchanged(f.root / "declarative.toml", target);
    unchanged(f.options.state / "greeter.toml", link);
    unchanged(f.options.state / "sync.toml", sync);
    std::filesystem::remove(f.options.state / "sync.toml");
    f.prepare();
    require(!std::filesystem::exists(f.options.state / "sync.toml"), "setup shadowed runtime migration");
  }

  void deploymentFailuresWriteNothing() {
    Fixture f;
    f.config("root");
    f.rejected("UID 0");
    f.config("noctalia-test-account-does-not-exist");
    f.rejected("missing greeter account");
    f.config("nobody", 8);
    f.rejected("expected VT");
    f.config();
    f.options.accountOverride = "root";
    f.rejected("GREETER_USER conflicts");
    f.options.accountOverride.clear();
    const auto group = f.options.expectedGroup;
    f.options.expectedGroup = "noctalia-test-group-does-not-exist";
    f.rejected("primary GID");
    f.options.expectedGroup = group;
    Fixture::write(f.options.config, "[invalid\n");
    f.rejected("invalid greetd");
    f.config();
    std::filesystem::remove(f.root / "vendor-pam.d/greetd-greeter");
    f.rejected("missing PAM service");
    Fixture::write(f.root / "vendor-pam.d/greetd-greeter", "session include platform-session\n");
    require(::chmod(f.options.greeter.c_str(), 0700) == 0, "cannot chmod fixture");
    f.rejected("cannot access");
    require(!std::filesystem::exists(f.options.state), "failed preflight created state");
  }

  void stateFailuresPreserveEntries() {
    Fixture f;
    f.state();
    Fixture::write(f.options.state / "sync.toml", "belongs to another account\n");
    const auto sync = metadata(f.options.state / "sync.toml");
    f.rejected("migrate it explicitly");
    unchanged(f.options.state / "sync.toml", sync);
    require(!std::filesystem::exists(f.options.state / "greeter.toml"), "failure created another state file");
    std::filesystem::remove(f.options.state / "sync.toml");
    std::filesystem::create_symlink(f.root / "missing.toml", f.options.state / "greeter.toml");
    f.rejected("state symlink");
    require(std::filesystem::is_symlink(f.options.state / "greeter.toml"), "setup removed dangling symlink");
    std::filesystem::remove(f.options.state / "greeter.toml");
    require(::chown(f.options.state.c_str(), 0, 0) == 0, "cannot chown fixture");
    const auto directory = metadata(f.options.state);
    f.rejected("state directory ownership");
    unchanged(f.options.state, directory);
  }

  void symlinkAndLegacyCases() {
    Fixture f;
    Fixture::write(f.root / "greetd-real.toml", "");
    std::filesystem::rename(f.options.config, f.root / "greetd-real.toml");
    std::filesystem::create_symlink(f.root / "greetd-real.toml", f.options.config);
    f.prepare();
    require(std::filesystem::is_symlink(f.options.config), "replaced greetd config symlink");
    std::filesystem::remove_all(f.options.state);
    std::filesystem::create_directory(f.root / "foreign-state");
    std::filesystem::create_symlink(f.root / "foreign-state", f.options.state);
    f.rejected("real directory");
    require(std::filesystem::is_empty(f.root / "foreign-state"), "wrote through state directory symlink");
    std::filesystem::remove(f.options.state);
    f.state();
    f.ownedFile("state.toml", "[session]\nlast='old-session'\n");
    f.prepare();
    require(!std::filesystem::exists(f.options.state / "sync.toml"), "setup shadowed legacy state.toml");
  }

  void hiddenUntrustedSymlink() {
    Fixture f;
    const auto real = f.root / "real-greetd.toml";
    std::filesystem::rename(f.options.config, real);
    std::filesystem::create_directory(f.root / "untrusted");
    require(::chown((f.root / "untrusted").c_str(), f.account.uid, f.account.gid) == 0, "cannot chown fixture");
    std::filesystem::create_symlink(real, f.root / "untrusted/redirect");
    std::filesystem::create_symlink(f.root / "untrusted/redirect", f.options.config);
    f.rejected("root-owned");
    require(!std::filesystem::exists(f.options.state), "untrusted config created state");
  }

  void missingParentsAndWrapperArguments() {
    Fixture f;
    f.options.state = f.root / "new-parent/var/state";
    Fixture::write(
        f.options.config,
        "[terminal]\nvt=7\n[general]\nservice='greetd'\n[default_session]\nuser='nobody'\ncommand=\"'"
            + f.options.session.string()
            + "' -- --session niri\"\nservice='greetd-greeter'\n"
    );
    const auto previous = ::umask(0077);
    std::string error;
    const bool ready = greeter::prepareGreeterDeployment(f.options, error);
    ::umask(previous);
    require(ready, "restrictive umask blocked preparation: " + error);
    require((metadata(f.root / "new-parent").st_mode & 0777) == 0755, "new parent is inaccessible");
    require((metadata(f.options.state).st_mode & 0777) == 0750, "new state has wrong mode under restrictive umask");
  }
} // namespace

int main() {
  try {
    require(::geteuid() == 0, "run preparation tests in a private mapped user namespace");
    cleanAndRepeated();
    preserveExisting();
    deploymentFailuresWriteNothing();
    stateFailuresPreserveEntries();
    symlinkAndLegacyCases();
    hiddenUntrustedSymlink();
    missingParentsAndWrapperArguments();
    std::puts("system preparation checks passed");
    return 0;
  } catch (const std::exception& error) {
    std::fprintf(stderr, "system preparation: %s\n", error.what());
    return 1;
  }
}
