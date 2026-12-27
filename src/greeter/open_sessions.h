#pragma once

#include <cstddef>
#include <map>
#include <string>
#include <string_view>
#include <vector>

namespace greeter {

  // A logind session, as far as the greeter's padlock cares.
  struct SessionSummary {
    std::string user;
    std::string seat;
    std::string sessionClass;
    std::string state;
    std::string type;
    bool remote = true;
  };

  // A session one can go back to from this greeter: class "user", local, graphical (wayland or x11),
  // still there (active or online), on `seat`. A text login on a VT is not one.
  [[nodiscard]] bool isResumableSession(const SessionSummary& session, std::string_view seat);

  // How many resumable sessions each user has on `seat`.
  [[nodiscard]] std::map<std::string, std::size_t>
  countResumableSessions(const std::vector<SessionSummary>& sessions, std::string_view seat);

  // Whether the greeter shows who has a session open ([auth] show_open_sessions). Off by default:
  // anyone at the login screen would see it. The fingerprint unlock needs it on.
  void setOpenSessionsShown(bool shown);

  // Users with resumable sessions on this greeter's seat, as logind lists them, with how many each:
  // the user list marks them with a padlock, and the fingerprint can unlock that session instead of
  // starting a new one, but only when there is exactly one (it is unambiguous). Synchronous, bounded
  // by a short budget for all logind calls together; empty without logind or when not shown.
  [[nodiscard]] std::map<std::string, std::size_t> openSessionUsers();

} // namespace greeter
