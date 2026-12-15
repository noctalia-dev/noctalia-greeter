#include "greeter/greeter.h"
#include "greeter/greeter_surface.h"
#include "greeter/greeter_window.h"
#include "wayland/wayland_client.h"
#include "wayland/wayland_seat.h"

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <nlohmann/json.hpp>
#include <poll.h>
#include <stdexcept>
#include <string>
#include <string_view>
#include <sys/socket.h>
#include <sys/un.h>
#include <thread>
#include <unistd.h>
#include <vector>
#include <wayland-client.h>
#include <xkbcommon/xkbcommon-keysyms.h>

namespace {
  using Json = nlohmann::json;
  using namespace std::chrono_literals;

  std::vector<GreeterWindow*> windows;
  WaylandSeat* seat = nullptr;
  std::atomic<unsigned> eventLoopIterations{0};

  void require(bool condition, const char* message) {
    if (!condition) {
      throw std::runtime_error(message);
    }
  }

  // Run production socket dispatch and rendering. A sync reply wakes poll when
  // the bounded test step ends; input and auth handling stay on the main thread.
  void pump(Greeter& greeter, WaylandClient& client) {
    std::atomic<bool> stop{false};
    const auto before = eventLoopIterations.load();
    std::jthread wake([&](std::stop_token token) {
      // Wait until the event loop prepares its poll descriptors, even on a busy builder.
      // The synthetic greetd reply is already readable before pump is called.
      while (eventLoopIterations.load() == before) {
        if (token.stop_requested()) {
          return;
        }
        std::this_thread::sleep_for(1ms);
      }
      std::this_thread::sleep_for(20ms);
      if (token.stop_requested()) {
        return;
      }
      stop = true;
      auto* callback = wl_display_sync(client.display());
      static const wl_callback_listener listener = {
          .done = [](void*, wl_callback* completed, std::uint32_t) { wl_callback_destroy(completed); },
      };
      wl_callback_add_listener(callback, &listener, nullptr);
      (void)client.flush();
    });
    const int result = greeter.run(client, stop);
    wake.request_stop();
    require(result == 0, "greeter event loop failed");
  }

  class FakeGreetd {
  public:
    explicit FakeGreetd(bool autoStartPam) {
      char pattern[] = "/tmp/noctalia-user-switch-XXXXXX";
      const char* created = ::mkdtemp(pattern);
      require(created != nullptr, "mkdtemp failed");
      directory = created;
      std::ofstream(directory / "greeter.toml")
          << R"toml(
[appearance]
hide_logo = true
[clock]
enabled = false
[user]
default = "user-switch-test"
[auth]
allow_empty_password = true
)toml"
        << "auto_start_pam = "
        << (autoStartPam ? "true" : "false")
        << '\n';
      require(::setenv("NOCTALIA_GREETER_STATE_DIR", directory.c_str(), 1) == 0, "setenv failed");
      require(::setenv("NOCTALIA_GREETER_DUMMY_USERS", "2", 1) == 0, "setenv failed");
      const std::string path = (directory / "greetd.sock").string();
      require(::setenv("GREETD_SOCK", path.c_str(), 1) == 0, "setenv failed");
      listener = ::socket(AF_UNIX, SOCK_STREAM, 0);
      require(listener >= 0, "socket failed");
      sockaddr_un address{};
      address.sun_family = AF_UNIX;
      require(path.size() < sizeof(address.sun_path), "socket path too long");
      std::memcpy(address.sun_path, path.c_str(), path.size() + 1);
      require(
          ::bind(listener, reinterpret_cast<const sockaddr*>(&address), sizeof(address)) == 0
              && ::listen(listener, 1) == 0,
          "bind/listen failed"
      );
    }

    ~FakeGreetd() {
      if (peer >= 0) {
        ::close(peer);
      }
      if (listener >= 0) {
        ::close(listener);
      }
      std::error_code error;
      std::filesystem::remove_all(directory, error);
    }

    void acceptPeer() {
      peer = ::accept(listener, nullptr, nullptr);
      require(peer >= 0, "accept failed");
    }

    Json request(std::string_view type) {
      std::uint32_t length = 0;
      readAll(&length, sizeof(length));
      require(length <= 65536, "oversized IPC request");
      std::string payload(length, '\0');
      readAll(payload.data(), payload.size());
      const auto value = Json::parse(payload);
      std::printf("IPC: %s\n", payload.c_str());
      if (value.at("type") != type) {
        throw std::runtime_error("expected " + std::string(type) + ", received " + payload);
      }
      return value;
    }

