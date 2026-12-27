#include "greeter/logind_resume.h"

#include "core/log.h"

#include <string_view>
#include <unistd.h>

namespace {
  constexpr Logger kLog("logind-resume");

  constexpr char kLoginBusName[] = "org.freedesktop.login1";
  constexpr char kLoginObjectPath[] = "/org/freedesktop/login1";
  constexpr char kLoginInterface[] = "org.freedesktop.login1.Manager";
  constexpr char kPrepareForSleepSignal[] = "PrepareForSleep";
  constexpr char kLoginSessionInterface[] = "org.freedesktop.login1.Session";
  constexpr int kCallTimeoutMs = 500;
} // namespace

void LogindResumeMonitor::onPrepareForSleep(
    GDBusConnection* /*connection*/, const char* /*sender*/, const char* /*objectPath*/, const char* /*interfaceName*/,
    const char* /*signalName*/, GVariant* parameters, void* userData
) {
  auto* monitor = static_cast<LogindResumeMonitor*>(userData);
  gboolean start = FALSE;
  g_variant_get(parameters, "(b)", &start);
  if (!start) {
    monitor->handleResume();
  }
}

void LogindResumeMonitor::onSessionPropertiesChanged(
    GDBusConnection* /*connection*/, const char* /*sender*/, const char* /*objectPath*/, const char* /*interfaceName*/,
    const char* /*signalName*/, GVariant* parameters, void* userData
) {
  auto* monitor = static_cast<LogindResumeMonitor*>(userData);
  const gchar* interface = nullptr;
  GVariant* changed = nullptr;
  GVariantIter* invalidated = nullptr;
  g_variant_get(parameters, "(&s@a{sv}as)", &interface, &changed, &invalidated);
  gboolean active = FALSE;
  if (std::string_view{interface} == kLoginSessionInterface
      && g_variant_lookup(changed, "Active", "b", &active)
      && monitor->m_onActiveChanged) {
    monitor->m_onActiveChanged(active != FALSE);
  }
  g_variant_unref(changed);
  g_variant_iter_free(invalidated);
}

LogindResumeMonitor::LogindResumeMonitor() = default;

LogindResumeMonitor::~LogindResumeMonitor() { stop(); }

bool LogindResumeMonitor::start(Callback onResume, ActiveCallback onActiveChanged) {
  stop();
  if (!onResume) {
    return false;
  }

  GError* error = nullptr;
  auto* connection = g_bus_get_sync(G_BUS_TYPE_SYSTEM, nullptr, &error);
  if (connection == nullptr) {
    if (error != nullptr) {
      kLog.warn("failed to connect to system D-Bus: {}", error->message);
      g_error_free(error);
    } else {
      kLog.warn("failed to connect to system D-Bus");
    }
    return false;
  }

  m_context = g_main_context_ref(g_main_context_default());
  m_onResume = std::move(onResume);
  m_connection = connection;
  m_subscription = g_dbus_connection_signal_subscribe(
      connection, kLoginBusName, kLoginInterface, kPrepareForSleepSignal, kLoginObjectPath, nullptr,
      G_DBUS_SIGNAL_FLAGS_NONE, LogindResumeMonitor::onPrepareForSleep, this, nullptr
  );
  if (m_subscription == 0) {
    kLog.warn("failed to subscribe to logind PrepareForSleep");
    stop();
    return false;
  }

  kLog.info("watching logind PrepareForSleep to restart greeter on resume");
  m_onActiveChanged = std::move(onActiveChanged);
  if (m_onActiveChanged) {
    watchOwnSession();
  }
  return true;
}

void LogindResumeMonitor::watchOwnSession() {
  auto* connection = static_cast<GDBusConnection*>(m_connection);
  GError* error = nullptr;
  GVariant* reply = g_dbus_connection_call_sync(
      connection, kLoginBusName, kLoginObjectPath, kLoginInterface, "GetSessionByPID",
      g_variant_new("(u)", static_cast<guint32>(::getpid())), G_VARIANT_TYPE("(o)"), G_DBUS_CALL_FLAGS_NONE,
      kCallTimeoutMs, nullptr, &error
  );
  if (reply == nullptr) {
    kLog.debug("greeter session not found: {}", error != nullptr ? error->message : "unknown error");
    g_clear_error(&error);
    return;
  }
  const gchar* path = nullptr;
  g_variant_get(reply, "(&o)", &path);
  m_sessionSubscription = g_dbus_connection_signal_subscribe(
      connection, kLoginBusName, "org.freedesktop.DBus.Properties", "PropertiesChanged", path, kLoginSessionInterface,
      G_DBUS_SIGNAL_FLAGS_NONE, LogindResumeMonitor::onSessionPropertiesChanged, this, nullptr
  );
  g_variant_unref(reply);
}

void LogindResumeMonitor::stop() {
  if (m_sessionSubscription != 0 && m_connection != nullptr) {
    g_dbus_connection_signal_unsubscribe(static_cast<GDBusConnection*>(m_connection), m_sessionSubscription);
    m_sessionSubscription = 0;
  }
  if (m_subscription != 0 && m_connection != nullptr) {
    g_dbus_connection_signal_unsubscribe(static_cast<GDBusConnection*>(m_connection), m_subscription);
    m_subscription = 0;
  }
  if (m_connection != nullptr) {
    g_object_unref(static_cast<GDBusConnection*>(m_connection));
    m_connection = nullptr;
  }
  if (m_context != nullptr) {
    g_main_context_unref(static_cast<GMainContext*>(m_context));
    m_context = nullptr;
  }
  m_onResume = nullptr;
  m_onActiveChanged = nullptr;
}

bool LogindResumeMonitor::active() const noexcept { return m_connection != nullptr; }

void LogindResumeMonitor::prepareDispatch(int& maxPriority, GPollFD& pollFd, int& timeoutMs) {
  pollFd.fd = -1;
  pollFd.revents = 0;
  m_prepared = false;
  if (m_context == nullptr) {
    return;
  }

  auto* context = static_cast<GMainContext*>(m_context);
  if (!g_main_context_acquire(context)) {
    return;
  }
  // A source already ready (a D-Bus signal queued by GDBus's thread) asks for a zero timeout: the
  // check after poll dispatches it, whether or not the descriptor woke up.
  (void)g_main_context_prepare(context, &maxPriority);
  gint glibTimeout = -1;
  const gint fds = g_main_context_query(context, maxPriority, &glibTimeout, &pollFd, 1);
  if (fds == 0) {
    pollFd.fd = -1;
  }
  m_prepared = true;

  if (glibTimeout >= 0 && (timeoutMs < 0 || glibTimeout < timeoutMs)) {
    timeoutMs = glibTimeout;
  }
}

void LogindResumeMonitor::checkDispatch(int maxPriority, GPollFD& pollFd) {
  if (m_context == nullptr || !m_prepared) {
    return;
  }
  m_prepared = false;

  auto* context = static_cast<GMainContext*>(m_context);
  if (g_main_context_check(context, maxPriority, pollFd.fd >= 0 ? &pollFd : nullptr, pollFd.fd >= 0 ? 1 : 0)) {
    g_main_context_dispatch(context);
  }
  g_main_context_release(context);
}

void LogindResumeMonitor::handleResume() {
  kLog.info("system resumed from sleep; restarting greeter session");
  if (m_onResume) {
    m_onResume();
  }
}
