#pragma once

#include "greeter/greetd_user.h"

#include <filesystem>
#include <string>
#include <vector>

namespace greeter {

  struct GreeterAccessRequirement {
    std::filesystem::path path;
    int mode;
  };

  // Read-only checks in a child with the account's real primary/supplementary groups.
  [[nodiscard]] bool checkGreeterAccess(
      const std::string& user, GreeterAccountOwnership account,
      const std::vector<GreeterAccessRequirement>& requirements, std::string& errorOut
  );

  // Permit root-controlled declarative symlinks, checking both logical and resolved parents.
  [[nodiscard]] bool checkRootControlledPath(const std::filesystem::path& path, bool directory, std::string& errorOut);

  // Create only missing state. Existing entries are checked, never rewritten or chowned.
  [[nodiscard]] bool ensureGreeterState(
      const std::filesystem::path& directory, const std::string& user, GreeterAccountOwnership account,
      std::string& errorOut
  );

  struct GreeterPreparationOptions {
    std::filesystem::path config;
    std::filesystem::path state;
    std::filesystem::path greetd;
    std::filesystem::path session;
    std::filesystem::path greeter;
    std::filesystem::path compositor;
    std::filesystem::path assets;
    std::vector<std::filesystem::path> pamDirectories;
    std::string expectedGroup;
    int expectedVt = 0;
    std::string accountOverride;
  };

  [[nodiscard]] bool prepareGreeterDeployment(const GreeterPreparationOptions& options, std::string& errorOut);

} // namespace greeter
