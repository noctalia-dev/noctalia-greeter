#pragma once

#include "config/config_types.h"
#include "greetd/greetd_client.h"
#include "greeter/appearance_config.h"
#include "greeter/greeter_sessions.h"
#include "render/animation/animation_manager.h"
#include "render/core/color.h"
#include "render/core/texture_handle.h"
#include "render/core/wallpaper_types.h"
#include "render/scene/input_dispatcher.h"
#include "render/scene/node.h"

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <sys/types.h>
#include <vector>

class Box;
class Button;
class Glyph;
class GreeterWindow;
class Input;
class SearchField;
class Scrollbar;
class InputArea;
class Label;
class RenderContext;
class ImageNode;
class RectNode;
class WallpaperNode;

class GreeterSurface {
public:
  GreeterSurface();
  ~GreeterSurface();

  void initialize(RenderContext* context);

  void setWindow(GreeterWindow* window);
  void setBoundOutputName(std::string outputName);
  void setWallpaperSpanParams(const WallpaperSpanParams& params);
  void setGreetdClient(GreetdClient* client);
  // Start PAM right away so pam_fprintd can scan without pressing Enter first.
  void startFingerprintAuth();
  void setUsername(const std::string& username);
  void setOnExitRequested(std::function<void()> callback);
  void setOnStateChanged(std::function<void(GreeterSurface*)> callback);
  void setOnUserSelectionRequested(std::function<bool()> callback);
  void setOnAuthBeginRequested(std::function<bool(GreeterSurface*)> callback);
  void setOnAuthEnded(std::function<void(GreeterSurface*)> callback);
  // A password was submitted here while another display owns the attempt.
  void setOnAuthInputForwarded(std::function<bool(GreeterSurface*)> callback);
  void setOnAuthInteractivityChanged(std::function<void(GreeterSurface*)> callback);
  void setOnGreetdTransportError(std::function<void(const GreetdError&)> callback);
  void setKeyboardOwner(bool owner) noexcept;

  void mirrorAuthStatusFrom(const GreeterSurface& other);
  void mirrorStateFrom(const GreeterSurface& other);

  // Drive the greetd auth conversation forward when its socket is readable.
  void onGreetdReadable();
  // Fail closed without sending another request when the shared greetd backend
  // can no longer make progress.
  void setGreetdUnavailable(std::string_view reason);
  // Prevent this surface from starting a second conversation on the shared
  // greetd connection while another output owns authentication. ownerBusy
  // mirrors the owner's state, which this surface cannot observe.
  void setSharedAuthBlocked(bool blocked, bool ownerBusy = false);
  // Apply a password submitted on another display.
  [[nodiscard]] bool acceptAuthInputFrom(const GreeterSurface& source);
  // True while a request in flight disables password input.
  [[nodiscard]] bool authInputBusy() const noexcept;
  // Cancel before changing the shared account selection. Keep ownership until
  // the cancel reply; refuse changes once the session handoff has started.
  [[nodiscard]] bool cancelAuthentication();
  // True while this surface is mid-conversation with greetd.
  [[nodiscard]] bool authInProgress() const noexcept { return m_authenticating; }
  // Text currently shown on this surface's status line.
  [[nodiscard]] const std::string& statusText() const noexcept { return m_status; }

  // The user whose open session a fingerprint may unlock right now: on the password step (not the one
  // that sets a first password), with a session open on this seat.
  [[nodiscard]] std::optional<std::string> fingerprintCandidate() const;
  // A line from the fingerprint unlock command (see FingerprintHelper), or "" once it is over.
  void setFingerprintEvent(const std::string& event);
  // Reads again who has a session open (the seat came back to this greeter, sessions may have ended).
  void refreshOpenSessions();

  void onPointerLeave();
  void onPointerEvent(float x, float y, std::uint32_t button, bool pressed);
  void onPointerMotion(float x, float y);
  void onPointerAxis(float x, float y, std::uint32_t axis, float axisLines);
  void onKeyEvent(std::uint32_t sym, std::uint32_t utf32, std::uint32_t modifiers, bool pressed, bool preedit);

  void onThemeChanged();
  [[nodiscard]] bool handleNavigationKey(std::uint32_t sym, std::uint32_t utf32, std::uint32_t modifiers);
  void requestLayout();
  void requestRedraw();
  void flushDeferredFrameRequests();

  void prepareFrame(std::uint32_t width, std::uint32_t height, bool needsLayout);
  // Refreshes the wall-clock labels once per second. Returns true when their
  // contents changed and a new layout is needed.
  [[nodiscard]] bool updateClock();

  void setOutputViewport(float x, float y, float width, float height);
  void clearOutputViewport();

