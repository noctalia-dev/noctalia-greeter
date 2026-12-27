#include "greeter/open_sessions.h"

#include "core/log.h"

#include <chrono>
#include <cstdlib>
#include <gio/gio.h>

namespace {
  constexpr Logger kLog("open-sessions");

  constexpr char kLoginBusName[] = "org.freedesktop.login1";
  constexpr char kLoginObjectPath[] = "/org/freedesktop/login1";
  constexpr char kLoginManagerInterface[] = "org.freedesktop.login1.Manager";
  constexpr char kLoginSessionInterface[] = "org.freedesktop.login1.Session";
  // logind is local and quick; the greeter must not hang on it. One budget for every call of a lookup.
  constexpr auto kLookupBudget = std::chrono::milliseconds(400);

  bool g_shown = false;

  std::string_view ownSeat() {
    const char* seat = std::getenv("XDG_SEAT");
    return seat != nullptr && seat[0] != '\0' ? std::string_view{seat} : std::string_view{"seat0"};
  }

  // What is left of the budget, in milliseconds; 0 once it is spent.
  int remainingMs(std::chrono::steady_clock::time_point deadline) {
    const auto left =
        std::chrono::duration_cast<std::chrono::milliseconds>(deadline - std::chrono::steady_clock::now());
    return left.count() > 0 ? static_cast<int>(left.count()) : 0;
  }

  std::string stringProperty(GVariant* props, const char* name) {
    const gchar* value = nullptr;
    return g_variant_lookup(props, name, "&s", &value) && value != nullptr ? std::string{value} : std::string{};
  }

  bool readSession(GDBusConnection* bus, const char* path, int timeoutMs, greeter::SessionSummary& session) {
    GError* error = nullptr;
    GVariant* reply = g_dbus_connection_call_sync(
        bus, kLoginBusName, path, "org.freedesktop.DBus.Properties", "GetAll",
        g_variant_new("(s)", kLoginSessionInterface), G_VARIANT_TYPE("(a{sv})"), G_DBUS_CALL_FLAGS_NONE, timeoutMs,
        nullptr, &error
    );
    if (reply == nullptr) {
      kLog.debug("could not read session {}: {}", path, error != nullptr ? error->message : "unknown error");
      g_clear_error(&error);
      return false;
    }
    GVariant* props = g_variant_get_child_value(reply, 0);
    session.sessionClass = stringProperty(props, "Class");
    session.state = stringProperty(props, "State");
    session.type = stringProperty(props, "Type");
    gboolean remote = TRUE;
    session.remote = !g_variant_lookup(props, "Remote", "b", &remote) || remote != FALSE;
    g_variant_unref(props);
    g_variant_unref(reply);
    return true;
  }
} // namespace

namespace greeter {

  bool isResumableSession(const SessionSummary& session, std::string_view seat) {
    return session.seat == seat
        && session.sessionClass == "user"
        && !session.remote
        && (session.state == "active" || session.state == "online")
        && (session.type == "wayland" || session.type == "x11");
  }

  std::map<std::string, std::size_t>
  countResumableSessions(const std::vector<SessionSummary>& sessions, std::string_view seat) {
    std::map<std::string, std::size_t> counts;
    for (const auto& session : sessions) {
      if (isResumableSession(session, seat)) {
        ++counts[session.user];
      }
    }
    return counts;
  }

  void setOpenSessionsShown(bool shown) { g_shown = shown; }

  std::map<std::string, std::size_t> openSessionUsers() {
    if (!g_shown) {
      return {};
    }
    const auto deadline = std::chrono::steady_clock::now() + kLookupBudget;
    GError* error = nullptr;
    GDBusConnection* bus = g_bus_get_sync(G_BUS_TYPE_SYSTEM, nullptr, &error);
    if (bus == nullptr) {
      kLog.debug("no system bus: {}", error != nullptr ? error->message : "unknown error");
      g_clear_error(&error);
      return {};
    }
    GVariant* reply = g_dbus_connection_call_sync(
        bus, kLoginBusName, kLoginObjectPath, kLoginManagerInterface, "ListSessions", nullptr,
        G_VARIANT_TYPE("(a(susso))"), G_DBUS_CALL_FLAGS_NONE, remainingMs(deadline), nullptr, &error
    );
    if (reply == nullptr) {
      kLog.debug("could not list sessions: {}", error != nullptr ? error->message : "unknown error");
      g_clear_error(&error);
      g_object_unref(bus);
      return {};
    }
    const std::string_view seat = ownSeat();
    std::vector<SessionSummary> sessions;
    GVariantIter* iter = nullptr;
    g_variant_get(reply, "(a(susso))", &iter);
    const gchar* id = nullptr;
    guint32 uid = 0;
    const gchar* user = nullptr;
    const gchar* sessionSeat = nullptr;
    const gchar* path = nullptr;
    bool complete = true;
    while (g_variant_iter_next(iter, "(&su&s&s&o)", &id, &uid, &user, &sessionSeat, &path)) {
      if (std::string_view{sessionSeat} != seat) {
        continue;
      }
      const int timeoutMs = remainingMs(deadline);
      if (timeoutMs == 0) {
        complete = false;
        break;
      }
      SessionSummary session;
      session.user = user;
      session.seat = sessionSeat;
      if (readSession(bus, path, timeoutMs, session)) {
        sessions.push_back(std::move(session));
      }
    }
    g_variant_iter_free(iter);
    g_variant_unref(reply);
    g_object_unref(bus);
    if (!complete) {
      // A partial count could make two sessions look like one: nothing rather than a wrong target.
      kLog.warn("logind took too long to list the open sessions");
      return {};
    }
    return countResumableSessions(sessions, seat);
  }

} // namespace greeter
