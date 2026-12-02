#pragma once

#include "greeter_deployment_paths.h"

namespace greeter::appearance {

  inline constexpr const char* kDefaultSyncedDataDir = "/var/lib/noctalia-greeter";
  inline constexpr const char* kConfiguredSyncedDataDir = NOCTALIA_GREETER_DEPLOYMENT_STATE;
  inline constexpr const char* kDeploymentGreetdConfig = NOCTALIA_GREETER_DEPLOYMENT_CONFIG;
  inline constexpr const char* kSyncedDataDirEnv = "NOCTALIA_GREETER_STATE_DIR";
  inline constexpr const char* kGreeterTomlFileName = "greeter.toml";
  inline constexpr const char* kSyncTomlFileName = "sync.toml";

} // namespace greeter::appearance