  [[nodiscard]] Node* sceneRoot() noexcept { return &m_root; }
  [[nodiscard]] bool animating() const noexcept { return m_animations.hasActive(); }

private:
  void notifyStateChanged();
  [[nodiscard]] bool pointerInViewport(float x, float y) const;
  void syncScaledTypography();
  void layoutScene(std::uint32_t width, std::uint32_t height);
  void tryAuthenticate();
  [[nodiscard]] bool submitPassword(const std::string& password);
  void handleGreetdResponse(const GreetdResponse& response);
  void handleAuthMessage(const GreetdAuthMessage& message);
  void postAuthResponse(const std::string& data);
  // Disable the password field and login button while a request is in flight.
  void syncAuthInteractivity();
  void beginSessionStart();
  void onAuthError(const GreetdError& error);
  void reportGreetdTransportError(const GreetdError& error);
  [[nodiscard]] bool resetAuthSession();
  void clearPasswordInput();
  void updateStatus(const std::string& text, bool isError);
  void toggleUserMenu();
  void openUserMenu();
  void toggleSessionMenu();
  void toggleSchemeMenu();
  void closeMenus();
  void closeMenusAndRestoreFocus();
  // Password field while the password step is up, else null. Selector menus hand
  // focus back here so typing can resume without a manual Shift+Tab.
  [[nodiscard]] InputArea* menuReturnFocusTarget() const;
  void selectSession(std::size_t index);
  void selectScheme(std::size_t index);
  void runBackAction();
  void rebuildFocusRing();
  void applySelectorBoxStyle(Box* box, const InputArea* area);
  void syncPanelSessionChrome();
  void syncPanelUserChrome();
  [[nodiscard]] float measureIconSelectorWidth(Glyph* icon, Glyph* chevron) const;
  void layoutSelector(Box* box, Glyph* icon, Glyph* chevron, InputArea* area, float x, float y, float w, float h);
  void layoutPanelUserSelector(float x, float y, float w, float h);
  void layoutPanelSessionSelector(float x, float y, float w, float h);
  void layoutPowerButtons(float ox, float oy, float sw, float sh);
  void
  layoutClock(float ox, float oy, float sw, float sh, float panelX, float panelY, float panelWidth, float panelHeight);
  void commitImmediateFrame(bool layout);
  void setFocusIndex(std::ptrdiff_t index);
  void syncFocusIndexFromFocused();
  [[nodiscard]] std::ptrdiff_t defaultFocusIndex() const;
  void moveFocus(int delta);
  void activateFocused();
  [[nodiscard]] bool menuOpen() const noexcept;
  void moveMenuHighlight(int delta);
  void activateMenuHighlight();
  void ensureUserMenuHighlightVisible();
  void scrollUserMenu(int delta);
  [[nodiscard]] bool pointerInUserMenuScrollArea(float x, float y) const;
  struct MenuScroll {
    std::size_t offset = 0;
    std::size_t visibleCount = 0;
    Scrollbar* bar = nullptr;
  };
  [[nodiscard]] MenuScroll* activeMenuScroll();
  void scrollSelectorMenu(int delta);
  void applyMenuHighlight();
  void buildMenu(
      const std::vector<std::string>& names, std::size_t selected, Box* anchor, bool upward, bool rightAlign, int zBase,
      Box*& panelOut, std::vector<Box*>& rows, std::vector<Label*>& labels, std::vector<InputArea*>& areas,
      MenuScroll& scroll, std::function<void(std::size_t)> onSelect
  );
  void rebuildUserMenu();
  void refreshUserMenuRows();
  void layoutUserMenuSearchField(float x, float y, float w, float h);
  void rebuildSessionMenu();
  void rebuildSchemeMenu();
  void clearUserMenu();
  void clearUserMenuRows();
  void clearSessionMenu();
  void clearSchemeMenu();
  void enterPasswordStep(std::size_t userIndex);
  [[nodiscard]] bool handleUserMenuSearchKey(std::uint32_t sym, bool preedit);
  void applyInitialUserSelection();
  void loadPreferences();
  void reconcileKeyboardFocus();
  [[nodiscard]] bool ownsInputArea(const InputArea* area) const;
  [[nodiscard]] bool showsUserDropdown() const noexcept;
  void savePreferences() const;
  void buildSchemeNames();
  void applyScheme(std::size_t schemeIndex);
  void applyConfiguredWallpaper();
  void clearWallpaperDisplay();
  [[nodiscard]] bool isSyncedScheme(std::size_t schemeIndex) const;
  [[nodiscard]] std::optional<std::size_t> findSchemeIndex(std::string_view name) const;
  void syncWallpaperTexture();
  void syncHeaderUserAvatar(class Renderer& renderer, float size, float panelX, float panelWidth, float headerY);

