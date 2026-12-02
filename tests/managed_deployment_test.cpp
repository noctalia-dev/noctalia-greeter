#include "greeter/appearance_sync.h"
#include "greeter/greetd_user.h"
#include "greeter/greeter_config_io.h"
#include "tools/secure_appearance_sync.h"

#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <pwd.h>
#include <stdexcept>
#include <sys/mount.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

namespace {
  void require(bool condition, const std::string& message) {
    if (!condition)
      throw std::runtime_error(message);
  }
  void write(const std::filesystem::path& path, const std::string& content, uid_t uid = 0, gid_t gid = 0) {
    std::ofstream out(path);
    out << content;
    out.close();
    require(
        !out.fail() && ::chown(path.c_str(), uid, gid) == 0 && ::chmod(path.c_str(), 0644) == 0, "fixture write failed"
    );
  }
  std::string read(const std::filesystem::path& path) {
    std::ifstream input(path);
    return {std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>()};
  }
  void directory(const std::filesystem::path& path, uid_t uid = 0, gid_t gid = 0, mode_t mode = 0755) {
    std::filesystem::create_directories(path);
    require(::chown(path.c_str(), uid, gid) == 0 && ::chmod(path.c_str(), mode) == 0, "fixture directory failed");
  }
} // namespace

int main() {
  try {
    std::ifstream mapping("/proc/self/uid_map");
    unsigned long inside = 0, outside = 0, count = 0;
    mapping >> inside >> outside >> count;
    require(
        ::geteuid() == 0 && mapping.good() && inside == 0 && outside != 0 && count != 0,
        "run only through the private user/mount namespace test wrapper"
    );
    // These mounts are private to the test, not the host's runtime or persistent state.
    for (const auto* path : {"/run", "/var"})
      require(::mount("tmpfs", path, "tmpfs", MS_NOSUID | MS_NODEV, "mode=0755") == 0, "private tmpfs mount failed");

    const auto* user = ::getpwnam("nobody");
    require(user && user->pw_uid != 0 && user->pw_gid != 0, "fixture needs nobody with a non-root primary group");
    const greeter::GreeterAccountOwnership account{user->pw_uid, user->pw_gid};
    const std::filesystem::path config = greeter::appearance::kDeploymentGreetdConfig;
    const std::filesystem::path state = greeter::appearance::kConfiguredSyncedDataDir;
    require(
        !config.empty() && state != greeter::appearance::kDefaultSyncedDataDir,
        "test must use a managed custom-path build"
    );
    ::unsetenv("GREETER_USER");
    ::unsetenv("GREETD_CONFIG");
    ::unsetenv(greeter::appearance::kSyncedDataDirEnv);
    directory(state, 1, 1, 0750);
    write(config, "[default_session]\nuser='nobody'\n[initial_session]\nuser='root'\n");
    require(greeter::resolveGreeterAccountName() == "nobody", "state ownership or autologin overrode selected config");
    std::string error;
    require(!greeter::resolveDataDirOwnership(state, error), "managed helper adopted a conflicting state owner");
    require(::chown(state.c_str(), account.uid, account.gid) == 0, "fixture chown failed");
    const auto owner = greeter::resolveDataDirOwnership(state, error);
    require(
        owner && owner->uid == account.uid && owner->gid == account.gid, "managed helper ignored actual primary GID"
    );
    require(
        greeter::appearance::syncedDataDirectory() == state, "custom default requires service environment inheritance"
    );
    write(state / "greeter.toml", "[output]\nname='DEPLOYMENT-OUTPUT'\n", account.uid, account.gid);
    write(state / "sync.toml", "[session]\nlast='managed-state'\n", account.uid, account.gid);
    struct greeter_compositor_config compositor{};
    greeter_compositor_config_load(nullptr, &compositor);
    require(
        std::string(compositor.preferred_output) == "DEPLOYMENT-OUTPUT",
        "compositor ignored the compiled state directory"
    );
    ::setenv("GREETER_USER", "root", 1);
    require(!greeter::resolveGreeterAccountName(), "managed helper accepted an account override");
    ::unsetenv("GREETER_USER");
    ::setenv("GREETD_CONFIG", "/unrelated/config.toml", 1);
    require(!greeter::resolveGreeterAccountName(), "managed helper accepted a different config source");
    ::unsetenv("GREETD_CONFIG");
    std::filesystem::remove(config);
    require(!greeter::resolveGreeterAccountName(), "missing managed config fell back to the state owner");
    write(config, "[initial_session]\nuser='nobody'\n");
    require(!greeter::resolveGreeterAccountName(), "managed helper selected autologin without a greeter user");
    write(config, "[default_session]\nuser='root'\n");
    require(!greeter::resolveGreeterAccountName(), "managed helper accepted UID 0");
    write(config, "[default_session]\nuser='nobody'\n");
    std::filesystem::rename(config, config.string() + ".declarative");
    std::filesystem::create_symlink(config.string() + ".declarative", config);
    require(greeter::resolveGreeterAccountName() == "nobody", "managed helper refused a declarative config");

    const std::filesystem::path fixed = greeter::appearance::kDefaultSyncedDataDir;
    directory(fixed, account.uid, account.gid, 0750);
    directory("/run/user");
    directory("/run/user/1", 1, 1, 0700);
    const std::filesystem::path staging = "/run/user/1/noctalia-greeter-sync";
    directory(staging, 1, 1, 0700);
    std::string payload = "[appearance]\nscheme='Synced'\n[appearance.palette]\n";
    for (const auto key : greeter::appearance::requiredPaletteKeys())
      payload += std::string(key) + "='#123456'\n";
    write(staging / "sync.toml", payload, 1, 1);
    const auto before = read(state / "sync.toml");
    const pid_t child = ::fork();
    require(child >= 0, "fork failed");
    if (child == 0) {
      ::setenv("PKEXEC_UID", "1", 1);
      ::setenv("GREETER_USER", "root", 1);
      ::setenv("GREETD_CONFIG", "/caller/config.toml", 1);
      ::setenv("NOCTALIA_GREETER_STATE_DIR", "/tmp/caller-selected-state", 1);
      ::setenv("NOCTALIA_GREETER_LOG", "/tmp/forbidden-root-log", 1);
      std::string detail;
      const bool applied = greeter::secure_sync::applyFromStaging(staging, detail);
      if (!applied)
        std::fprintf(stderr, "constrained sync: %s\n", detail.c_str());
      ::_exit(applied ? 0 : 1);
    }
    int status = 0;
    require(
        ::waitpid(child, &status, 0) == child && WIFEXITED(status) && WEXITSTATUS(status) == 0,
        "constrained sync failed with a compiled custom deployment"
    );
    require(
        std::filesystem::is_regular_file(fixed / "sync.toml"), "constrained sync did not use its fixed destination"
    );
    require(read(state / "sync.toml") == before, "constrained sync followed the compiled custom state path");
    require(
        !std::filesystem::exists("/tmp/caller-selected-state"), "constrained sync followed the caller's state path"
    );
    require(!std::filesystem::exists("/tmp/forbidden-root-log"), "constrained sync honored a caller-selected root log");
    const pid_t authenticated = ::fork();
    require(authenticated >= 0, "fork failed");
    if (authenticated == 0) {
      ::setenv("PKEXEC_UID", "1", 1);
      std::string detail;
      const bool applied = greeter::secure_sync::applyLegacyFromStaging(staging, detail);
      if (!applied)
        std::fprintf(stderr, "authenticated sync: %s\n", detail.c_str());
      ::_exit(applied ? 0 : 1);
    }
    require(
        ::waitpid(authenticated, &status, 0) == authenticated && WIFEXITED(status) && WEXITSTATUS(status) == 0,
        "authenticated sync failed for the custom managed state directory"
    );
    require(
        read(state / "sync.toml").find("[appearance.palette]") != std::string::npos,
        "authenticated sync ignored the compiled custom destination"
    );
    require(::chown(state.c_str(), 1, 1) == 0, "fixture chown failed");
    require(
        !greeter::secure_sync::applyLegacyFromStaging(staging, error),
        "authenticated managed sync accepted an inconsistent state owner"
    );
    require(::geteuid() == 0, "ownership refusal happened after dropping to the wrong account");
    std::puts("managed deployment and fixed sync destination checks passed");
    return 0;
  } catch (const std::exception& error) {
    std::fprintf(stderr, "managed deployment: %s\n", error.what());
    return 1;
  }
}
