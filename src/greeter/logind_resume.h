#pragma once

#include <functional>
#include <gio/gio.h>

// Subscribes to logind PrepareForSleep and invokes the callback on resume. Optionally also follows the
// greeter's own session: whether it holds the seat (another VT may be in front).
class LogindResumeMonitor {
public:
  using Callback = std::function<void()>;
  using ActiveCallback = std::function<void(bool active)>;

  LogindResumeMonitor();
  ~LogindResumeMonitor();

  LogindResumeMonitor(const LogindResumeMonitor&) = delete;
  LogindResumeMonitor& operator=(const LogindResumeMonitor&) = delete;

  bool start(Callback onResume, ActiveCallback onActiveChanged = {});
  void stop();

  [[nodiscard]] bool active() const noexcept;
  // One GLib iteration around the caller's poll: prepareDispatch() before it (may lower timeoutMs and
  // fill pollFd), checkDispatch() after it, always, with pollFd.revents from poll (0 if it did not wake).
  void prepareDispatch(int& maxPriority, GPollFD& pollFd, int& timeoutMs);
  void checkDispatch(int maxPriority, GPollFD& pollFd);

private:
  static void onPrepareForSleep(
      GDBusConnection* connection, const char* sender, const char* objectPath, const char* interfaceName,
      const char* signalName, GVariant* parameters, void* userData
  );

  static void onSessionPropertiesChanged(
      GDBusConnection* connection, const char* sender, const char* objectPath, const char* interfaceName,
      const char* signalName, GVariant* parameters, void* userData
  );

  void handleResume();
  void watchOwnSession();

  Callback m_onResume;
  ActiveCallback m_onActiveChanged;
  void* m_connection = nullptr;
  void* m_context = nullptr;
  unsigned int m_subscription = 0;
  unsigned int m_sessionSubscription = 0;
  bool m_prepared = false;
};
