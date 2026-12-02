#include "greeter/state_paths.h"
#include "greeter/system_preparation.h"
#include "prepare_paths.h"

#include <charconv>
#include <cstdlib>
#include <iostream>
#include <string_view>

namespace {
  void usage() {
    std::cout
        << "Usage: noctalia-greeter-prepare --greetd-config PATH --expected-group GROUP --expected-vt VT\n"
           "       [--pam-dir PATH ...]\n\n"
           "Validate a managed greetd deployment and create missing state. Requires root.\n"
        << "NOCTALIA_GREETER_STATE_DIR overrides "
        << greeter::appearance::kConfiguredSyncedDataDir
        << ".\n"
        << "--pam-dir replaces the default PAM search directories; repeat for vendor policy.\n";
  }
} // namespace

int main(int argc, char** argv) {
  greeter::GreeterPreparationOptions options;
  options.greetd = PREPARE_GREETD;
  options.session = std::filesystem::path(PREPARE_BINDIR) / "noctalia-greeter-session";
  options.greeter = std::filesystem::path(PREPARE_BINDIR) / "noctalia-greeter";
  options.compositor = std::filesystem::path(PREPARE_BINDIR) / "noctalia-greeter-compositor";
  options.assets = PREPARE_ASSETS;
  options.state = greeter::appearance::kConfiguredSyncedDataDir;
  if (const char* state = std::getenv(greeter::appearance::kSyncedDataDirEnv))
    options.state = state;
  if (const char* user = std::getenv(greeter::kGreeterUserEnv))
    options.accountOverride = user;
  for (int i = 1; i < argc; ++i) {
    const std::string_view argument(argv[i]);
    if (argument == "--help" || argument == "-h") {
      usage();
      return 0;
    }
    if (i + 1 == argc) {
      std::cerr << "noctalia-greeter-prepare: missing option value\n";
      return 2;
    }
    const std::string_view value(argv[++i]);
    if (argument == "--greetd-config" && options.config.empty())
      options.config = value;
    else if (argument == "--expected-group" && options.expectedGroup.empty())
      options.expectedGroup = value;
    else if (argument == "--expected-vt" && options.expectedVt == 0) {
      const auto result = std::from_chars(value.data(), value.data() + value.size(), options.expectedVt);
      if (result.ec != std::errc{}
          || result.ptr != value.data() + value.size()
          || options.expectedVt < 1
          || options.expectedVt > 63) {
        std::cerr << "noctalia-greeter-prepare: expected VT must be an integer from 1 to 63\n";
        return 2;
      }
    } else if (argument == "--pam-dir")
      options.pamDirectories.emplace_back(value);
    else {
      std::cerr << "noctalia-greeter-prepare: unknown or repeated option '" << argument << "'\n";
      return 2;
    }
  }
  if (options.config.empty() || options.expectedGroup.empty() || options.expectedVt == 0) {
    usage();
    return 2;
  }
  if (options.pamDirectories.empty())
    options.pamDirectories = {PREPARE_PAM_DIRECTORY, "/etc/pam.d", "/usr/lib/pam.d"};
  std::string error;
  if (!greeter::prepareGreeterDeployment(options, error)) {
    std::cerr << "noctalia-greeter-prepare: " << error << '\n';
    return 1;
  }
  return 0;
}