  // Nodes unregister animations while being destroyed, so the manager must
  // outlive the entire scene tree (members are destroyed in reverse order).
  AnimationManager m_animations;
  Node m_root;
  GreeterWindow* m_window = nullptr;
  RenderContext* m_renderContext = nullptr;
  GreetdClient* m_greetdClient = nullptr;
  InputDispatcher m_inputDispatcher;
  std::function<void(GreeterSurface*)> m_onStateChanged;

  WallpaperNode* m_wallpaper = nullptr;
  RectNode* m_letterbox = nullptr;
  Node* m_backdrop = nullptr;
  float m_viewportX = 0.0f;
  float m_viewportY = 0.0f;
  float m_viewportWidth = 0.0f;
  float m_viewportHeight = 0.0f;
  bool m_outputViewportActive = false;
  Node* m_brandPane = nullptr;
  ImageNode* m_bottomBrandLogo = nullptr;
  Glyph* m_headerUserGlyph = nullptr;
  ImageNode* m_headerUserAvatar = nullptr;
  Label* m_brandTitleLabel = nullptr;
  Label* m_brandSubtitleLabel = nullptr;
  Label* m_formSubtitleLabel = nullptr;
  Node* m_panelDivider = nullptr;
  Box* m_loginPanel = nullptr;
  Box* m_userSelectBox = nullptr;
  Glyph* m_userSelectIcon = nullptr;
  Label* m_userSelectLabel = nullptr;
  Glyph* m_userSelectGlyph = nullptr;
  InputArea* m_userSelectArea = nullptr;
  Box* m_sessionSelectBox = nullptr;
  Glyph* m_sessionSelectIcon = nullptr;
  Label* m_sessionSelectLabel = nullptr;
  Glyph* m_sessionSelectGlyph = nullptr;
  InputArea* m_sessionSelectArea = nullptr;
  Box* m_schemeSelectBox = nullptr;
  Glyph* m_schemeSelectIcon = nullptr;
  Label* m_schemeSelectLabel = nullptr;
  Glyph* m_schemeSelectGlyph = nullptr;
  InputArea* m_schemeSelectArea = nullptr;
  Input* m_passwordField = nullptr;
  Button* m_loginButton = nullptr;
  Button* m_backButton = nullptr;
  Label* m_statusLabel = nullptr;
  // Left of the password field while the fingerprint of the selected user can unlock their session.
  Glyph* m_fingerprintGlyph = nullptr;
  // After the name on the password step: this user has a session open.
  Glyph* m_subtitleLockGlyph = nullptr;
  enum class FingerprintCue { Hidden, Ready, Error, Off };
  FingerprintCue m_fingerprintCue = FingerprintCue::Hidden;
  // The status line currently shows a fingerprint message (replaced by the next one, kept otherwise).
  bool m_statusFromFingerprint = false;
  // Users with a session open on this seat (logind), looked up with the user list.
  // Users with a session to go back to on this seat, and how many (see greeter::openSessionUsers).
  std::map<std::string, std::size_t> m_openSessionUsers;
  RectNode* m_configErrorBanner = nullptr;
  Label* m_configErrorHeading = nullptr;
  Label* m_configErrorLabel = nullptr;
  Label* m_clockTimeLabel = nullptr;
  Label* m_clockDateLabel = nullptr;
  Button* m_shutdownButton = nullptr;
  Button* m_rebootButton = nullptr;
  Button* m_firmwareButton = nullptr;
  bool m_canRebootToFirmware = false;

  bool m_allowEmptyPassword = false;
  bool m_autoStartPam = false;

  // greetd replies in request order, so m_pendingReplies (a FIFO of these) tells
  // which request each reply answers.
  enum class AuthRequest {
    CreateSession,
    PostAuthData,
    StartSession,
    Cancel,
  };

  [[nodiscard]] bool awaitingReply() const noexcept { return !m_pendingReplies.empty(); }

  // Live conversation: session created or a reply (incl. cancel ack) outstanding.
  [[nodiscard]] bool authSessionLive() const noexcept { return m_authSessionStarted || awaitingReply(); }

  // Cancel intended but not yet acked (deferred or queued); input stays live.
  [[nodiscard]] bool cancelRequested() const noexcept {
    return m_authCancelRequested || (!m_pendingReplies.empty() && m_pendingReplies.front() == AuthRequest::Cancel);
  }

