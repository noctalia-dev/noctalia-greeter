#pragma once

#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace accounts {

  inline constexpr std::string_view kUserdbDirectory = "/run/systemd/userdb";

  struct UserdbReply {
    // Set when the reply carries a user record with disposition "regular" (or
    // no disposition at all).
    std::optional<std::string> userName;
    // True when the service announced further replies for the same call.
    bool continues = false;
  };

  // Parses one Varlink reply to io.systemd.UserDatabase.GetUserRecord. Returns
  // nullopt for malformed JSON and for error replies (including NoRecordFound).
  [[nodiscard]] std::optional<UserdbReply> parseUserdbReply(std::string_view message);

  // Names of the regular users published by the systemd userdb services in
  // directory (for example systemd-homed), in service order. NSS enumeration
  // (getpwent) does not always include them: glibc only enumerates the NSS
  // modules it can load in-process, and nscd does not serve enumeration. The
  // NSS bridge service is skipped because getpwent already covers it; the
  // multiplexer is skipped because it would repeat every other service.
  [[nodiscard]] std::vector<std::string>
  listUserdbUserNames(const std::filesystem::path& directory = std::filesystem::path(kUserdbDirectory));

} // namespace accounts