    void noRequest() const {
      pollfd ready{peer, POLLIN, 0};
      require(::poll(&ready, 1, 20) == 0, "unexpected request or disconnection while changing users");
    }

    void disconnected() const {
      pollfd ready{peer, POLLIN, 0};
      char byte;
      require(
          ::poll(&ready, 1, 1000) > 0 && ::recv(peer, &byte, 1, MSG_PEEK) == 0,
          "failed cancellation did not close the authentication connection"
      );
    }

    void reply(Greeter& greeter, WaylandClient& client, const Json& value) {
      const std::string payload = value.dump();
      const auto length = static_cast<std::uint32_t>(payload.size());
      std::string frame(reinterpret_cast<const char*>(&length), sizeof(length));
      frame += payload;
      require(
          ::send(peer, frame.data(), frame.size(), MSG_NOSIGNAL) == static_cast<ssize_t>(frame.size()),
          "could not send IPC reply"
      );
      pump(greeter, client);
    }

    void prompt(Greeter& greeter, WaylandClient& client, std::string_view type) {
      reply(greeter, client, {{"type", "auth_message"}, {"auth_message_type", type}, {"auth_message", "Test prompt"}});
    }

  private:
    void readAll(void* destination, std::size_t length) const {
      auto* cursor = static_cast<char*>(destination);
      while (length > 0) {
        pollfd ready{peer, POLLIN, 0};
        require(::poll(&ready, 1, 1000) > 0, "timed out waiting for an IPC request");
        const ssize_t count = ::read(peer, cursor, length);
        require(count > 0, "incomplete IPC request");
        cursor += count;
        length -= static_cast<std::size_t>(count);
      }
    }