  std::string m_username;
  std::string m_password;
  std::string m_status;
  bool m_statusIsError = false;
  bool m_authenticating = false;
  bool m_greetdUnavailable = false;
  bool m_sharedAuthBlocked = false;
  bool m_ownerAuthBusy = false;
  bool m_authSessionStarted = false;
  bool m_authCancelRequested = false;
  bool m_secretPromptWaiting = false; // greetd wants secret input from the user
  bool m_hasPendingResponse = false;  // user-supplied input armed for next prompt
  bool m_fingerprintAuth = false;     // session started without input; scanning fingerprint
  bool m_restartFingerprintAfterCancel = false;
  std::string m_pendingResponse;
  std::deque<AuthRequest> m_pendingReplies;
  std::function<void()> m_onExitRequested;
  std::function<bool()> m_onUserSelectionRequested;
  std::function<bool(GreeterSurface*)> m_onAuthBeginRequested;
  std::function<void(GreeterSurface*)> m_onAuthEnded;
  std::function<bool(GreeterSurface*)> m_onAuthInputForwarded;
  std::function<void(GreeterSurface*)> m_onAuthInteractivityChanged;
  std::function<void(const GreetdError&)> m_onGreetdTransportError;
  TextureHandle m_brandLogoTexture{};
  TextureHandle m_headerAvatarTexture{};
  TextureHandle m_wallpaperTexture{};
  std::string m_loadedHeaderAvatarPath;
  int m_loadedHeaderAvatarPixelSize = 0;
  std::string m_boundOutputName;
  std::string m_wallpaperPath;
  WallpaperFillMode m_wallpaperFillMode = WallpaperFillMode::Crop;
  Color m_wallpaperFillColor = rgba(0.0f, 0.0f, 0.0f, 0.0f);
  float m_wallpaperBlur = 0.0f;
  float m_wallpaperTint = 0.0f;
  WallpaperSpanParams m_wallpaperSpanParams;
  bool m_wallpaperDirty = false;
  bool m_hasWallpaper = false;
  bool m_hideLogo = false;
  // UI element positioning: "hidden", "bottom-left", "bottom-right", "top-left", "top-right"
  std::string m_powerButtonsPosition;
  std::string m_schemeSelectorPosition;
  bool m_clockEnabled = true;
  std::string m_clockPosition = "above-panel";
  std::string m_clockTimeFormat = "{:%H:%M}";
  std::string m_clockDateFormat = "%A, %x";
  float m_clockTimeFontSize = 48.0f;
  float m_clockDateFontSize = 14.0f;
  std::optional<std::int64_t> m_lastClockSecond;
  std::chrono::steady_clock::time_point m_lastAnimTick{};
  bool m_animTickInitialized = false;
  bool m_inInputDispatch = false;
  bool m_inLayout = false;
  bool m_deferredLayoutRequest = false;
  bool m_deferredRedrawRequest = false;

  struct Focusable {
    InputArea* area = nullptr;
    std::function<void()> activate;
  };
  std::vector<Focusable> m_focusRing;
  std::ptrdiff_t m_focusIndex = -1;
  std::ptrdiff_t m_menuHighlight = -1;
  bool m_initialFocusDone = false;
  bool m_isKeyboardOwner = false;

  std::vector<std::string> m_users;
  std::vector<uid_t> m_userUids;
  std::vector<std::string> m_userIconPaths;
  std::vector<greeter::SessionOption> m_sessions;
  std::size_t m_selectedUser = 0;
  std::size_t m_selectedSession = 0;
  bool m_userMenuOpen = false;
  bool m_sessionMenuOpen = false;
  bool m_schemeMenuOpen = false;
  bool m_passwordVisible = false;
  Box* m_userMenuPanel = nullptr;
  SearchField* m_userMenuSearchField = nullptr;
  Label* m_userMenuEmptyLabel = nullptr;
  std::vector<Glyph*> m_userMenuRowIcons;
  std::string m_userMenuSearchQuery;
  std::vector<std::size_t> m_userMenuFilteredIndices;
  std::size_t m_userMenuScrollOffset = 0;
  bool m_userMenuSearchFocusPending = false;
  Box* m_sessionMenuPanel = nullptr;
  MenuScroll m_sessionMenuScroll;
  MenuScroll m_schemeMenuScroll;
  float m_menuScrollRemainder = 0.0f;
  std::vector<Label*> m_userMenuLabels;
  std::vector<Glyph*> m_userMenuRowLocks;
  std::vector<InputArea*> m_userMenuAreas;
  std::vector<Box*> m_userMenuRows;
  std::vector<Label*> m_sessionMenuLabels;
  std::vector<InputArea*> m_sessionMenuAreas;
  std::vector<Box*> m_sessionMenuRows;
  Box* m_schemeMenuPanel = nullptr;
  std::vector<Label*> m_schemeMenuLabels;
  std::vector<InputArea*> m_schemeMenuAreas;
  std::vector<Box*> m_schemeMenuRows;
  std::vector<std::string> m_schemeNames;
  std::size_t m_selectedScheme = 0;
  std::optional<GreeterSyncedAppearance> m_syncedAppearance;
  std::optional<GreeterWallpaperAppearance> m_wallpaperAppearance;

  void loadUsers();
  void loadSessions();
  void refreshSelectionLabels();
};
