#pragma once

#include "greetd/greetd_client.h"
#include "greeter/fingerprint_helper.h"
#include "render/gl_shared_context.h"

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

class GreeterSurface;
class GreeterWindow;
class RenderContext;
class WaylandClient;
struct wl_surface;
struct wl_output;

class Greeter {
public:
  Greeter();
  ~Greeter();

  bool initialize(WaylandClient& client);
  int run(WaylandClient& client, const std::atomic<bool>& shutdownRequested);

  void onKeyboardEvent(std::uint32_t sym, std::uint32_t utf32, std::uint32_t modifiers, bool pressed, bool preedit);
  void onPointerLeave(GreeterWindow& window);
  void onPointerMotion(GreeterWindow& window, double x, double y);
  void onPointerButton(GreeterWindow& window, double x, double y, std::uint32_t button, bool pressed);
  void onPointerAxis(GreeterWindow& window, double x, double y, std::uint32_t axis, float axisLines);

  void onThemeChanged();

private:
  struct View {
    std::unique_ptr<GreeterSurface> surface;
    std::unique_ptr<GreeterWindow> window;
    wl_output* output = nullptr;
  };

  void connectGreetd();
  void onGreetdReadable();
  void onGreetdTimeout(const GreetdRequestTimeout& timeout);
  void onGreetdTransportError(const GreetdError& error);
  void markGreetdUnavailable(std::string_view reason);
  [[nodiscard]] bool claimAuthSurface(GreeterSurface* surface);
  void releaseAuthSurface(GreeterSurface* surface);
  [[nodiscard]] bool forwardAuthInput(GreeterSurface* source);
  void syncAuthInteractivityFrom(GreeterSurface* owner);
  void setupInputCallbacks(WaylandClient& client);
  void syncOutputWindows();
  void syncStateFrom(const GreeterSurface* source);
  void setActiveSurface(GreeterSurface* surface);
  // Runs the fingerprint unlock command for the selected user while one is offered, and stops it
  // otherwise. Called every loop iteration: cheap when nothing changed.
  void syncFingerprint();
  void onSessionActiveChanged(bool active);
  void onFingerprintReadable();
  void broadcastFingerprintEvent(const std::string& event);
  [[nodiscard]] View* viewForWindow(GreeterWindow& window) noexcept;
  [[nodiscard]] View* viewForSurface(wl_surface* surface) noexcept;

  WaylandClient* m_client = nullptr;
  GlSharedContext m_glSharedContext;
  std::unique_ptr<RenderContext> m_renderContext;
  std::vector<View> m_views;
  GreetdClient m_greetdClient;
  FingerprintHelper m_fingerprint;
  std::string m_fingerprintCommand;
  // The user whose run ended (matched, out of attempts, no reader): not started again for them
  // until the selection changes.
  std::optional<std::string> m_fingerprintDoneFor;
  // Whether this greeter's session holds the seat; the reader is released while another VT is in front.
  bool m_sessionActive = true;
  GreeterSurface* m_activeSurface = nullptr;
  GreeterSurface* m_authSurface = nullptr;

  std::string m_defaultUsername;
  bool m_exitRequested = false;
  bool m_sceneReady = false;
  bool m_initializing = false;
  bool m_pendingOutputSync = false;
  bool m_autoStartPending = false;
  bool m_syncingOutputWindows = false;
  bool m_greetdUnavailable = false;
};