    std::filesystem::path directory;
    int listener = -1;
    int peer = -1;
  };

  void focusOutput(std::size_t index) {
    require(seat != nullptr && index < windows.size(), "test output or seat missing");
    WaylandSeat::handlePointerEnter(seat, nullptr, 1, windows[index]->wlSurface(), 0, 0);
    WaylandSeat::handlePointerFrame(seat, nullptr);
  }

  void key(Greeter& greeter, std::uint32_t symbol) { greeter.onKeyboardEvent(symbol, 0, 0, true, false); }

  void type(Greeter& greeter, std::string_view text) {
    for (const char ch : text) {
      const auto byte = static_cast<unsigned char>(ch);
      greeter.onKeyboardEvent(byte, byte, 0, true, false);
    }
  }

  void submit(Greeter& greeter, std::string_view text = {}) {
    type(greeter, text);
    key(greeter, XKB_KEY_Return);
  }

  void selectUser(Greeter& greeter, std::size_t output, std::string_view username) {
    focusOutput(output);
    key(greeter, XKB_KEY_Escape);
    key(greeter, XKB_KEY_Down);
    submit(greeter, username);
  }

  void finish(FakeGreetd& server, Greeter& greeter, WaylandClient& client) {
    server.reply(greeter, client, {{"type", "success"}});
    server.request("start_session");
    server.reply(greeter, client, {{"type", "success"}});
    const auto before = eventLoopIterations.load();
    pump(greeter, client);
    require(eventLoopIterations.load() == before, "greeter kept running after session handoff");
    server.noRequest();
  }

  // Stages that exercise auto_start_pam need the password step's PAM started unasked.
  [[nodiscard]] bool autoStartStage(std::string_view stage) {
    return stage == "scan-retry"
        || stage == "cancel-ack-keeps-picker"
        || stage == "mirror-prompt"
        || stage == "cross-surface-input"
        || stage == "cross-surface-restart"
        || stage == "cross-surface-restart-idle"
        || stage == "cross-surface-restart-empty"
        || stage == "esc-second-display-auto";
  }

  void testSwitch(std::string_view stage) {
    FakeGreetd server(autoStartStage(stage));
    WaylandClient client;
    require(client.connect(), "Wayland connection failed");
    Greeter greeter;
    require(greeter.initialize(client), "greeter initialization failed");
    for (int i = 0; i < 3; ++i) {
      require(wl_display_roundtrip(client.display()) >= 0, "Wayland roundtrip failed");
    }
    require(windows.size() == 2, "test requires two rendered outputs");
    server.acceptPeer();
    focusOutput(0);
    if (stage == "scan-retry") {
      server.request("create_session");
      server.prompt(greeter, client, "info");
      server.request("post_auth_message_response");
      type(greeter, "first");
      server.prompt(greeter, client, "error");
      server.request("post_auth_message_response");
      server.prompt(greeter, client, "secret");
      submit(greeter, "-second");
      require(server.request("post_auth_message_response").at("response") == "first-second",
          "fingerprint retry erased the unfinished password");
      finish(server, greeter, client);
      return;
    }
    if (stage == "cancel-ack-keeps-picker") {
      // Keep the second display's picker open while the cancel acknowledgement drains.
      server.request("create_session");
      focusOutput(1);
      key(greeter, XKB_KEY_Escape);
      key(greeter, XKB_KEY_Down);
      type(greeter, "dummy-user-02");
      require(!windows[0]->greeterSurface().statusText().empty(), "1st display did not show cancellation");
      require(!windows[1]->greeterSurface().statusText().empty(), "2nd display did not show cancellation");
      server.prompt(greeter, client, "info");
      server.request("cancel_session");
      server.reply(greeter, client, {{"type", "success"}});
      require(windows[0]->greeterSurface().statusText().empty(), "1st display kept cancel status");
      require(windows[1]->greeterSurface().statusText().empty(), "2nd display kept cancel status");
      key(greeter, XKB_KEY_Return);
      require(server.request("create_session").at("username") == "dummy-user-02",
          "cancel acknowledgement closed the 2nd display's user picker");
      server.prompt(greeter, client, "secret");
      submit(greeter, "new-account-token");
      require(server.request("post_auth_message_response").at("response") == "new-account-token",
          "searched account did not reach the restarted login");
      finish(server, greeter, client);
      return;
    }
    if (stage == "mirror-prompt") {
      // Auto-start owns the conversation on one output; every PAM prompt must
      // also surface on the other output's status line.
      server.request("create_session");
      server.prompt(greeter, client, "info");
      require(windows[0]->greeterSurface().statusText() == "Test prompt", "prompt did not reach the first display");
      require(windows[1]->greeterSurface().statusText() == "Test prompt", "prompt did not reach the second display");
      server.request("post_auth_message_response");
      finish(server, greeter, client);
      return;
    }
    if (stage == "cross-surface-input") {
      // A password submitted on the second display joins the first display's attempt.
      server.request("create_session");
      server.prompt(greeter, client, "info");
      server.request("post_auth_message_response");
      focusOutput(1);
      submit(greeter, "queued-on-second-display");
      server.noRequest(); // still scanning, so the password is only queued
      server.prompt(greeter, client, "secret");
      require(server.request("post_auth_message_response").at("response") == "queued-on-second-display",
          "a password queued on the second display did not reach the owning attempt");
      server.prompt(greeter, client, "secret");
      submit(greeter, "typed-on-second-display");
      require(server.request("post_auth_message_response").at("response") == "typed-on-second-display",
          "a password submitted at the prompt on the second display did not reach the owning attempt");
      finish(server, greeter, client);
      return;
    }
    if (stage == "cross-surface-restart") {
      // An account selected on the second display restarts the scan after the cancel ack.
      server.request("create_session");
      selectUser(greeter, 1, "dummy-user-01");
      submit(greeter, "queued-on-second-display");
      server.noRequest(); // the cancel still waits for the stale reply
      server.prompt(greeter, client, "info");
      server.request("cancel_session");
      server.reply(greeter, client, {{"type", "success"}});
      const auto create = server.request("create_session");
      require(create.at("username") == "dummy-user-01", "the restarted scan used the previous account");
      server.prompt(greeter, client, "secret");
      require(server.request("post_auth_message_response").at("response") == "queued-on-second-display",
         "the password queued during cancellation did not reach the restarted attempt");
      finish(server, greeter, client);
      return;
    }
    if (stage == "cross-surface-restart-empty") {
      // An empty submit on the second display during cancellation reaches the restarted PAM.
      server.request("create_session");
      selectUser(greeter, 1, "dummy-user-01");
      submit(greeter);
      server.noRequest();
      server.prompt(greeter, client, "info");
      server.request("cancel_session");
      server.reply(greeter, client, {{"type", "success"}});
      const auto create = server.request("create_session");
      require(create.at("username") == "dummy-user-01", "the restarted scan used the previous account");
      server.prompt(greeter, client, "secret");
      require(server.request("post_auth_message_response").at("response") == "",
          "the empty submission queued during cancellation did not reach the restarted attempt");
      finish(server, greeter, client);
      return;
    }
    if (stage == "cross-surface-restart-idle") {
      // Selecting an account on the second display restarts the scan with no typed input.
      server.request("create_session");
      selectUser(greeter, 1, "dummy-user-01");
      server.noRequest(); // the cancel still waits for the stale reply
      server.prompt(greeter, client, "info");
      server.request("cancel_session");
      server.reply(greeter, client, {{"type", "success"}});
      const auto create = server.request("create_session");
      require(create.at("username") == "dummy-user-01", "the idle restart used the previous account");
      server.prompt(greeter, client, "info");
      server.request("post_auth_message_response");
      finish(server, greeter, client);
      return;
    }
    if (stage == "esc-second-display" || stage == "esc-second-display-auto") {
      // Esc on the non-owning display abandons the queued submission; a later
      // selection starts a fresh login instead of replaying it.
      const bool autoStart = stage == "esc-second-display-auto";
      if (autoStart) {
        server.request("create_session");
      } else {
        submit(greeter, "old-account-token");
        require(server.request("create_session").at("username") == "user-switch-test", "wrong initial account");
      }
      server.prompt(greeter, client, "info");
      server.request("post_auth_message_response");
      selectUser(greeter, 1, "dummy-user-01");
      submit(greeter, "queued-on-second-display");
      server.noRequest();
      key(greeter, XKB_KEY_Escape);
      server.prompt(greeter, client, "info");
      server.request("cancel_session");
      server.reply(greeter, client, {{"type", "success"}});
      server.noRequest();
      selectUser(greeter, 1, "dummy-user-01");
      if (autoStart) {
        require(server.request("create_session").at("username") == "dummy-user-01", "reselection did not start login");
        server.prompt(greeter, client, "secret");
        submit(greeter, "recovered-token");
      } else {
        submit(greeter, "recovered-token");
        require(
            server.request("create_session").at("username") == "dummy-user-01", "login after backing out did not start"
        );
        server.prompt(greeter, client, "secret");
      }
      require(
          server.request("post_auth_message_response").at("response") == "recovered-token",
          "login after backing out used the wrong credential"
      );
      finish(server, greeter, client);
      return;
    }
    if (stage == "empty-submit-cancel") {
      // An empty submission queued during cancellation reaches the restarted PAM.
      submit(greeter, "old-account-token");
      require(server.request("create_session").at("username") == "user-switch-test", "wrong initial account");
      server.prompt(greeter, client, "secret");
      require(
          server.request("post_auth_message_response").at("response") == "old-account-token",
          "wrong initial credential"
      );
      selectUser(greeter, 1, "dummy-user-01");
      submit(greeter);
      server.noRequest();
      server.prompt(greeter, client, "info");
      server.request("cancel_session");
      server.reply(greeter, client, {{"type", "success"}});
      const auto create = server.request("create_session");
      require(create.at("username") == "dummy-user-01", "the empty submission restarted the wrong account");
      server.prompt(greeter, client, "secret");
      require(server.request("post_auth_message_response").at("response") == "", "the empty submission was dropped");
      finish(server, greeter, client);
      return;
    }
    if (stage == "idle-switch") {
      type(greeter, "must-not-leak");
      selectUser(greeter, 1, "dummy-user-01");
      focusOutput(0);
      submit(greeter, "new-account-token");
      require(server.request("create_session").at("username") == "dummy-user-01", "idle user selection did not mirror");
      server.prompt(greeter, client, "secret");
      require(
          server.request("post_auth_message_response").at("response") == "new-account-token",
          "unsent password survived a change of account"
      );
      finish(server, greeter, client);
      return;
    }
    submit(greeter, "old-account-token");
    require(server.request("create_session").at("username") == "user-switch-test", "wrong initial account");

    if (stage != "create-pending" && stage != "create-info") {
      server.prompt(greeter, client, "secret");
      require(
          server.request("post_auth_message_response").at("response") == "old-account-token", "wrong initial credential"
      );
    }
    if (stage == "prompt-waiting" || stage == "cancel-reselect" || stage == "reselect-before-ack") {
      server.prompt(greeter, client, "secret");
      server.noRequest();
    }
    if (stage == "handoff") {
      server.reply(greeter, client, {{"type", "success"}});
      server.request("start_session");
    }
    if (stage == "error-cancel-pending") {
      server.reply(
          greeter, client, {{"type", "error"}, {"error_type", "auth_error"}, {"description", "Old account failure"}}
      );
      server.request("cancel_session");
    }

    selectUser(greeter, (stage == "same-output" || stage == "reselect-before-ack") ? 0 : 1, "dummy-user-01");
    if (stage == "handoff") {
      server.noRequest();
      server.reply(greeter, client, {{"type", "success"}});
      const auto before = eventLoopIterations.load();
      pump(greeter, client);
      require(eventLoopIterations.load() == before, "account change swallowed the terminal handoff");
      return;
    }
    if (stage != "prompt-waiting" && stage != "cancel-reselect" && stage != "error-cancel-pending"
        && stage != "reselect-before-ack") {
      server.noRequest();
      focusOutput(0);
      submit(greeter, "queued-account-token");
      server.noRequest();
      if (stage == "create-pending") {
        server.prompt(greeter, client, "secret");
      } else if (stage == "create-info" || stage == "old-info") {
        server.prompt(greeter, client, "info");
      } else if (stage == "old-error") {
        server.reply(
            greeter, client, {{"type", "error"}, {"error_type", "auth_error"}, {"description", "Old account failure"}}
        );
      } else {
        server.reply(greeter, client, {{"type", "success"}});
      }
    }
    if (stage != "error-cancel-pending") {
      server.request("cancel_session");
    }
    if (stage == "cancel-reselect") {
      selectUser(greeter, 0, "dummy-user-02");
      server.noRequest();
    }
    if (stage == "reselect-before-ack") {
      // Reselecting before the ack keeps ownership here; the other display's
      // submission is carried instead.
      focusOutput(1);
      submit(greeter, "carried-from-second-display");
      server.noRequest();
      server.reply(greeter, client, {{"type", "success"}});
      const auto create = server.request("create_session");
      require(create.at("username") == "dummy-user-01", "reselection before the cancel ack lost the account");
      server.prompt(greeter, client, "secret");
      require(server.request("post_auth_message_response").at("response") == "carried-from-second-display",
          "the submission from the second display did not reach the restarted conversation");
      finish(server, greeter, client);
      return;
    }
    // Stages that skipped the pre-drain submit arm their credential here;
    // deferred stages already hold it from before the stale reply. The other
    // output cannot begin auth; its submission joins the owner's attempt.
    if (stage == "prompt-waiting" || stage == "cancel-reselect" || stage == "error-cancel-pending") {
      focusOutput(0);
      submit(greeter, "queued-account-token");
      server.noRequest();
    }
    focusOutput(1);
    submit(greeter, "carried-from-second-display");
    server.noRequest();
    if (stage == "cancel-error") {
      server.reply(
          greeter, client, {{"type", "error"}, {"error_type", "error"}, {"description", "Cancellation failed"}}
      );
      server.disconnected();
      return;
    }
    server.reply(greeter, client, {{"type", "success"}});

    const auto create = server.request("create_session");
    require(
        create.at("username") == (stage == "cancel-reselect" ? "dummy-user-02" : "dummy-user-01"),
        "new login used the previous account"
    );
    server.prompt(greeter, client, "secret");
    require(
        server.request("post_auth_message_response").at("response") == "carried-from-second-display",
        "the latest submission, queued on the second display, did not reach the new login"
    );
    finish(server, greeter, client);
  }
} // namespace

// Observe production Wayland listeners to inject input through the real seat;
// keep application state private and forward all listener registrations.
extern "C" int __real_wl_proxy_add_listener(wl_proxy*, void (**)(void), void*);
extern "C" int __wrap_wl_proxy_add_listener(wl_proxy* proxy, void (**implementation)(void), void* data) {
  const char* name = wl_proxy_get_class(proxy);
  if (std::strcmp(name, "xdg_surface") == 0) {
    windows.push_back(static_cast<GreeterWindow*>(data));
  } else if (std::strcmp(name, "wl_seat") == 0) {
    seat = static_cast<WaylandSeat*>(data);
  }
  return __real_wl_proxy_add_listener(proxy, implementation, data);
}

// The event loop requests the display fd once per iteration. Fortified libc
// builds can route poll through a different symbol.
extern "C" int __real_wl_display_get_fd(wl_display* display);
extern "C" int __wrap_wl_display_get_fd(wl_display* display) {
  ++eventLoopIterations;
  return __real_wl_display_get_fd(display);
}

int main(int argc, char** argv) {
  try {
    require(argc == 2, "test stage is required");
    testSwitch(argv[1]);
    std::puts("user switch: cancellation and account isolation passed");
    return 0;
  } catch (const std::exception& error) {
    std::fprintf(stderr, "user switch: %s\n", error.what());
    return 1;
  }
}
