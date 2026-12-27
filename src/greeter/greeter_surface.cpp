#include "greeter/greeter_surface.h"

#include "accounts/accounts_icon.h"
#include "core/key_modifiers.h"
#include "core/key_symbols.h"
#include "core/log.h"
#include "core/resource_paths.h"
#include "greeter/appearance_config.h"
#include "greeter/appearance_sync.h"
#include "greeter/greeter_config_store.h"
#include "greeter/greeter_preferences.h"
#include "greeter/greeter_sessions.h"
#include "greeter/greeter_window.h"
#include "greeter/open_sessions.h"
#include "greeter/power_actions.h"
#include "render/core/renderer.h"
#include "render/core/texture_manager.h"
#include "render/render_context.h"
#include "render/scene/image_node.h"
#include "render/scene/input_area.h"
#include "render/scene/input_dispatcher.h"
#include "render/scene/node.h"
#include "render/scene/rect_node.h"
#include "render/scene/wallpaper_node.h"
#include "theme/builtin_palettes.h"
#include "time/time_format.h"
#include "ui/controls/box.h"
#include "ui/controls/button.h"
#include "ui/controls/glyph.h"
#include "ui/controls/input.h"
#include "ui/controls/label.h"
#include "ui/controls/scrollbar.h"
#include "ui/controls/search_field.h"
#include "ui/palette.h"
#include "ui/style.h"

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <linux/input-event-codes.h>
#include <nlohmann/json.hpp>
#include <pwd.h>
#include <sstream>
#include <sys/types.h>
#include <unordered_set>
#include <wayland-client.h>

namespace {
  constexpr Logger kLog("greeter-surface");
  constexpr const char* kAuthCancelStatus = "Waiting for the previous login attempt to finish...";
  constexpr float kHeaderUserIconBase = 64.0f;
  constexpr float kHeaderAvatarBorderScale = 2.0f;
  // Blur taps at quarter resolution; matches the shader's 40-tap cap.
  constexpr float kWallpaperMaxBlurRadius = 40.0f;

  Button::ButtonStateColors
  makePaletteState(ColorRole bg, std::optional<ColorRole> border, ColorRole label, float alpha = 1.0f) {
    return Button::ButtonStateColors{
        colorSpecFromRole(bg, alpha),
        border.has_value() ? colorSpecFromRole(*border, alpha) : clearColorSpec(),
        colorSpecFromRole(label, alpha),
    };
  }

  Button::ButtonPalette powerButtonPalette(ColorRole hover, ColorRole onHover) {
    return Button::ButtonPalette{
        .borderWidth = Style::borderWidth(),
        .normal = makePaletteState(ColorRole::Surface, ColorRole::Outline, ColorRole::OnSurface, 0.78f),
        .hover = makePaletteState(hover, std::nullopt, onHover),
        .pressed = makePaletteState(hover, hover, onHover),
        .disabled = makePaletteState(ColorRole::Surface, ColorRole::Outline, ColorRole::OnSurface, 0.40f),
        .selected = std::nullopt,
    };
  }

  constexpr std::size_t kUserDropdownMaxVisibleRows = 8;
  constexpr std::size_t kSelectorMenuMaxVisibleRows = 8;
  constexpr std::string_view kPasswordPlaceholder = "Type password";
  constexpr std::string_view kPasswordOrFingerprintPlaceholder = "Password or fingerprint";
  const float kUserMenuPadding = Style::spaceSm();
  const float kUserMenuRowGap = Style::spaceXs();
  const float kUserMenuRowIconGap = Style::spaceSm();

  [[nodiscard]] bool isTextEditKey(std::uint32_t sym, std::uint32_t utf32, std::uint32_t modifiers) {
    if (utf32 >= 0x20U && utf32 != 0x7FU) {
      return true;
    }
    if (KeySymbol::isBackspace(sym)
        || KeySymbol::isDelete(sym)
        || KeySymbol::isLeft(sym)
        || KeySymbol::isRight(sym)
        || KeySymbol::isHome(sym)
        || KeySymbol::isEnd(sym)) {
      return true;
    }
    const bool ctrl = (modifiers & KeyMod::Ctrl) != 0;
    return ctrl
        && (sym == 'a'
            || sym == 'A'
            || sym == XKB_KEY_a
            || sym == XKB_KEY_A
            || sym == 'c'
            || sym == 'C'
            || sym == XKB_KEY_c
            || sym == XKB_KEY_C
            || sym == 'v'
            || sym == 'V'
            || sym == XKB_KEY_v
            || sym == XKB_KEY_V
            || sym == 'x'
            || sym == 'X'
            || sym == XKB_KEY_x
            || sym == XKB_KEY_X
            || sym == 'u'
            || sym == 'U'
            || sym == XKB_KEY_u
            || sym == XKB_KEY_U);
  }

  void appendDummyUsers(std::vector<std::string>& users, std::vector<uid_t>& uids) {
    const char* dummyEnv = std::getenv("NOCTALIA_GREETER_DUMMY_USERS");
    if (dummyEnv == nullptr) {
      return;
    }

    std::size_t count = 15;
    if (dummyEnv[0] != '\0') {
      char* end = nullptr;
      const unsigned long parsed = std::strtoul(dummyEnv, &end, 10);
      if (end != dummyEnv && parsed > 0) {
        count = static_cast<std::size_t>(parsed);
      }
    }

    for (std::size_t i = 0; i < count; ++i) {
      char name[32];
      std::snprintf(name, sizeof(name), "dummy-user-%02zu", i + 1);
      users.push_back(name);
      uids.push_back(static_cast<uid_t>(60'000U + i));
    }
  }

  [[nodiscard]] bool matchesUserFilter(std::string_view user, std::string_view query) {
    if (query.empty()) {
      return true;
    }

    std::string loweredUser;
    loweredUser.reserve(user.size());
    for (const char ch : user) {
      loweredUser.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(ch))));
    }

    std::string loweredQuery;
    loweredQuery.reserve(query.size());
    for (const char ch : query) {
      loweredQuery.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(ch))));
    }

    return loweredUser.find(loweredQuery) != std::string::npos;
  }

  [[nodiscard]] std::vector<std::size_t>
  filterUserIndices(const std::vector<std::string>& users, std::string_view query) {
    std::vector<std::size_t> indices;
    indices.reserve(users.size());
    for (std::size_t i = 0; i < users.size(); ++i) {
      if (matchesUserFilter(users[i], query)) {
        indices.push_back(i);
      }
    }
    return indices;
  }

  bool parseColorWallpaperPath(std::string_view path, Color& out) {
    constexpr std::string_view kPrefix = "color:";
    if (!path.starts_with(kPrefix)) {
      return false;
    }
    return tryParseHexColor(path.substr(kPrefix.size()), out);
  }

} // namespace

GreeterSurface::GreeterSurface() = default;

GreeterSurface::~GreeterSurface() {
  if (m_renderContext != nullptr) {
    if (m_brandLogoTexture.id != 0) {
      m_renderContext->textureManager().unload(m_brandLogoTexture);
    }
    if (m_wallpaperTexture.id != 0) {
      m_renderContext->textureManager().unload(m_wallpaperTexture);
    }
  }
}

void GreeterSurface::initialize(RenderContext* context) {
  m_renderContext = context;

  auto letterbox = std::make_unique<RectNode>();
  m_letterbox = letterbox.get();
  m_letterbox->setZIndex(-1);
  m_letterbox->setHitTestVisible(false);
  m_letterbox->setVisible(false);
  m_letterbox->setStyle(
      RoundedRectStyle{
          .fill = rgba(0.0f, 0.0f, 0.0f, 1.0f),
          .fillMode = FillMode::Solid,
      }
  );
  m_root.addChild(std::move(letterbox));

  auto wallpaper = std::make_unique<WallpaperNode>();
  m_wallpaper = wallpaper.get();
  m_wallpaper->setZIndex(0);
  m_wallpaper->setSpan(m_wallpaperSpanParams);
  m_root.addChild(std::move(wallpaper));

  auto backdrop = std::make_unique<RectNode>();
  backdrop->setStyle(
      RoundedRectStyle{
          .fill = colorForRole(ColorRole::Surface),
          .fillMode = FillMode::Solid,
      }
  );
  m_backdrop = backdrop.get();
  m_backdrop->setZIndex(1);
  m_root.addChild(std::move(backdrop));

  auto bottomLogo = std::make_unique<ImageNode>();
  bottomLogo->setFitMode(ImageFitMode::Contain);
  bottomLogo->setHitTestVisible(false);
  bottomLogo->setZIndex(2);
  m_bottomBrandLogo = bottomLogo.get();
  m_root.addChild(std::move(bottomLogo));

  auto clockTime = std::make_unique<Label>();
  clockTime->setFontSize(Style::scaled(m_clockTimeFontSize));
  clockTime->setTextAlign(TextAlign::Center);
  clockTime->setColor(colorForRole(ColorRole::OnSurface));
  clockTime->setVisible(false);
  m_clockTimeLabel = clockTime.get();
  m_clockTimeLabel->setZIndex(5);
  m_root.addChild(std::move(clockTime));

  auto clockDate = std::make_unique<Label>();
  clockDate->setFontSize(Style::scaled(m_clockDateFontSize));
  clockDate->setTextAlign(TextAlign::Center);
  clockDate->setColor(colorForRole(ColorRole::OnSurfaceVariant));
  clockDate->setVisible(false);
  m_clockDateLabel = clockDate.get();
  m_clockDateLabel->setZIndex(5);
  m_root.addChild(std::move(clockDate));

  auto formSubtitle = std::make_unique<Label>();
  formSubtitle->setFontSize(Style::fontSizeTitle());
  formSubtitle->setBold(true);
  formSubtitle->setColor(colorForRole(ColorRole::OnSurfaceVariant));
  m_formSubtitleLabel = formSubtitle.get();
  m_formSubtitleLabel->setZIndex(6);
  m_root.addChild(std::move(formSubtitle));

  auto brandPane = std::make_unique<RectNode>();
  brandPane->setStyle(
      RoundedRectStyle{
          .fill = colorForRole(ColorRole::Surface, 0.95f),
          .fillMode = FillMode::Solid,
      }
  );
  m_brandPane = brandPane.get();
  m_brandPane->setZIndex(5);
  m_root.addChild(std::move(brandPane));

  auto headerGlyph = std::make_unique<Glyph>();
  headerGlyph->setGlyph("user");
  headerGlyph->setGlyphSize(Style::scaled(kHeaderUserIconBase));
  headerGlyph->setColor(colorForRole(ColorRole::OnSurface));
  headerGlyph->setHitTestVisible(false);
  m_headerUserGlyph = headerGlyph.get();
  m_headerUserGlyph->setZIndex(7);
  m_root.addChild(std::move(headerGlyph));

  auto headerAvatar = std::make_unique<ImageNode>();
  headerAvatar->setFitMode(ImageFitMode::Cover);
  headerAvatar->setHitTestVisible(false);
  headerAvatar->setVisible(false);
  m_headerUserAvatar = headerAvatar.get();
  m_headerUserAvatar->setZIndex(7);
  m_root.addChild(std::move(headerAvatar));

  auto brandTitle = std::make_unique<Label>();
  brandTitle->setText("");
  brandTitle->setFontSize(30.0f);
  brandTitle->setBold(true);
  brandTitle->setColor(colorForRole(ColorRole::OnSurface));
  m_brandTitleLabel = brandTitle.get();
  m_brandTitleLabel->setZIndex(7);
  m_root.addChild(std::move(brandTitle));

  auto brandSubtitle = std::make_unique<Label>();
  brandSubtitle->setText("");
  brandSubtitle->setFontSize(12.0f);
  brandSubtitle->setColor(colorForRole(ColorRole::OnSurfaceVariant));
  m_brandSubtitleLabel = brandSubtitle.get();
  m_brandSubtitleLabel->setZIndex(7);
  m_root.addChild(std::move(brandSubtitle));

  auto divider = std::make_unique<RectNode>();
  divider->setStyle(
      RoundedRectStyle{
          .fill = colorForRole(ColorRole::Outline, 0.90f),
          .fillMode = FillMode::Solid,
          .radius = 1.0f,
      }
  );
  m_panelDivider = divider.get();
  m_root.addChild(std::move(divider));

  auto panel = std::make_unique<Box>();
  m_loginPanel = panel.get();
  m_loginPanel->setZIndex(1);
  m_root.addChild(std::move(panel));

  auto pwField = std::make_unique<Input>();
  pwField->setPlaceholder(kPasswordPlaceholder);
  pwField->setPasswordMode(true);
  pwField->setControlHeight(Style::controlHeight());
  pwField->setOnChange([this](const std::string& value) { m_password = value; });
  pwField->setOnSubmit([this](const std::string&) { tryAuthenticate(); });
  m_passwordField = pwField.get();
  m_passwordField->setZIndex(6);
  m_root.addChild(std::move(pwField));

  auto userBox = std::make_unique<Box>();
  m_userSelectBox = userBox.get();
  m_userSelectBox->setZIndex(6);
  m_root.addChild(std::move(userBox));

  auto userIcon = std::make_unique<Glyph>();
  userIcon->setGlyph("user");
  userIcon->setGlyphSize(Style::fontSizeBody());
  userIcon->setColor(colorForRole(ColorRole::OnSurfaceVariant));
  userIcon->setHitTestVisible(false);
  m_userSelectIcon = userIcon.get();
  m_userSelectIcon->setZIndex(6);
  m_root.addChild(std::move(userIcon));

  auto userLabel = std::make_unique<Label>();
  userLabel->setFontSize(Style::fontSizeBody());
  m_userSelectLabel = userLabel.get();
  m_userSelectLabel->setZIndex(6);
  m_root.addChild(std::move(userLabel));

  auto userGlyph = std::make_unique<Glyph>();
  userGlyph->setGlyph("chevron-down");
  userGlyph->setGlyphSize(14.0f);
  m_userSelectGlyph = userGlyph.get();
  m_userSelectGlyph->setZIndex(6);
  m_root.addChild(std::move(userGlyph));

  auto userArea = std::make_unique<InputArea>();
  userArea->setFocusable(true);
  userArea->setOnPress([this](const InputArea::PointerData& data) {
    if (!data.pressed || data.button != BTN_LEFT || m_userMenuOpen) {
      return;
    }
    openUserMenu();
  });
  m_userSelectArea = userArea.get();
  m_userSelectArea->setZIndex(7);
  m_userSelectArea->setOnFocusChange([this](bool) {
    syncPanelUserChrome();
    requestRedraw();
  });
  m_root.addChild(std::move(userArea));

  auto userSearch = std::make_unique<SearchField>();
  userSearch->setPlaceholder("Search users…");
  userSearch->setFontSize(Style::fontSizeBody());
  userSearch->setVisible(false);
  userSearch->setOnChange([this](const std::string& value) {
    if (value == m_userMenuSearchQuery) {
      return;
    }
    m_userMenuSearchQuery = value;
    m_userMenuScrollOffset = 0;
    refreshUserMenuRows();
  });
  userSearch->setOnKeyDown([this](
                               std::uint32_t sym, std::uint32_t /*utf32*/, std::uint32_t /*modifiers*/, bool preedit
                           ) { return handleUserMenuSearchKey(sym, preedit); });
  m_userMenuSearchField = userSearch.get();
  m_userMenuSearchField->setZIndex(8);
  m_root.addChild(std::move(userSearch));

  auto sessionBox = std::make_unique<Box>();
  m_sessionSelectBox = sessionBox.get();
  m_sessionSelectBox->setZIndex(6);
  m_root.addChild(std::move(sessionBox));

  auto sessionIcon = std::make_unique<Glyph>();
  sessionIcon->setGlyph("device-desktop");
  sessionIcon->setGlyphSize(Style::fontSizeBody());
  sessionIcon->setColor(colorForRole(ColorRole::OnSurfaceVariant));
  sessionIcon->setHitTestVisible(false);
  m_sessionSelectIcon = sessionIcon.get();
  m_sessionSelectIcon->setZIndex(6);
  m_root.addChild(std::move(sessionIcon));

  auto sessionLabel = std::make_unique<Label>();
  sessionLabel->setFontSize(Style::fontSizeBody());
  m_sessionSelectLabel = sessionLabel.get();
  m_sessionSelectLabel->setZIndex(6);
  m_root.addChild(std::move(sessionLabel));

  auto sessionGlyph = std::make_unique<Glyph>();
  sessionGlyph->setGlyph("chevron-down");
  sessionGlyph->setGlyphSize(14.0f);
  m_sessionSelectGlyph = sessionGlyph.get();
  m_sessionSelectGlyph->setZIndex(6);
  m_root.addChild(std::move(sessionGlyph));

  auto sessionArea = std::make_unique<InputArea>();
  sessionArea->setFocusable(true);
  sessionArea->setOnClick([this](const InputArea::PointerData& data) {
    if (data.button != BTN_LEFT) {
      return;
    }
    toggleSessionMenu();
  });
  sessionArea->setOnEnter([this](const InputArea::PointerData&) {
    syncPanelSessionChrome();
    requestRedraw();
  });
  sessionArea->setOnLeave([this]() {
    syncPanelSessionChrome();
    requestRedraw();
  });
  m_sessionSelectArea = sessionArea.get();
  m_sessionSelectArea->setZIndex(7);
  m_sessionSelectArea->setOnFocusChange([this](bool) {
    syncPanelSessionChrome();
    requestRedraw();
  });
  m_root.addChild(std::move(sessionArea));

  auto schemeBox = std::make_unique<Box>();
  m_schemeSelectBox = schemeBox.get();
  m_schemeSelectBox->setZIndex(6);
  m_root.addChild(std::move(schemeBox));

  auto schemeIcon = std::make_unique<Glyph>();
  schemeIcon->setGlyph("palette");
  schemeIcon->setGlyphSize(Style::fontSizeBody());
  schemeIcon->setColor(colorForRole(ColorRole::OnSurfaceVariant));
  schemeIcon->setHitTestVisible(false);
  m_schemeSelectIcon = schemeIcon.get();
  m_schemeSelectIcon->setZIndex(6);
  m_root.addChild(std::move(schemeIcon));

  auto schemeLabel = std::make_unique<Label>();
  schemeLabel->setFontSize(Style::fontSizeBody());
  m_schemeSelectLabel = schemeLabel.get();
  m_schemeSelectLabel->setZIndex(6);
  m_root.addChild(std::move(schemeLabel));

  auto schemeGlyph = std::make_unique<Glyph>();
  schemeGlyph->setGlyph("chevron-down");
  schemeGlyph->setGlyphSize(14.0f);
  m_schemeSelectGlyph = schemeGlyph.get();
  m_schemeSelectGlyph->setZIndex(6);
  m_root.addChild(std::move(schemeGlyph));

  auto schemeArea = std::make_unique<InputArea>();
  schemeArea->setFocusable(true);
  schemeArea->setOnClick([this](const InputArea::PointerData& data) {
    if (data.button != BTN_LEFT) {
      return;
    }
    toggleSchemeMenu();
  });
  m_schemeSelectArea = schemeArea.get();
  m_schemeSelectArea->setZIndex(7);
  m_schemeSelectArea->setOnFocusChange([this](bool) {
    applySelectorBoxStyle(m_schemeSelectBox, m_schemeSelectArea);
    requestRedraw();
  });
  m_root.addChild(std::move(schemeArea));

  auto loginBtn = std::make_unique<Button>();
  loginBtn->setGlyph("arrow-right");
  loginBtn->setGlyphSize(16.0f);
  loginBtn->setVariant(ButtonVariant::Primary);
  loginBtn->setContentAlign(ButtonContentAlign::Center);
  loginBtn->setOnClick([this]() { tryAuthenticate(); });
  m_loginButton = loginBtn.get();
  m_loginButton->setZIndex(6);
  m_loginButton->setAnimationManager(nullptr);
  m_root.addChild(std::move(loginBtn));

  auto backBtn = std::make_unique<Button>();
  backBtn->setGlyph("arrow-left");
  backBtn->setGlyphSize(16.0f);
  backBtn->setCustomPalette(
      Button::ButtonPalette{
          .borderWidth = Style::borderWidth(),
          .normal = makePaletteState(ColorRole::SurfaceVariant, ColorRole::Outline, ColorRole::OnSurface),
          .hover = makePaletteState(ColorRole::Secondary, std::nullopt, ColorRole::OnSecondary),
          .pressed = makePaletteState(ColorRole::Primary, ColorRole::Primary, ColorRole::OnPrimary),
          .disabled = makePaletteState(ColorRole::SurfaceVariant, ColorRole::Outline, ColorRole::OnSurface, 0.55f),
          .selected = std::nullopt,
      }
  );
  backBtn->setContentAlign(ButtonContentAlign::Center);
  backBtn->setOnPress([this](float /*localX*/, float /*localY*/, bool pressed) {
    if (pressed) {
      runBackAction();
    }
  });
  m_backButton = backBtn.get();
  m_backButton->setZIndex(6);
  m_backButton->setAnimationManager(nullptr);
  m_root.addChild(std::move(backBtn));

  auto status = std::make_unique<Label>();
  status->setFontSize(Style::fontSizeCaption());
  status->setColor(colorForRole(ColorRole::OnSurfaceVariant));
  m_statusLabel = status.get();
  m_statusLabel->setZIndex(6);
  m_root.addChild(std::move(status));

  auto fingerprint = std::make_unique<Glyph>();
  fingerprint->setGlyph("fingerprint");
  fingerprint->setHitTestVisible(false);
  fingerprint->setVisible(false);
  m_fingerprintGlyph = fingerprint.get();
  m_fingerprintGlyph->setZIndex(6);
  m_root.addChild(std::move(fingerprint));

  auto subtitleLock = std::make_unique<Glyph>();
  subtitleLock->setGlyph("lock");
  subtitleLock->setHitTestVisible(false);
  subtitleLock->setVisible(false);
  m_subtitleLockGlyph = subtitleLock.get();
  m_subtitleLockGlyph->setZIndex(6);
  m_root.addChild(std::move(subtitleLock));

  auto configErrorBanner = std::make_unique<RectNode>();
  configErrorBanner->setHitTestVisible(false);
  configErrorBanner->setVisible(false);
  m_configErrorBanner = configErrorBanner.get();
  m_configErrorBanner->setZIndex(9);
  m_root.addChild(std::move(configErrorBanner));

  auto configErrorHeading = std::make_unique<Label>();
  configErrorHeading->setText("Configuration errors");
  configErrorHeading->setFontSize(Style::fontSizeCaption());
  configErrorHeading->setBold(true);
  configErrorHeading->setColor(colorForRole(ColorRole::Error));
  configErrorHeading->setVisible(false);
  m_configErrorHeading = configErrorHeading.get();
  m_configErrorHeading->setZIndex(10);
  m_root.addChild(std::move(configErrorHeading));

  auto configError = std::make_unique<Label>();
  configError->setFontSize(Style::fontSizeCaption());
  configError->setColor(colorForRole(ColorRole::OnSurface));
  configError->setMaxLines(4);
  configError->setVisible(false);
  m_configErrorLabel = configError.get();
  m_configErrorLabel->setZIndex(10);
  m_root.addChild(std::move(configError));

  m_canRebootToFirmware = power::canRebootToFirmwareSetup();

  const auto makePowerButton =
      [this](std::string_view icon, ColorRole hover, ColorRole onHover, std::function<void()> action) -> Button* {
    auto btn = std::make_unique<Button>();
    btn->setGlyph(icon);
    btn->setGlyphSize(18.0f);
    btn->setContentAlign(ButtonContentAlign::Center);
    btn->setCustomPalette(powerButtonPalette(hover, onHover));
    btn->setOnClick(std::move(action));
    btn->setZIndex(8);
    Button* ptr = btn.get();
    m_root.addChild(std::move(btn));
    return ptr;
  };

  m_shutdownButton = makePowerButton("power", ColorRole::Error, ColorRole::OnError, []() { power::powerOff(); });
  m_shutdownButton->setTooltip("Shut down");
  m_rebootButton = makePowerButton("reload", ColorRole::Secondary, ColorRole::OnSecondary, []() { power::reboot(); });
  m_rebootButton->setTooltip("Restart");
  if (m_canRebootToFirmware) {
    m_firmwareButton =
        makePowerButton("cpu", ColorRole::Secondary, ColorRole::OnSecondary, []() { power::rebootToFirmwareSetup(); });
    m_firmwareButton->setTooltip("Restart to UEFI firmware setup");
  }

  const auto applySyncedPowerButton = [](Button* button, std::string_view action, std::string_view fallbackTooltip) {
    if (button == nullptr) {
      return;
    }
    button->setVisible(power::hasSyncedAction(action));
    if (const auto glyph = power::syncedActionGlyph(action)) {
      button->setGlyph(*glyph);
    }
    if (const auto label = power::syncedActionLabel(action)) {
      button->setTooltip(*label);
    } else {
      button->setTooltip(fallbackTooltip);
    }
  };
  applySyncedPowerButton(m_shutdownButton, "shutdown", "Shut down");
  applySyncedPowerButton(m_rebootButton, "reboot", "Restart");

  m_root.setAnimationManager(&m_animations);
  // Keep state changes immediate to avoid hover flicker.
  for (Button* btn : {m_shutdownButton, m_rebootButton, m_firmwareButton}) {
    if (btn != nullptr) {
      btn->setAnimationManager(nullptr);
    }
  }
  m_inputDispatcher.setSceneRoot(&m_root);
  m_inputDispatcher.setCursorShapeCallback([](std::uint32_t serial, std::uint32_t shape) {
    (void)serial;
    (void)shape;
  });

  loadUsers();
  loadSessions();
  buildSchemeNames();
  loadPreferences();
  (void)updateClock();
  if (m_selectedScheme >= m_schemeNames.size()) {
    if (const auto fallback = findSchemeIndex("Noctalia")) {
      m_selectedScheme = *fallback;
    } else {
      m_selectedScheme = 0;
    }
  }
  applyScheme(m_selectedScheme);
  refreshSelectionLabels();
  applyInitialUserSelection();

  if (const auto& diagnostics = greeter::config::configDiagnostics(); !diagnostics.empty()) {
    const auto& diagnostic = diagnostics.front();
    std::ostringstream message;
    message << diagnostic.path.filename().string();
    if (diagnostic.line > 0) {
      message << ':' << diagnostic.line;
      if (diagnostic.column > 0) {
        message << ':' << diagnostic.column;
      }
    }
    message << ": " << diagnostic.message;
    if (diagnostics.size() > 1) {
      message << " (+" << diagnostics.size() - 1 << " more)";
    }
    m_configErrorLabel->setText(message.str());
    m_configErrorLabel->setVisible(true);
    m_configErrorHeading->setVisible(true);
    m_configErrorBanner->setVisible(true);
  }

  if (!m_hideLogo) {
    const auto logoPath = paths::assetPath("noctalia.svg");
    m_brandLogoTexture = m_renderContext->textureManager().loadFromFile(logoPath.string(), 1024, true);
    if (m_bottomBrandLogo != nullptr && m_brandLogoTexture.id != 0) {
      m_bottomBrandLogo->setTextureId(m_brandLogoTexture.id);
      m_bottomBrandLogo->setTextureSize(m_brandLogoTexture.width, m_brandLogoTexture.height);
      // Keep the multicolor brand artwork intact. Palette tinting, especially
      // with a light theme's dark on-surface color, crushes its colors.
      m_bottomBrandLogo->setTint(rgba(1.0f, 1.0f, 1.0f, 1.0f));
    } else {
      kLog.warn("failed loading logo texture from {}", logoPath.string());
    }
  }

  requestLayout();
}

void GreeterSurface::applyInitialUserSelection() {
  const auto initialUser = greeter::resolveInitialUserName(greeter::loadGreeterPreferences());
  if (initialUser.has_value()) {
    for (std::size_t i = 0; i < m_users.size(); ++i) {
      if (m_users[i] == *initialUser) {
        m_selectedUser = i;
        setUsername(m_users[i]);
        m_passwordVisible = true;
        m_password.clear();
        if (m_passwordField != nullptr) {
          m_passwordField->setValue("");
        }
        return;
      }
    }

    // Domain / FreeIPA users may be absent from the picker until cached; still
    // honor --user / [user].default so PAM can resolve them by name.
    m_users.push_back(*initialUser);
    m_userUids.push_back(0);
    m_userIconPaths.push_back("");
    m_selectedUser = m_users.size() - 1;
    setUsername(*initialUser);
    m_passwordVisible = true;
    m_password.clear();
    if (m_passwordField != nullptr) {
      m_passwordField->setValue("");
    }
    kLog.info("default_user '{}' not in user list; opening password step anyway", *initialUser);
    return;
  }

  if (m_users.size() == 1) {
    m_selectedUser = 0;
    setUsername(m_users.front());
    m_passwordVisible = true;
    m_password.clear();
    if (m_passwordField != nullptr) {
      m_passwordField->setValue("");
    }
    return;
  }

  m_passwordVisible = false;
}

bool GreeterSurface::showsUserDropdown() const noexcept { return m_users.size() > 1; }

void GreeterSurface::setKeyboardOwner(const bool owner) noexcept {
  m_isKeyboardOwner = owner;
  if (owner) {
    reconcileKeyboardFocus();
  }
}

bool GreeterSurface::ownsInputArea(const InputArea* area) const {
  if (area == nullptr) {
    return false;
  }
  for (const Node* node = area; node != nullptr; node = node->parent()) {
    if (node == &m_root) {
      return true;
    }
  }
  return false;
}

void GreeterSurface::reconcileKeyboardFocus() {
  InputArea* focused = InputArea::getFocused();
  if (focused != nullptr && ownsInputArea(focused)) {
    syncFocusIndexFromFocused();
    return;
  }

  if (m_passwordVisible && m_passwordField != nullptr && m_passwordField->inputArea() != nullptr) {
    m_inputDispatcher.setFocus(m_passwordField->inputArea());
    syncFocusIndexFromFocused();
    return;
  }

  if (!m_focusRing.empty()) {
    setFocusIndex(defaultFocusIndex());
  }
}

void GreeterSurface::setWindow(GreeterWindow* window) { m_window = window; }

void GreeterSurface::setGreetdClient(GreetdClient* client) { m_greetdClient = client; }

void GreeterSurface::startFingerprintAuth() {
  if (!m_autoStartPam
      || !m_passwordVisible
      || m_username.empty()
      || m_greetdClient == nullptr
      || m_greetdUnavailable
      || m_sharedAuthBlocked
      || m_authSessionStarted
      || awaitingReply()) {
    return;
  }
  if (m_onAuthBeginRequested && !m_onAuthBeginRequested(this)) {
    return;
  }
  kLog.info("greetd: create_session for '{}' (fingerprint)", m_username);
  if (!m_greetdClient->requestCreateSession(m_username)) {
    reportGreetdTransportError(
        m_greetdClient->lastError().value_or(GreetdError{GreetdErrorType::Error, "failed to send request"})
    );
    return;
  }
  m_authSessionStarted = true;
  m_fingerprintAuth = true;
  m_pendingReplies.push_back(AuthRequest::CreateSession);
  updateStatus("Waiting for fingerprint reader...", false);
  syncAuthInteractivity();
  commitImmediateFrame(false);
}

void GreeterSurface::setUsername(const std::string& username) { m_username = username; }

void GreeterSurface::setOnExitRequested(std::function<void()> callback) { m_onExitRequested = std::move(callback); }

void GreeterSurface::setOnStateChanged(std::function<void(GreeterSurface*)> callback) {
  m_onStateChanged = std::move(callback);
}

void GreeterSurface::setOnUserSelectionRequested(std::function<bool()> callback) {
  m_onUserSelectionRequested = std::move(callback);
}

void GreeterSurface::setOnAuthBeginRequested(std::function<bool(GreeterSurface*)> callback) {
  m_onAuthBeginRequested = std::move(callback);
}

void GreeterSurface::setOnAuthEnded(std::function<void(GreeterSurface*)> callback) {
  m_onAuthEnded = std::move(callback);
}

void GreeterSurface::setOnAuthInputForwarded(std::function<bool(GreeterSurface*)> callback) {
  m_onAuthInputForwarded = std::move(callback);
}

void GreeterSurface::setOnAuthInteractivityChanged(std::function<void(GreeterSurface*)> callback) {
  m_onAuthInteractivityChanged = std::move(callback);
}

void GreeterSurface::setOnGreetdTransportError(std::function<void(const GreetdError&)> callback) {
  m_onGreetdTransportError = std::move(callback);
}

void GreeterSurface::notifyStateChanged() {
  if (m_onStateChanged) {
    m_onStateChanged(this);
  }
}

void GreeterSurface::mirrorAuthStatusFrom(const GreeterSurface& other) {
  if (m_username == other.m_username && (m_status != other.m_status || m_statusIsError != other.m_statusIsError)) {
    updateStatus(other.m_status, other.m_statusIsError);
  }
}

void GreeterSurface::mirrorStateFrom(const GreeterSurface& other) {
  if (&other == this) {
    return;
  }

  const bool schemeChanged = m_selectedScheme != other.m_selectedScheme;
  if (m_username != other.m_username || m_passwordVisible != other.m_passwordVisible) {
    clearPasswordInput();
  }

  m_selectedUser = other.m_selectedUser;
  m_selectedSession = other.m_selectedSession;
  m_selectedScheme = other.m_selectedScheme;
  m_passwordVisible = other.m_passwordVisible;
  m_username = other.m_username;
  m_status = other.m_status;
  m_statusIsError = other.m_statusIsError;
  m_statusFromFingerprint = other.m_statusFromFingerprint;
  m_openSessionUsers = other.m_openSessionUsers;

  if (schemeChanged && m_selectedScheme < m_schemeNames.size()) {
    applyScheme(m_selectedScheme);
  }

  closeMenus();
  refreshSelectionLabels();
  commitImmediateFrame(true);
}

void GreeterSurface::setOutputViewport(float x, float y, float width, float height) {
  m_viewportX = x;
  m_viewportY = y;
  m_viewportWidth = std::max(width, 1.0f);
  m_viewportHeight = std::max(height, 1.0f);
  m_outputViewportActive = true;
  requestLayout();
}

void GreeterSurface::clearOutputViewport() {
  if (!m_outputViewportActive) {
    return;
  }
  m_outputViewportActive = false;
  requestLayout();
}

bool GreeterSurface::pointerInViewport(float x, float y) const {
  if (!m_outputViewportActive) {
    return true;
  }
  return x >= m_viewportX
      && y >= m_viewportY
      && x < m_viewportX + m_viewportWidth
      && y < m_viewportY + m_viewportHeight;
}

void GreeterSurface::onPointerLeave() {
  m_inputDispatcher.pointerLeave();
  requestRedraw();
}

void GreeterSurface::onPointerEvent(float x, float y, std::uint32_t button, bool pressed) {
  if (!pointerInViewport(x, y)) {
    return;
  }
  if (pressed && button == BTN_LEFT && (m_userMenuOpen || m_sessionMenuOpen || m_schemeMenuOpen)) {
    const auto inRect = [x, y](const Node* node) {
      if (node == nullptr) {
        return false;
      }
      return x >= node->x() && y >= node->y() && x <= node->x() + node->width() && y <= node->y() + node->height();
    };

    const bool onUserAnchor = inRect(m_userSelectBox);
    const bool onSessionAnchor = inRect(m_sessionSelectBox);
    const bool onSchemeAnchor = inRect(m_schemeSelectBox);
    const bool onUserMenu = inRect(m_userMenuPanel);
    const bool onSessionMenu = inRect(m_sessionMenuPanel);
    const bool onSchemeMenu = inRect(m_schemeMenuPanel);
    if (!onUserAnchor && !onSessionAnchor && !onSchemeAnchor && !onUserMenu && !onSessionMenu && !onSchemeMenu) {
      closeMenus();
    }
  }

  m_inInputDispatch = true;
  m_inputDispatcher.pointerButton(x, y, button, pressed);
  m_inInputDispatch = false;
  flushDeferredFrameRequests();
  if (m_root.paintDirty() || m_root.layoutDirty()) {
    if (m_root.layoutDirty())
      requestLayout();
    else
      requestRedraw();
  }
}

void GreeterSurface::onPointerMotion(float x, float y) {
  if (!pointerInViewport(x, y)) {
    return;
  }
  m_inInputDispatch = true;
  m_inputDispatcher.pointerMotion(x, y, 0);
  m_inInputDispatch = false;
  flushDeferredFrameRequests();
  if (m_root.paintDirty() || m_root.layoutDirty()) {
    if (m_root.layoutDirty())
      requestLayout();
    else
      requestRedraw();
  }
}

void GreeterSurface::onPointerAxis(float x, float y, std::uint32_t axis, float axisLines) {
  if (!pointerInViewport(x, y) || axisLines == 0.0f || axis != WL_POINTER_AXIS_VERTICAL_SCROLL) {
    return;
  }
  if (m_userMenuOpen && pointerInUserMenuScrollArea(x, y)) {
    scrollUserMenu(static_cast<int>(std::round(axisLines)));
  } else if (activeMenuScroll() != nullptr) {
    const Box* panel = m_sessionMenuOpen ? m_sessionMenuPanel : m_schemeMenuPanel;
    if (panel == nullptr
        || x < panel->x()
        || x > panel->x() + panel->width()
        || y < panel->y()
        || y > panel->y() + panel->height()) {
      return;
    }
    m_menuScrollRemainder += axisLines;
    const int delta = static_cast<int>(m_menuScrollRemainder);
    m_menuScrollRemainder -= static_cast<float>(delta);
    scrollSelectorMenu(delta);
  }
}

void GreeterSurface::onKeyEvent(
    std::uint32_t sym, std::uint32_t utf32, std::uint32_t modifiers, bool pressed, bool preedit
) {
  if (!pressed)
    return;
  reconcileKeyboardFocus();
  m_inInputDispatch = true;
  if (!handleNavigationKey(sym, utf32, modifiers)) {
    m_inputDispatcher.keyEvent(sym, utf32, modifiers, pressed, preedit);
  }
  m_inInputDispatch = false;
  flushDeferredFrameRequests();
  if (m_root.paintDirty() || m_root.layoutDirty()) {
    if (m_root.layoutDirty())
      requestLayout();
    else
      requestRedraw();
  }
}

void GreeterSurface::onThemeChanged() { requestLayout(); }

void GreeterSurface::requestLayout() {
  if (m_inInputDispatch) {
    m_deferredLayoutRequest = true;
    return;
  }
  // Requests issued while a layout is already running (the window renders
  // synchronously) would recurse; the in-progress pass already covers them.
  if (m_inLayout) {
    return;
  }
  if (m_window != nullptr) {
    m_window->requestLayout();
  }
}

void GreeterSurface::requestRedraw() {
  if (m_inInputDispatch) {
    m_deferredRedrawRequest = true;
    return;
  }
  if (m_inLayout) {
    return;
  }
  if (m_window != nullptr) {
    m_window->requestRedraw();
  }
}

void GreeterSurface::flushDeferredFrameRequests() {
  if (m_window == nullptr) {
    m_deferredLayoutRequest = false;
    m_deferredRedrawRequest = false;
    return;
  }
  const bool layout = m_deferredLayoutRequest;
  const bool redraw = m_deferredRedrawRequest;
  m_deferredLayoutRequest = false;
  m_deferredRedrawRequest = false;
  if (layout) {
    m_window->requestLayout();
  } else if (redraw) {
    m_window->requestRedraw();
  }
}

void GreeterSurface::commitImmediateFrame(bool layout) {
  m_deferredLayoutRequest = false;
  m_deferredRedrawRequest = false;
  if (m_window == nullptr) {
    return;
  }
  if (layout) {
    m_window->requestLayout();
  } else {
    m_window->requestRedraw();
  }
}

void GreeterSurface::prepareFrame(std::uint32_t width, std::uint32_t height, bool needsLayout) {
  if (!m_renderContext || m_window == nullptr) {
    return;
  }

  const auto now = std::chrono::steady_clock::now();
  if (!m_animTickInitialized) {
    m_lastAnimTick = now;
    m_animTickInitialized = true;
  } else {
    const float deltaMs = std::chrono::duration<float, std::milli>(now - m_lastAnimTick).count();
    m_lastAnimTick = now;
    if (deltaMs > 0.0f) {
      m_animations.tick(deltaMs);
    }
  }

  if (needsLayout) {
    m_renderContext->syncContentScale(m_window->renderTarget());
    syncWallpaperTexture();
    m_inLayout = true;
    layoutScene(width, height);
    m_inLayout = false;
  }
}

bool GreeterSurface::updateClock() {
  if (m_clockTimeLabel == nullptr || m_clockDateLabel == nullptr) {
    return false;
  }

  const auto now = std::chrono::floor<std::chrono::seconds>(std::chrono::system_clock::now());
  const std::int64_t second = std::chrono::duration_cast<std::chrono::seconds>(now.time_since_epoch()).count();
  if (m_lastClockSecond.has_value() && *m_lastClockSecond == second) {
    return false;
  }
  m_lastClockSecond = second;

  const std::string time = m_clockEnabled ? formatLocalUnixTime(second, m_clockTimeFormat) : std::string{};
  const std::string date = m_clockEnabled ? formatLocalUnixTime(second, m_clockDateFormat) : std::string{};
  const bool timeChanged = m_clockTimeLabel->setText(time);
  const bool dateChanged = m_clockDateLabel->setText(date);
  return timeChanged || dateChanged;
}

void GreeterSurface::syncScaledTypography() {
  if (m_headerUserGlyph != nullptr) {
    m_headerUserGlyph->setGlyphSize(Style::scaled(kHeaderUserIconBase));
  }
  m_formSubtitleLabel->setFontSize(Style::fontSizeTitle());
  m_brandTitleLabel->setFontSize(Style::scaled(30.0f));
  m_brandSubtitleLabel->setFontSize(Style::fontSizeCaption());
  m_passwordField->setControlHeight(Style::controlHeight());
  m_userSelectLabel->setFontSize(Style::fontSizeBody());
  m_userSelectGlyph->setGlyphSize(Style::fontSizeBody());
  m_sessionSelectLabel->setFontSize(Style::fontSizeBody());
  m_sessionSelectGlyph->setGlyphSize(Style::fontSizeBody());
  m_schemeSelectLabel->setFontSize(Style::fontSizeBody());
  m_schemeSelectGlyph->setGlyphSize(Style::fontSizeBody());
  m_clockTimeLabel->setFontSize(Style::scaled(m_clockTimeFontSize));
  m_clockDateLabel->setFontSize(Style::scaled(m_clockDateFontSize));
  m_loginButton->setGlyphSize(Style::fontSizeTitle());
  m_backButton->setGlyphSize(Style::fontSizeTitle());
  m_statusLabel->setFontSize(Style::fontSizeCaption());
}

void GreeterSurface::enterPasswordStep(std::size_t userIndex) {
  if (userIndex >= m_users.size()) {
    return;
  }
  if (m_onUserSelectionRequested && !m_onUserSelectionRequested()) {
    return;
  }
  m_selectedUser = userIndex;
  setUsername(m_users[userIndex]);
  // Fresh: a session may have opened or closed since the list was loaded.
  m_openSessionUsers = greeter::openSessionUsers();
  m_userMenuOpen = false;
  m_userMenuSearchQuery.clear();
  m_passwordVisible = true;
  m_passwordField->setValue("");
  m_password.clear();
  if (m_passwordField->inputArea() != nullptr) {
    m_inputDispatcher.setFocus(m_passwordField->inputArea());
  }
  refreshSelectionLabels();
  updateStatus(m_authCancelRequested || m_sharedAuthBlocked ? kAuthCancelStatus : "", false);
  if (authSessionLive()) {
    m_restartFingerprintAfterCancel = resetAuthSession();
    // The scan restarts only after the stale reply and cancel ack drain, show the wait now.
    if (m_restartFingerprintAfterCancel && m_autoStartPam) {
      updateStatus("Waiting for fingerprint reader...", false);
    }
    syncAuthInteractivity();
  } else {
    startFingerprintAuth();
  }
  notifyStateChanged();
  commitImmediateFrame(true);
}

void GreeterSurface::layoutScene(std::uint32_t width, std::uint32_t height) {
  auto* renderer = m_renderContext;
  if (!renderer)
    return;

  syncScaledTypography();

  const float fullW = static_cast<float>(width);
  const float fullH = static_cast<float>(height);
  const float ox = m_outputViewportActive ? m_viewportX : 0.0f;
  const float oy = m_outputViewportActive ? m_viewportY : 0.0f;
  const float sw = m_outputViewportActive ? m_viewportWidth : fullW;
  const float sh = m_outputViewportActive ? m_viewportHeight : fullH;

  m_root.setSize(fullW, fullH);

  if (m_letterbox != nullptr) {
    m_letterbox->setVisible(m_outputViewportActive);
    if (m_outputViewportActive) {
      m_letterbox->setPosition(0.0f, 0.0f);
      m_letterbox->setSize(fullW, fullH);
    }
  }

  if (m_wallpaper != nullptr) {
    m_wallpaper->setPosition(ox, oy);
    m_wallpaper->setSize(sw, sh);
    m_wallpaper->setFillMode(m_wallpaperFillMode);
    m_wallpaper->setFillColor(m_wallpaperFillColor);
    m_wallpaper->setBlurRadius(m_wallpaperBlur * kWallpaperMaxBlurRadius);
    m_wallpaper->setTintColor(colorForRole(ColorRole::Surface, m_wallpaperTint));
  }

  m_backdrop->setPosition(ox, oy);
  m_backdrop->setSize(sw, sh);
  if (m_hasWallpaper) {
    // WallpaperNode draws the image and any letterbox fill; keep backdrop
    // hidden so we do not paint wallpaperFillColor as a full-screen overlay on
    // top.
    m_backdrop->setVisible(false);
  } else {
    static_cast<RectNode*>(m_backdrop)
        ->setStyle(
            RoundedRectStyle{
                .fill = colorForRole(ColorRole::Surface),
                .fillMode = FillMode::Solid,
            }
        );
    m_backdrop->setVisible(true);
  }

  if (m_bottomBrandLogo != nullptr) {
    const bool hasBrandLogo = m_brandLogoTexture.id != 0 && !m_hideLogo;
    m_bottomBrandLogo->setVisible(hasBrandLogo);
    if (hasBrandLogo) {
      const float logoSize = Style::scaled(64.0f);
      m_bottomBrandLogo->setSize(logoSize, logoSize);
      m_bottomBrandLogo->setPosition(ox + std::round((sw - logoSize) * 0.5f), oy + sh - logoSize - Style::spaceLg());
      m_bottomBrandLogo->setTint(rgba(1.0f, 1.0f, 1.0f, 1.0f));
    }
  }

  const float panelWidth = std::clamp(sw * 0.32f, Style::scaled(440.0f), Style::scaled(540.0f));
  const float rowHeight = Style::controlHeightLg();
  const float rowGap = Style::spaceSm();
  const float panelPadding = Style::spaceLg();

  const float userCount = static_cast<float>(m_users.size());
  const float glyphScale = std::clamp(1.0f - (userCount - 2.0f) * 0.08f, 0.75f, 1.0f);
  const float headerGlyphSize = Style::scaled(kHeaderUserIconBase) * glyphScale;

  if (m_passwordVisible && !m_users.empty() && m_selectedUser < m_users.size()) {
    m_formSubtitleLabel->setText(m_users[m_selectedUser]);
    m_formSubtitleLabel->setVisible(true);
  } else {
    m_formSubtitleLabel->setVisible(false);
  }
  if (m_formSubtitleLabel->visible()) {
    m_formSubtitleLabel->measure(*renderer);
  }
  m_statusLabel->measure(*renderer);

  const float subtitleGap = m_formSubtitleLabel->visible() ? (6.0f + m_formSubtitleLabel->height()) : 0.0f;
  const float headerTopPadding = Style::spaceSm();
  const float headerGlyphBlock = headerGlyphSize + Style::spaceMd();
  const float headerToContentGap = Style::spaceLg();
  const float headerBlockHeight = headerTopPadding + headerGlyphBlock + subtitleGap + headerToContentGap;

  const float sessionRowH = rowHeight;
  const float sessionRowGap = rowGap;

  const float userBlockHeight = showsUserDropdown() ? rowHeight : 0.0f;
  const float userPickerContentHeight = userBlockHeight + sessionRowGap + sessionRowH;
  const float passwordContentHeight = Style::controlHeight() + sessionRowGap + sessionRowH;
  const float contentBlockHeight = m_passwordVisible ? passwordContentHeight : userPickerContentHeight;

  const bool hasStatus = !m_status.empty();
  const std::string actualStatus = m_status;
  m_statusLabel->setText("Xy");
  m_statusLabel->measure(*renderer);
  const float statusLineHeight = m_statusLabel->height();
  m_statusLabel->setText(actualStatus);
  m_statusLabel->measure(*renderer);

  const float statusGap = Style::spaceSm();
  const float statusBlockHeight = hasStatus ? (statusGap + statusLineHeight) : 0.0f;
  const float panelTopPadding = panelPadding;
  const float panelBottomPadding = panelPadding;
  const float panelInnerHeight = headerBlockHeight + contentBlockHeight + statusBlockHeight;
  const float minPanelHeight = 0.0f;
  const float maxPanelHeight = std::max(minPanelHeight, sh - panelPadding * 2.0f);
  const float panelHeight =
      std::clamp(panelInnerHeight + panelTopPadding + panelBottomPadding, minPanelHeight, maxPanelHeight);
  const float panelX = ox + std::round((sw - panelWidth) * 0.5f);
  const float panelY = oy + std::round((sh - panelHeight) * 0.5f);
  const float contentLeft = panelX + panelPadding;
  const float contentWidth = panelWidth - panelPadding * 2.0f;

  float headerY = panelY + panelTopPadding + headerTopPadding;

  if (m_brandPane != nullptr) {
    static_cast<RectNode*>(m_brandPane)->setVisible(false);
  }

  // Refresh text colors each layout for theme/scheme changes.
  m_formSubtitleLabel->setColor(colorForRole(ColorRole::OnSurface));
  if (m_brandTitleLabel != nullptr) {
    m_brandTitleLabel->setColor(colorForRole(ColorRole::OnSurface));
  }
  if (m_brandSubtitleLabel != nullptr) {
    m_brandSubtitleLabel->setColor(colorForRole(ColorRole::OnSurfaceVariant));
  }
  if (m_statusLabel != nullptr) {
    m_statusLabel->setColor(
        m_statusIsError ? colorForRole(ColorRole::Error) : colorForRole(ColorRole::OnSurfaceVariant)
    );
  }
  if (m_configErrorBanner != nullptr && m_configErrorBanner->visible()) {
    constexpr float kBannerPadding = 14.0f;
    constexpr float kBannerMaxWidth = 960.0f;
    const float bannerWidth = std::max(200.0f, std::min(sw - 80.0f, Style::scaled(kBannerMaxWidth)));
    const float bannerContentWidth = bannerWidth - Style::scaled(kBannerPadding * 2.0f);
    m_configErrorHeading->setColor(colorForRole(ColorRole::Error));
    m_configErrorHeading->setMaxWidth(bannerContentWidth);
    m_configErrorHeading->measure(*renderer);
    m_configErrorLabel->setColor(colorForRole(ColorRole::OnSurface));
    m_configErrorLabel->setMaxWidth(bannerContentWidth);
    m_configErrorLabel->measure(*renderer);

    const float padding = Style::scaled(kBannerPadding);
    const float gap = Style::spaceSm();
    const float bannerHeight = padding * 2.0f + m_configErrorHeading->height() + gap + m_configErrorLabel->height();
    const float bannerX = std::round(ox + (sw - bannerWidth) * 0.5f);
    const float bannerY = oy + Style::spaceLg();
    m_configErrorBanner->setPosition(bannerX, bannerY);
    m_configErrorBanner->setSize(bannerWidth, bannerHeight);
    m_configErrorBanner->setStyle(
        RoundedRectStyle{
            .fill = colorForRole(ColorRole::SurfaceVariant, 0.97f),
            .border = colorForRole(ColorRole::Error, 0.75f),
            .fillMode = FillMode::Solid,
            .radius = Style::scaledRadiusXl(),
            .softness = 1.0f,
            .borderWidth = Style::borderWidth(),
        }
    );
    m_configErrorHeading->setPosition(bannerX + padding, bannerY + padding);
    m_configErrorLabel->setPosition(bannerX + padding, bannerY + padding + m_configErrorHeading->height() + gap);
  }

  syncHeaderUserAvatar(*renderer, headerGlyphSize, panelX, panelWidth, headerY);
  headerY += headerGlyphBlock;

  if (m_formSubtitleLabel->visible()) {
    // A padlock after the name when this user already has a session open.
    const bool locked = m_selectedUser < m_users.size() && m_openSessionUsers.contains(m_users[m_selectedUser]);
    float lockW = 0.0f;
    float lockGap = 0.0f;
    if (locked) {
      m_subtitleLockGlyph->setGlyphSize(m_formSubtitleLabel->fontSize());
      m_subtitleLockGlyph->setColor(colorForRole(ColorRole::OnSurfaceVariant));
      (void)m_subtitleLockGlyph->measure(*renderer);
      const auto metrics = renderer->measureGlyph(m_subtitleLockGlyph->codepoint(), m_subtitleLockGlyph->fontSize());
      lockW = metrics.right - metrics.left;
      lockGap = Style::spaceXs();
    }
    const float subtitleX = std::round(panelX + (panelWidth - m_formSubtitleLabel->width() - lockGap - lockW) * 0.5f);
    m_formSubtitleLabel->setPosition(subtitleX, headerY);
    m_subtitleLockGlyph->setVisible(locked);
    if (locked) {
      const auto metrics = renderer->measureGlyph(m_subtitleLockGlyph->codepoint(), m_subtitleLockGlyph->fontSize());
      m_subtitleLockGlyph->setPosition(
          subtitleX + m_formSubtitleLabel->width() + lockGap - metrics.left,
          std::round(headerY + m_formSubtitleLabel->height() * 0.5f - (metrics.top + metrics.bottom) * 0.5f)
      );
    }
    headerY += subtitleGap;
  } else {
    m_subtitleLockGlyph->setVisible(false);
  }
  const float contentTop = panelY + panelTopPadding + headerBlockHeight;

  if (m_panelDivider != nullptr)
    m_panelDivider->setVisible(false);

  m_loginPanel->setPosition((panelX), (panelY));
  m_loginPanel->setSize(panelWidth, panelHeight);
  m_loginPanel->setStyle(
      RoundedRectStyle{
          .fill = colorForRole(ColorRole::SurfaceVariant),
          .border = colorForRole(ColorRole::Outline),
          .fillMode = FillMode::Solid,
          .radius = Style::scaledRadiusXl(),
          .softness = 1.0f,
          .borderWidth = Style::borderWidth(),
      }
  );

  const float buttonWidth = Style::controlHeight();
  const float gap = Style::spaceSm();
  const float inputWidth = std::max(120.0f, contentWidth - buttonWidth - gap);

  const float selectorH = Style::controlHeightSm();
  const float schemeW = measureIconSelectorWidth(m_schemeSelectIcon, m_schemeSelectGlyph);

  // Determine scheme selector position based on config
  float schemeX;
  float schemeY;
  if (m_schemeSelectorPosition == "hidden") {
    // Hide all selector parts (always non-null after initialize())
    m_schemeSelectBox->setVisible(false);
    m_schemeSelectIcon->setVisible(false);
    m_schemeSelectGlyph->setVisible(false);
    m_schemeSelectArea->setVisible(false);
    m_schemeSelectLabel->setVisible(false);
  } else {
    if (m_schemeSelectorPosition == "top-left") {
      schemeX = ox + Style::spaceLg();
      schemeY = oy + Style::spaceLg();
    } else if (m_schemeSelectorPosition == "bottom-left") {
      schemeX = ox + Style::spaceLg();
      schemeY = oy + sh - selectorH - Style::spaceLg();
    } else if (m_schemeSelectorPosition == "bottom-right") {
      schemeX = ox + sw - schemeW - Style::spaceLg();
      schemeY = oy + sh - selectorH - Style::spaceLg();
    } else {
      // Default: top-right
      schemeX = ox + sw - schemeW - Style::spaceLg();
      schemeY = oy + Style::spaceLg();
    }
    layoutSelector(
        m_schemeSelectBox, m_schemeSelectIcon, m_schemeSelectGlyph, m_schemeSelectArea, schemeX, schemeY, schemeW,
        selectorH
    );
  }
  if (m_schemeSelectLabel != nullptr) {
    m_schemeSelectLabel->setVisible(false);
  }

  layoutPowerButtons(ox, oy, sw, sh);
  layoutClock(ox, oy, sw, sh, panelX, panelY, panelWidth, panelHeight);

  if (!m_passwordVisible && showsUserDropdown()) {
    layoutPanelUserSelector(contentLeft, contentTop, contentWidth, rowHeight);
  } else {
    m_userSelectBox->setVisible(false);
    if (m_userSelectIcon != nullptr) {
      m_userSelectIcon->setVisible(false);
    }
    m_userSelectLabel->setVisible(false);
    m_userSelectGlyph->setVisible(false);
    m_userSelectArea->setVisible(false);
    if (m_userMenuSearchField != nullptr) {
      m_userMenuSearchField->setVisible(false);
    }
  }

  const bool showPasswordStep = m_passwordVisible;
  const bool showBackButton = showPasswordStep && showsUserDropdown();
  const float buttonRadius = Style::scaledRadiusMd();
  m_loginButton->setRadius(buttonRadius);
  m_backButton->setRadius(buttonRadius);
  m_passwordField->setVisible(showPasswordStep);
  m_loginButton->setVisible(showPasswordStep);
  m_backButton->setVisible(showBackButton);
  if (showPasswordStep) {
    if (showBackButton) {
      const float backSize = Style::controlHeight();
      m_backButton->setSize(backSize, backSize);
      m_backButton->setPosition((contentLeft), (panelY + panelPadding));
      m_backButton->layout(*renderer);
      if (Glyph* backGlyph = m_backButton->glyph()) {
        (void)backGlyph->measure(*renderer);
        const auto glyphMetrics = renderer->measureGlyph(backGlyph->codepoint(), backGlyph->fontSize());
        const float glyphW = glyphMetrics.right - glyphMetrics.left;
        const float glyphH = glyphMetrics.bottom - glyphMetrics.top;
        const float glyphY = std::round(backSize * 0.5f - (glyphMetrics.top + glyphMetrics.bottom) * 0.5f);
        backGlyph->setPosition(std::round(backSize * 0.5f - (glyphMetrics.left + glyphMetrics.right) * 0.5f), glyphY);
        backGlyph->setSize(std::max(glyphW, 1.0f), std::max(glyphH, 1.0f));
      }
    }

    // The fingerprint glyph takes a square on the left of the field while it is offered.
    const bool fingerprintShown = m_fingerprintCue != FingerprintCue::Hidden;
    const float fingerprintW = fingerprintShown ? Style::controlHeight() : 0.0f;
    const float fingerprintGap = fingerprintShown ? gap : 0.0f;
    m_fingerprintGlyph->setVisible(fingerprintShown);
    if (fingerprintShown) {
      m_fingerprintGlyph->setGlyph(m_fingerprintCue == FingerprintCue::Off ? "fingerprint-off" : "fingerprint");
      m_fingerprintGlyph->setGlyphSize(Style::fontSizeTitle());
      m_fingerprintGlyph->setColor(
          m_fingerprintCue == FingerprintCue::Ready       ? colorForRole(ColorRole::Primary)
              : m_fingerprintCue == FingerprintCue::Error ? colorForRole(ColorRole::Error)
                                                          : colorForRole(ColorRole::OnSurfaceVariant)
      );
      (void)m_fingerprintGlyph->measure(*renderer);
      const auto metrics = renderer->measureGlyph(m_fingerprintGlyph->codepoint(), m_fingerprintGlyph->fontSize());
      m_fingerprintGlyph->setPosition(
          std::round(contentLeft + fingerprintW * 0.5f - (metrics.left + metrics.right) * 0.5f),
          std::round(contentTop + Style::controlHeight() * 0.5f - (metrics.top + metrics.bottom) * 0.5f)
      );
    }
    m_passwordField->setSize(inputWidth - fingerprintW - fingerprintGap, 0.0f);
    m_passwordField->setPosition((contentLeft + fingerprintW + fingerprintGap), (contentTop));
    m_passwordField->layout(*renderer);

    m_loginButton->setSize(buttonWidth, Style::controlHeight());
    m_loginButton->setPosition((contentLeft + inputWidth + gap), (contentTop));
    m_loginButton->layout(*renderer);
    if (Glyph* loginGlyph = m_loginButton->glyph()) {
      (void)loginGlyph->measure(*renderer);
      const auto glyphMetrics = renderer->measureGlyph(loginGlyph->codepoint(), loginGlyph->fontSize());
      const float glyphW = glyphMetrics.right - glyphMetrics.left;
      const float glyphH = glyphMetrics.bottom - glyphMetrics.top;
      const float glyphY = std::round(Style::controlHeight() * 0.5f - (glyphMetrics.top + glyphMetrics.bottom) * 0.5f);
      loginGlyph->setPosition(std::round(buttonWidth * 0.5f - (glyphMetrics.left + glyphMetrics.right) * 0.5f), glyphY);
      loginGlyph->setSize(std::max(glyphW, 1.0f), std::max(glyphH, 1.0f));
    }
  } else {
    m_backButton->setVisible(false);
    m_fingerprintGlyph->setVisible(false);
  }

  const float sessionY = m_passwordVisible ? (contentTop + Style::controlHeight() + sessionRowGap)
                                           : (contentTop + userBlockHeight + sessionRowGap);
  layoutPanelSessionSelector(contentLeft, sessionY, contentWidth, sessionRowH);

  if (hasStatus) {
    const float statusY = contentTop + contentBlockHeight + statusGap;
    m_statusLabel->setVisible(true);
    m_statusLabel->setPosition((contentLeft), (statusY));
  } else {
    m_statusLabel->setVisible(false);
  }

  rebuildUserMenu();
  rebuildSessionMenu();
  rebuildSchemeMenu();

  rebuildFocusRing();
  applyMenuHighlight();

  if (!m_isKeyboardOwner) {
    return;
  }

  // Keyboard focus is applied once interactive targets have valid layout.
  const bool applyingInitialFocus = !m_initialFocusDone && !m_focusRing.empty();
  if (applyingInitialFocus) {
    setFocusIndex(defaultFocusIndex());
    m_initialFocusDone = true;
  } else if (m_focusIndex < 0 && !m_focusRing.empty()) {
    setFocusIndex(defaultFocusIndex());
  } else {
    syncFocusIndexFromFocused();
  }

  if (applyingInitialFocus
      && m_passwordVisible
      && m_passwordField != nullptr
      && m_passwordField->inputArea() != nullptr) {
    m_inputDispatcher.setFocus(m_passwordField->inputArea());
    syncFocusIndexFromFocused();
  }

  if (m_userMenuSearchFocusPending
      && m_userMenuSearchField != nullptr
      && m_userMenuSearchField->inputArea() != nullptr) {
    m_inputDispatcher.setFocus(m_userMenuSearchField->inputArea());
    m_userMenuSearchFocusPending = false;
  }
}

void GreeterSurface::tryAuthenticate() {
  if (m_greetdClient == nullptr || m_greetdUnavailable) {
    return;
  }
  if (m_sharedAuthBlocked) {
    // Another output owns the attempt; hand the submission over.
    if (m_onAuthInputForwarded && m_onAuthInputForwarded(this)) {
      clearPasswordInput();
      commitImmediateFrame(false);
    }
    return;
  }
  (void)submitPassword(m_password);
}

// Apply a submission typed here or handed over by another display. False when a
// request is already in flight.
bool GreeterSurface::submitPassword(const std::string& password) {
  if (m_fingerprintAuth) {
    if (m_secretPromptWaiting) {
      if (password.empty() && !m_allowEmptyPassword) {
        updateStatus("Enter a password", true);
        commitImmediateFrame(false);
        return true;
      }
      // PAM wants a credential; an empty submit is a real answer for passwordless/smartcard.
      postAuthResponse(password);
    } else if (password.empty()) {
      // Still scanning: Enter with an empty field restarts the scan.
      m_restartFingerprintAfterCancel = resetAuthSession();
      // The scan restarts only after the stale reply and cancel ack drain, show the wait now.
      if (m_restartFingerprintAfterCancel && m_autoStartPam) {
        updateStatus("Waiting for fingerprint reader...", false);
      }
      syncAuthInteractivity();
      commitImmediateFrame(false);
    } else {
      // Still scanning: arm the password for PAM's prompt once the scan ends.
      m_pendingResponse = password;
      m_hasPendingResponse = true;
      m_fingerprintAuth = false;
      clearPasswordInput();
      syncAuthInteractivity();
      commitImmediateFrame(false);
    }
    return true;
  }

  // greetd is lockstep: the next request goes out only after the cancel ack,
  // so register the submit as intent instead of dropping it..
  if (cancelRequested()) {
    m_restartFingerprintAfterCancel = true;
    if (!password.empty() || m_allowEmptyPassword) {
      m_pendingResponse = password;
      m_hasPendingResponse = true;
    }
    updateStatus("Canceling previous attempt...", false);
    commitImmediateFrame(false);
    return true;
  }
  // Ignore re-submits while a request is already in flight.
  if (awaitingReply()) {
    return false;
  }
  if (m_username.empty()) {
    updateStatus("Enter a username", true);
    commitImmediateFrame(false);
    return true;
  }
  if (password.empty() && !m_allowEmptyPassword) {
    updateStatus("Enter a password", true);
    commitImmediateFrame(false);
    return true;
  }

  if (!m_authSessionStarted) {
    if (m_onAuthBeginRequested && !m_onAuthBeginRequested(this)) {
      return true;
    }
    // Arm the typed input (possibly empty) to answer the first secret prompt.
    m_pendingResponse = password;
    m_hasPendingResponse = true;
    m_authenticating = true;
    kLog.info("greetd: create_session for '{}'", m_username);
    if (!m_greetdClient->requestCreateSession(m_username)) {
      reportGreetdTransportError(
          m_greetdClient->lastError().value_or(GreetdError{GreetdErrorType::Error, "failed to send request"})
      );
      return true;
    }
    m_authSessionStarted = true;
    m_pendingReplies.push_back(AuthRequest::CreateSession);
    syncAuthInteractivity();
    commitImmediateFrame(false);
  } else if (m_secretPromptWaiting) {
    postAuthResponse(password);
  }
  return true;
}

bool GreeterSurface::acceptAuthInputFrom(const GreeterSurface& source) {
  // Never answer this conversation with a credential typed for another account.
  if (source.m_username != m_username || m_greetdClient == nullptr || m_greetdUnavailable) {
    return false;
  }
  const bool accepted = submitPassword(source.m_password);
  if (accepted) {
    notifyStateChanged();
  }
  return accepted;
}

void GreeterSurface::onGreetdReadable() {
  if (m_greetdClient == nullptr) {
    return;
  }
  // Drain every frame currently buffered; readMessage() stops at nullopt.
  for (;;) {
    const std::optional<GreetdResponse> response = m_greetdClient->readMessage();
    if (!response.has_value()) {
      if (const auto error = m_greetdClient->lastError()) {
        kLog.warn("greetd connection lost: {}", error->description);
        reportGreetdTransportError(*error);
      }
      return;
    }
    handleGreetdResponse(*response);
  }
}

void GreeterSurface::handleGreetdResponse(const GreetdResponse& response) {
  if (m_pendingReplies.empty()) {
    return; // unsolicited reply — nothing to correlate it with
  }
  const AuthRequest expected = m_pendingReplies.front();
  m_pendingReplies.pop_front();

  // Conversation abandoned mid-reply: the client is idle, so the deferred
  // cancel goes out now. This reply belongs to the previous account and must
  // never supply a prompt or start a session for the new selection.
  if (m_authCancelRequested && expected != AuthRequest::Cancel) {
    kLog.debug("greetd: dropping stale reply, sending deferred cancel");
    // Input armed while the cancel was pending must survive the cleanup of the
    // previous attempt; it answers the restarted conversation's first prompt.
    const std::string armedResponse = m_pendingResponse;
    const bool hasArmedResponse = m_hasPendingResponse;
    (void)resetAuthSession();
    if (hasArmedResponse && !m_greetdUnavailable) {
      m_pendingResponse = armedResponse;
      m_hasPendingResponse = true;
    }
    syncAuthInteractivity();
    commitImmediateFrame(false);
    return;
  }

  const char* reqName = expected == AuthRequest::CreateSession ? "create_session"
      : expected == AuthRequest::PostAuthData                  ? "post_auth_data"
      : expected == AuthRequest::StartSession                  ? "start_session"
                                                               : "cancel_session";
  const char* respName = response.type == GreetdResponseType::AuthMessage ? "auth_message"
      : response.type == GreetdResponseType::Error                        ? "error"
                                                                          : "success";
  kLog.debug("greetd reply to {}: {}", reqName, respName);

  // Cancel ack drained the queue; re-enable input it had locked.
  if (expected == AuthRequest::Cancel) {
    // Only a user cancel may restart the scan; failures clean up on their own.
    const bool userInitiated = m_authCancelRequested;
    if (m_authCancelRequested) {
      if (response.type != GreetdResponseType::Success) {
        reportGreetdTransportError(
            response.type == GreetdResponseType::Error
                ? response.error
                : GreetdError{GreetdErrorType::Error, "Unexpected response while cancelling authentication"}
        );
        return;
      }
      m_authCancelRequested = false;
      updateStatus("", false);
    }
    if (m_onAuthEnded) {
      m_onAuthEnded(this);
    }
    // The conversation ended, unlock navigation. A restarting scan re-locks it.
    m_authenticating = false;
    // Another display may have selected the account; a visible step also asks for the scan.
    const bool restart = m_restartFingerprintAfterCancel
        || (userInitiated && m_autoStartPam && m_passwordVisible && !m_username.empty());
    if (restart && m_pendingReplies.empty()) {
      m_restartFingerprintAfterCancel = false;
      startFingerprintAuth();
      // startFingerprintAuth no-op'd: send input armed during the cancel window.
      if (!m_fingerprintAuth && m_hasPendingResponse) {
        (void)submitPassword(m_pendingResponse);
      }
    }
    syncAuthInteractivity();
    commitImmediateFrame(false);
    return;
  }

  switch (response.type) {
  case GreetdResponseType::Error:
    onAuthError(response.error);
    return;
  case GreetdResponseType::AuthMessage:
    handleAuthMessage(response.authMessage);
    return;
  case GreetdResponseType::Success:
    if (expected == AuthRequest::StartSession) {
      kLog.info("session start confirmed, exiting greeter");
      if (m_onExitRequested) {
        m_onExitRequested();
      }
    } else {
      // Auth finished; launch the session.
      beginSessionStart();
    }
    return;
  }
}

void GreeterSurface::handleAuthMessage(const GreetdAuthMessage& message) {
  const char* typeName = message.type == GreetdAuthMessageType::Secret ? "secret"
      : message.type == GreetdAuthMessageType::Visible                 ? "visible"
      : message.type == GreetdAuthMessageType::Error                   ? "error"
                                                                       : "info";
  kLog.info("PAM {} message: {}", typeName, message.message);

  if (message.type == GreetdAuthMessageType::Info || message.type == GreetdAuthMessageType::Error) {
    const bool isError = message.type == GreetdAuthMessageType::Error;
    if (!message.message.empty()) {
      updateStatus(message.message, isError);
    }
    if (isError && !m_fingerprintAuth) { // Scan failures arrive as PAM errors while the user may be mid-password.
      clearPasswordInput();
    }
    // Ack without a credential to resume PAM; paint now so the message shows.
    if (!m_greetdClient->requestPostAuthData(std::nullopt)) {
      reportGreetdTransportError(
          m_greetdClient->lastError().value_or(GreetdError{GreetdErrorType::Error, "failed to send request"})
      );
      return;
    }
    m_pendingReplies.push_back(AuthRequest::PostAuthData);
    syncAuthInteractivity();
    commitImmediateFrame(false);
    return;
  }

  // Secret / Visible prompt. Answer with already-submitted input if we have it
  // (empty is allowed), otherwise surface the prompt and wait for the user.
  if (m_hasPendingResponse) {
    const std::string response = m_pendingResponse;
    m_hasPendingResponse = false;
    m_pendingResponse.clear();
    postAuthResponse(response);
    return;
  }

  m_secretPromptWaiting = true;
  if (!message.message.empty()) {
    updateStatus(message.message, false);
  }
  syncAuthInteractivity();
  commitImmediateFrame(false);
}

void GreeterSurface::postAuthResponse(const std::string& data) {
  kLog.debug("greetd: post_auth_data ({} bytes)", data.size());
  if (!m_greetdClient->requestPostAuthData(data)) {
    reportGreetdTransportError(
        m_greetdClient->lastError().value_or(GreetdError{GreetdErrorType::Error, "failed to send request"})
    );
    return;
  }
  clearPasswordInput();
  m_secretPromptWaiting = false;
  m_fingerprintAuth = false;
  m_pendingReplies.push_back(AuthRequest::PostAuthData);
  syncAuthInteractivity();
  commitImmediateFrame(false);
}

bool GreeterSurface::authInputBusy() const noexcept {
  return awaitingReply() && !m_fingerprintAuth && !cancelRequested();
}

void GreeterSurface::syncAuthInteractivity() {
  // A blocked surface mirrors the owner's input state.
  const bool busy = m_greetdUnavailable || (m_sharedAuthBlocked ? m_ownerAuthBusy : authInputBusy());
  if (m_passwordField != nullptr) {
    m_passwordField->setEnabled(!busy);
  }
  if (m_loginButton != nullptr) {
    m_loginButton->setEnabled(!busy);
  }
  if (!m_sharedAuthBlocked && m_onAuthInteractivityChanged) {
    m_onAuthInteractivityChanged(this);
  }
}

void GreeterSurface::setSharedAuthBlocked(const bool blocked, const bool ownerBusy) {
  const bool ownerInputBusy = blocked && ownerBusy;
  if (m_sharedAuthBlocked == blocked && m_ownerAuthBusy == ownerInputBusy) {
    return;
  }
  m_sharedAuthBlocked = blocked;
  m_ownerAuthBusy = ownerInputBusy;
  syncAuthInteractivity();
  commitImmediateFrame(false);
}

void GreeterSurface::setGreetdUnavailable(const std::string_view reason) {
  m_greetdUnavailable = true;
  m_authCancelRequested = false;
  m_fingerprintAuth = false;
  m_restartFingerprintAfterCancel = false;
  m_authenticating = false;
  m_authSessionStarted = false;
  m_secretPromptWaiting = false;
  m_hasPendingResponse = false;
  m_pendingResponse.clear();
  m_pendingReplies.clear();
  clearPasswordInput();
  syncAuthInteractivity();
  updateStatus(std::string(reason), true);
  commitImmediateFrame(false);
}

void GreeterSurface::beginSessionStart() {
  kLog.info("authentication successful");
  m_fingerprintAuth = false;
  syncAuthInteractivity();

  savePreferences();

  if (m_greetdClient == nullptr) {
    kLog.error("no greetd client to start session");
    return;
  }

  GreetdSessionCommand cmd;
  greeter::SessionOption session{
      .name = "Shell", .desktopId = {}, .command = "/bin/sh", .desktopNames = {}, .sessionType = "tty"
  };
  if (!m_sessions.empty() && m_selectedSession < m_sessions.size()) {
    session = m_sessions[m_selectedSession];
  }

  // greetd cmd is argv; Exec= may be multiple tokens (e.g. "dbus-run-session gnome-session").
  // x11 sessions are wrapped in noctalia-greeter-xsession to bootstrap Xorg first.
  {
    const std::vector<std::string> argv = greeter::sessionArgv(session);
    if (argv.empty()) {
      kLog.error("session '{}' has empty Exec", session.name);
      m_authenticating = false;
      clearPasswordInput();
      updateStatus("Failed to start session: empty command", true);
      if (!resetAuthSession()) {
        return;
      }
      syncAuthInteractivity();
      commitImmediateFrame(false);
      return;
    }
    cmd.command = argv.front();
    cmd.arguments.assign(argv.begin() + 1, argv.end());
  }
  cmd.environment = greeter::sessionStartEnvironment(session);
  {
    std::string envSummary;
    for (const auto& entry : cmd.environment) {
      if (!envSummary.empty()) {
        envSummary += ' ';
      }
      envSummary += entry.key + '=' + entry.value;
    }
    kLog.info(
        "greetd: start_session session='{}' cmd='{}' args={} env=[{}]", session.name, cmd.command, cmd.arguments.size(),
        envSummary
    );
  }

  if (!m_greetdClient->requestStartSession(cmd)) {
    reportGreetdTransportError(
        m_greetdClient->lastError().value_or(GreetdError{GreetdErrorType::Error, "failed to send request"})
    );
    return;
  }

  m_pendingReplies.push_back(AuthRequest::StartSession);
}

bool GreeterSurface::cancelAuthentication() {
  if (!m_pendingReplies.empty() && m_pendingReplies.front() == AuthRequest::StartSession) {
    return false;
  }
  if (m_authCancelRequested || (!m_authSessionStarted && !awaitingReply())) {
    m_fingerprintAuth = false;
    m_restartFingerprintAfterCancel = false;
    m_hasPendingResponse = false;
    m_pendingResponse.clear();
    return true;
  }
  m_authCancelRequested = true;
  m_authenticating = false;
  m_fingerprintAuth = false;
  m_secretPromptWaiting = false;
  m_restartFingerprintAfterCancel = false;
  m_hasPendingResponse = false;
  m_pendingResponse.clear();
  clearPasswordInput();
  updateStatus(kAuthCancelStatus, false);
  // IPC is lockstep. Drain the outstanding reply before sending cancel, and
  // keep the shared owner through both that reply and the cancel ack.
  const bool cancelled = awaitingReply() || resetAuthSession();
  syncAuthInteractivity();
  commitImmediateFrame(false);
  return cancelled;
}

bool GreeterSurface::resetAuthSession() {
  m_fingerprintAuth = false;
  m_secretPromptWaiting = false;
  m_hasPendingResponse = false;
  m_pendingResponse.clear();
  if (m_greetdClient != nullptr && m_authSessionStarted) {
    // Terminal handoff: start_session is in flight and the greeter is about to
    // exit, so there is nothing to cancel and callers must not restart.
    if (!m_pendingReplies.empty() && m_pendingReplies.front() == AuthRequest::StartSession) {
      return false;
    }
    // A reply is still outstanding: greetd cannot accept a cancel yet. Record
    // the intent; the next drained reply is answered with the cancel instead.
    if (m_greetdClient->requestInFlight()) {
      m_authCancelRequested = true;
      return true;
    }
    if (!m_greetdClient->requestCancelSession()) {
      m_authSessionStarted = false;
      reportGreetdTransportError(
          m_greetdClient->lastError().value_or(GreetdError{GreetdErrorType::Error, "failed to send request"})
      );
      return false;
    }
    // Track the ack so a later create_session reply is not mistaken for it.
    m_pendingReplies.push_back(AuthRequest::Cancel);
    m_authSessionStarted = false;
    return true;
  }
  m_authSessionStarted = false;
  // Release ownership only once the conversation has fully drained: while a
  // cancel ack is still outstanding the shared client must keep routing replies
  // here, and another surface must not begin authentication mid-handshake.
  if (m_pendingReplies.empty() && m_onAuthEnded) {
    m_onAuthEnded(this);
  }
  return true;
}

void GreeterSurface::clearPasswordInput() {
  m_password.clear();
  if (m_passwordField != nullptr) {
    m_passwordField->setValue("");
  }
}

void GreeterSurface::onAuthError(const GreetdError& error) {
  m_authenticating = false;
  m_fingerprintAuth = false;
  m_restartFingerprintAfterCancel = false;
  m_authCancelRequested = false;
  m_secretPromptWaiting = false;
  m_hasPendingResponse = false;
  m_pendingResponse.clear();
  m_pendingReplies.clear();
  clearPasswordInput();
  updateStatus(error.description, true);
  kLog.warn("authentication failed: {}", error.description);
  if (!resetAuthSession()) {
    return;
  }
  syncAuthInteractivity();
  commitImmediateFrame(false);
}

void GreeterSurface::reportGreetdTransportError(const GreetdError& error) {
  if (m_onGreetdTransportError) {
    m_onGreetdTransportError(error);
    return;
  }
  if (m_greetdClient != nullptr) {
    m_greetdClient->disconnect();
  }
  setGreetdUnavailable("Login service is unavailable. Restart greetd.");
}

void GreeterSurface::updateStatus(const std::string& text, bool isError) {
  // Empty text clears the line; non-empty text shows as an error or, for PAM
  // info prompts, as a neutral hint rather than being discarded.
  m_status = text;
  m_statusFromFingerprint = false;
  m_statusIsError = isError;
  if (m_statusLabel != nullptr) {
    m_statusLabel->setText(text);
    m_statusLabel->setColor(colorForRole(isError ? ColorRole::Error : ColorRole::OnSurfaceVariant));
  }
  requestLayout();
}

std::optional<std::string> GreeterSurface::fingerprintCandidate() const {
  // Not while greetd runs a conversation (a password, or auto_start_pam's pam_fprintd: the reader would
  // be claimed twice), and only for a user with exactly one session to go back to: with two, the target
  // would be a guess.
  if (!m_passwordVisible
      || m_authSessionStarted
      || m_authenticating
      || m_secretPromptWaiting
      || m_selectedUser >= m_users.size()) {
    return std::nullopt;
  }
  const std::string& user = m_users[m_selectedUser];
  const auto it = m_openSessionUsers.find(user);
  if (it == m_openSessionUsers.end() || it->second != 1) {
    return std::nullopt;
  }
  return user;
}

void GreeterSurface::setFingerprintEvent(const std::string& event) {
  // What the status line says for each report; nothing means leave it alone.
  std::optional<std::pair<std::string, bool>> status;
  FingerprintCue cue = m_fingerprintCue;
  if (event == "ready") {
    cue = FingerprintCue::Ready;
    if (m_statusFromFingerprint) {
      status = std::pair{std::string{}, false};
    }
  } else if (event == "retry") {
    cue = FingerprintCue::Ready;
    status = std::pair{std::string{"Try your finger again"}, false};
  } else if (event == "no-match") {
    cue = FingerprintCue::Error;
    status = std::pair{std::string{"Fingerprint not recognized"}, true};
  } else if (event == "exhausted") {
    cue = FingerprintCue::Off;
    status = std::pair{std::string{"Too many fingerprint attempts; use your password"}, true};
  } else if (event == "failed") {
    // The finger matched, but that session could not be brought back (it closed, or the switch failed).
    cue = FingerprintCue::Off;
    status = std::pair{std::string{"Could not unlock that session; use your password"}, true};
  } else if (event == "matched") {
    cue = FingerprintCue::Ready;
    status = std::pair{std::string{"Unlocking your session…"}, false};
  } else if (event == "unavailable" || event.empty()) {
    // Not offered (any more): back to the password alone. A final message stays where it is.
    cue = event.empty() && m_fingerprintCue == FingerprintCue::Off ? FingerprintCue::Off : FingerprintCue::Hidden;
    if (event == "unavailable" && m_statusFromFingerprint) {
      status = std::pair{std::string{}, false};
    }
  } else {
    return;
  }
  if (event == "matched" && m_passwordVisible) {
    // The seat goes to that session. This login screen stays idle on its VT for the next switch:
    // back to the user list, nothing typed left in the field.
    m_fingerprintCue = FingerprintCue::Hidden;
    if (showsUserDropdown()) {
      runBackAction();
    } else {
      m_passwordField->setValue("");
      m_password.clear();
      updateStatus("", false);
    }
    return;
  }
  const bool cueChanged = cue != m_fingerprintCue;
  m_fingerprintCue = cue;
  if (m_passwordField != nullptr && !m_secretPromptWaiting) {
    m_passwordField->setPlaceholder(
        cue == FingerprintCue::Hidden || cue == FingerprintCue::Off ? kPasswordPlaceholder
                                                                    : kPasswordOrFingerprintPlaceholder
    );
  }
  // A PAM message (a failed password, a prompt) is not overwritten by the reader's "ready".
  if (status.has_value() && (m_statusFromFingerprint || m_status.empty() || !status->first.empty())) {
    updateStatus(status->first, status->second);
    m_statusFromFingerprint = !status->first.empty();
  } else if (cueChanged) {
    requestLayout();
  }
}

void GreeterSurface::refreshOpenSessions() {
  auto users = greeter::openSessionUsers();
  if (users != m_openSessionUsers) {
    m_openSessionUsers = std::move(users);
    requestLayout();
  }
}

void GreeterSurface::loadUsers() {
  m_openSessionUsers = greeter::openSessionUsers();
  m_users.clear();
  m_userUids.clear();
  m_userIconPaths.clear();
  static const std::unordered_set<std::string> kHiddenSystemUsers = {
      "greeter", "greetd", "sddm", "lightdm", "gdm", "nobody",
  };

  std::unordered_set<std::string> seen;

  // Prefer AccountsService cached users (same source as ReGreet) so FreeIPA /
  // LDAP accounts that have logged in here appear even when NSS enumeration
  // does not list them.
  const auto cachedUsers = accounts::listCachedUsers();
  for (const auto& cached : cachedUsers) {
    if (cached.username.empty() || kHiddenSystemUsers.contains(cached.username)) {
      continue;
    }
    if (!seen.insert(cached.username).second) {
      continue;
    }
    m_users.push_back(cached.username);
    m_userUids.push_back(cached.uid);
    m_userIconPaths.push_back(cached.iconPath);
  }
  if (!cachedUsers.empty()) {
    kLog.info("AccountsService: {} cached user(s), {} after filters", cachedUsers.size(), m_users.size());
  }

  int userEnumerationErrno = 0;
  ::setpwent();
  while (true) {
    errno = 0;
    struct passwd* pw = ::getpwent();
    if (pw == nullptr) {
      userEnumerationErrno = errno;
      break;
    }

    if (pw->pw_name == nullptr || pw->pw_shell == nullptr) {
      continue;
    }

    std::string user = pw->pw_name;
    std::string shell = pw->pw_shell;
    uid_t uid = pw->pw_uid;

    if (uid < 1000 || kHiddenSystemUsers.contains(user)) {
      continue;
    }
    if (shell.find("nologin") != std::string::npos || shell.find("false") != std::string::npos) {
      continue;
    }
    if (!seen.insert(user).second) {
      continue;
    }
    m_users.push_back(user);
    m_userUids.push_back(uid);
    m_userIconPaths.push_back(accounts::iconFileForUid(uid).value_or(""));
  }
  ::endpwent();

  if (userEnumerationErrno != 0) {
    kLog.warn("failed to enumerate NSS users: {}", std::strerror(userEnumerationErrno));
  }

  if (m_users.empty()) {
    m_users.push_back("greeter");
    m_userUids.push_back(0);
    m_userIconPaths.push_back("");
  }

  appendDummyUsers(m_users, m_userUids);
  while (m_userIconPaths.size() < m_users.size()) {
    m_userIconPaths.push_back("");
  }

  m_selectedUser = 0;
  setUsername(m_users[m_selectedUser]);
}

void GreeterSurface::loadSessions() {
  m_sessions = greeter::discoverSessions();
  m_selectedSession = 0;
}

void GreeterSurface::refreshSelectionLabels() {
  if (m_userSelectLabel != nullptr) {
    const std::string userLabel = m_users.empty() ? "(none)" : m_users[std::min(m_selectedUser, m_users.size() - 1)];
    m_userSelectLabel->setText(userLabel);
    m_userSelectLabel->setColor(colorForRole(ColorRole::OnSurface));
  }
  if (m_sessionSelectLabel != nullptr) {
    const std::string sessionLabel =
        m_sessions.empty() ? "/bin/sh" : m_sessions[std::min(m_selectedSession, m_sessions.size() - 1)].name;
    m_sessionSelectLabel->setText(sessionLabel);
  }
  if (m_userSelectGlyph != nullptr) {
    m_userSelectGlyph->setColor(colorForRole(ColorRole::OnSurfaceVariant));
  }
  syncPanelUserChrome();
  syncPanelSessionChrome();
  if (m_schemeSelectLabel != nullptr) {
    const std::string schemeLabel =
        m_schemeNames.empty() ? "Noctalia" : m_schemeNames[std::min(m_selectedScheme, m_schemeNames.size() - 1)];
    m_schemeSelectLabel->setText(schemeLabel);
    m_schemeSelectLabel->setColor(colorForRole(ColorRole::OnSurface));
  }
  if (m_schemeSelectGlyph != nullptr) {
    m_schemeSelectGlyph->setColor(colorForRole(ColorRole::OnSurfaceVariant));
  }
  if (m_schemeSelectIcon != nullptr) {
    m_schemeSelectIcon->setColor(colorForRole(ColorRole::OnSurfaceVariant));
  }
  applySelectorBoxStyle(m_schemeSelectBox, m_schemeSelectArea);
}

void GreeterSurface::buildSchemeNames() {
  m_schemeNames.clear();
  m_syncedAppearance = loadGreeterSyncedAppearance();
  m_wallpaperAppearance = loadGreeterWallpaperAppearance();
  if (m_syncedAppearance.has_value()) {
    m_schemeNames.emplace_back(greeter::appearance::kSyncedSchemeDisplayName);
    m_selectedScheme = 0;
  }

  for (const auto& builtinPalette : noctalia::theme::builtinPalettes()) {
    m_schemeNames.emplace_back(builtinPalette.name);
    if (!m_syncedAppearance.has_value() && builtinPalette.name == "Noctalia") {
      m_selectedScheme = m_schemeNames.size() - 1;
    }
  }
}

bool GreeterSurface::isSyncedScheme(const std::size_t schemeIndex) const {
  return schemeIndex < m_schemeNames.size()
      && m_schemeNames[schemeIndex] == greeter::appearance::kSyncedSchemeDisplayName;
}

std::optional<std::size_t> GreeterSurface::findSchemeIndex(const std::string_view name) const {
  for (std::size_t i = 0; i < m_schemeNames.size(); ++i) {
    if (m_schemeNames[i] == name) {
      return i;
    }
  }
  return std::nullopt;
}

void GreeterSurface::setBoundOutputName(std::string outputName) {
  if (m_boundOutputName == outputName) {
    return;
  }
  m_boundOutputName = std::move(outputName);
  applyConfiguredWallpaper();
  requestLayout();
}

void GreeterSurface::setWallpaperSpanParams(const WallpaperSpanParams& params) {
  if (m_wallpaperSpanParams == params) {
    return;
  }
  m_wallpaperSpanParams = params;
  if (m_wallpaper != nullptr) {
    m_wallpaper->setSpan(params);
  }
  requestRedraw();
}

void GreeterSurface::clearWallpaperDisplay() {
  m_hasWallpaper = false;
  m_wallpaperPath.clear();
  m_wallpaperFillMode = WallpaperFillMode::Crop;
  m_wallpaperFillColor = rgba(0.0f, 0.0f, 0.0f, 0.0f);
  m_wallpaperBlur = 0.0f;
  m_wallpaperTint = 0.0f;
  m_wallpaperDirty = true;
}

void GreeterSurface::applyConfiguredWallpaper() {
  if (!m_wallpaperAppearance.has_value()) {
    clearWallpaperDisplay();
    return;
  }

  const auto wallpaper = m_wallpaperAppearance->wallpaperForOutput(m_boundOutputName);
  if (!wallpaper.has_value()) {
    clearWallpaperDisplay();
    return;
  }

  m_wallpaperPath = wallpaper->path;
  m_wallpaperFillMode = wallpaper->fillMode;
  m_wallpaperFillColor = wallpaper->fillColor;
  m_wallpaperBlur = wallpaper->blur;
  m_wallpaperTint = wallpaper->tint;
  m_hasWallpaper = !m_wallpaperPath.empty() || m_wallpaperFillColor.a > 0.0f;
  m_wallpaperDirty = true;
}

void GreeterSurface::applyScheme(const std::size_t schemeIndex) {
  if (schemeIndex >= m_schemeNames.size()) {
    return;
  }

  m_selectedScheme = schemeIndex;
  if (isSyncedScheme(schemeIndex)) {
    if (!m_syncedAppearance.has_value()) {
      m_syncedAppearance = loadGreeterSyncedAppearance();
    }
    if (!m_syncedAppearance.has_value()) {
      if (const auto fallback = findSchemeIndex("Noctalia")) {
        applyScheme(*fallback);
      }
      return;
    }

    setPalette(m_syncedAppearance->palette);
    Style::setCornerRadiusScale(m_syncedAppearance->cornerRadiusScale);
    if (m_renderContext != nullptr && !m_syncedAppearance->fontFamily.empty()) {
      m_renderContext->setTextFontFamily(m_syncedAppearance->fontFamily);
    }
    applyConfiguredWallpaper();
    return;
  }

  if (const auto* builtinPalette = noctalia::theme::findBuiltinPalette(m_schemeNames[schemeIndex])) {
    setPalette(builtinPalette->dark.palette);
  }
  Style::setCornerRadiusScale(1.0f);
  applyConfiguredWallpaper();
}

void GreeterSurface::syncHeaderUserAvatar(
    Renderer& renderer, const float size, const float panelX, const float panelWidth, const float headerY
) {
  const bool canShowAvatar = !m_users.empty()
      && m_selectedUser < m_users.size()
      && m_selectedUser < m_userIconPaths.size()
      && m_headerUserAvatar != nullptr
      && m_renderContext != nullptr;
  const std::string iconPath = canShowAvatar ? m_userIconPaths[m_selectedUser] : std::string{};
  // size is logical; decode at buffer resolution so HiDPI outputs stay sharp.
  const int avatarPixelSize = canShowAvatar ? static_cast<int>(std::lround(size * m_renderContext->renderScale())) : 0;

  if (canShowAvatar
      && !iconPath.empty()
      && (iconPath != m_loadedHeaderAvatarPath || avatarPixelSize != m_loadedHeaderAvatarPixelSize)) {
    if (m_headerAvatarTexture.id != 0) {
      m_renderContext->textureManager().unload(m_headerAvatarTexture);
      m_headerAvatarTexture = {};
    }
    m_loadedHeaderAvatarPath = iconPath;
    m_loadedHeaderAvatarPixelSize = avatarPixelSize;
    m_headerAvatarTexture = m_renderContext->textureManager().loadFromFile(iconPath, avatarPixelSize, true);
  }

  if (!canShowAvatar || iconPath.empty() || m_headerAvatarTexture.id == 0) {
    if (m_headerUserAvatar != nullptr) {
      m_headerUserAvatar->setVisible(false);
    }
    if (m_headerUserGlyph != nullptr) {
      m_headerUserGlyph->setVisible(true);
      m_headerUserGlyph->setGlyphSize(size);
      m_headerUserGlyph->setColor(colorForRole(ColorRole::OnSurface));
      (void)m_headerUserGlyph->measure(renderer);
      const auto glyphMetrics = renderer.measureGlyph(m_headerUserGlyph->codepoint(), m_headerUserGlyph->fontSize());
      const float glyphY = headerY + std::round(size * 0.5f - (glyphMetrics.top + glyphMetrics.bottom) * 0.5f);
      m_headerUserGlyph->setPosition(
          std::round(panelX + panelWidth * 0.5f - (glyphMetrics.left + glyphMetrics.right) * 0.5f), glyphY
      );
    }
    return;
  }

  if (m_headerUserGlyph != nullptr) {
    m_headerUserGlyph->setVisible(false);
  }

  const float avatarX = std::round(panelX + panelWidth * 0.5f - size * 0.5f);
  const float avatarY = headerY;
  m_headerUserAvatar->setTextureId(m_headerAvatarTexture.id);
  m_headerUserAvatar->setTextureSize(m_headerAvatarTexture.width, m_headerAvatarTexture.height);
  m_headerUserAvatar->setTint({1.0f, 1.0f, 1.0f, 1.0f});
  m_headerUserAvatar->setRadius(size * 0.5f);
  m_headerUserAvatar->setBorder(colorForRole(ColorRole::Primary), Style::borderWidth() * kHeaderAvatarBorderScale);
  m_headerUserAvatar->setFitMode(ImageFitMode::Cover);
  m_headerUserAvatar->setSize(size, size);
  m_headerUserAvatar->setPosition(avatarX, avatarY);
  m_headerUserAvatar->setVisible(true);
}

void GreeterSurface::syncWallpaperTexture() {
  if (!m_wallpaperDirty || m_wallpaper == nullptr || m_renderContext == nullptr) {
    return;
  }

  if (m_wallpaperTexture.id != 0) {
    m_renderContext->textureManager().unload(m_wallpaperTexture);
    m_wallpaperTexture = {};
  }

  const auto useFillColor = [this]() {
    if (m_wallpaperFillColor.a <= 0.0f) {
      return false;
    }
    m_wallpaper->setSources(
        WallpaperSourceKind::Color, {}, m_wallpaperFillColor, WallpaperSourceKind::Color, {}, m_wallpaperFillColor,
        0.0f, 0.0f, 0.0f, 0.0f
    );
    m_wallpaper->setTransition(WallpaperTransition::Fade, 0.0f, TransitionParams{});
    m_wallpaper->setFillMode(m_wallpaperFillMode);
    m_wallpaper->setFillColor(m_wallpaperFillColor);
    return true;
  };

  Color color;
  if (parseColorWallpaperPath(m_wallpaperPath, color)) {
    m_wallpaper->setSources(
        WallpaperSourceKind::Color, {}, color, WallpaperSourceKind::Color, {}, color, 0.0f, 0.0f, 0.0f, 0.0f
    );
    m_wallpaper->setTransition(WallpaperTransition::Fade, 0.0f, TransitionParams{});
    m_wallpaper->setFillMode(m_wallpaperFillMode);
    m_wallpaper->setFillColor(m_wallpaperFillColor);
  } else if (!m_wallpaperPath.empty()) {
    std::error_code ec;
    if (std::filesystem::is_regular_file(m_wallpaperPath, ec) && !ec) {
      m_wallpaperTexture = m_renderContext->textureManager().loadFromFile(m_wallpaperPath, 0, true);
      if (m_wallpaperTexture.id != 0) {
        m_wallpaper->setTextures(
            m_wallpaperTexture.id, {}, static_cast<float>(m_wallpaperTexture.width),
            static_cast<float>(m_wallpaperTexture.height), 0.0f, 0.0f
        );
        m_wallpaper->setTransition(WallpaperTransition::Fade, 0.0f, TransitionParams{});
        m_wallpaper->setFillMode(m_wallpaperFillMode);
        m_wallpaper->setFillColor(m_wallpaperFillColor);
      } else {
        if (!useFillColor()) {
          m_wallpaper->setTextures({}, {}, 0.0f, 0.0f, 0.0f, 0.0f);
          m_hasWallpaper = false;
        }
      }
    } else {
      if (!useFillColor()) {
        m_wallpaper->setTextures({}, {}, 0.0f, 0.0f, 0.0f, 0.0f);
        m_hasWallpaper = false;
      }
    }
  } else if (!useFillColor()) {
    m_wallpaper->setTextures({}, {}, 0.0f, 0.0f, 0.0f, 0.0f);
  }

  m_wallpaperDirty = false;
}

void GreeterSurface::loadPreferences() {
  const auto prefs = greeter::loadGreeterPreferences();
  m_allowEmptyPassword = prefs.allowEmptyPassword;
  m_autoStartPam = prefs.autoStartPam;
  const auto initialSession = greeter::resolveInitialSessionName(prefs);

  if (initialSession.has_value()) {
    if (const auto index = greeter::findSessionIndex(m_sessions, *initialSession)) {
      m_selectedSession = *index;
    }
  }

  if (prefs.scheme.has_value()) {
    for (std::size_t i = 0; i < m_schemeNames.size(); ++i) {
      if (m_schemeNames[i] == *prefs.scheme) {
        m_selectedScheme = i;
        break;
      }
    }
  }

  m_hideLogo = prefs.hideLogo;
  m_powerButtonsPosition = prefs.powerButtonsPosition.value_or("bottom-right");
  m_schemeSelectorPosition = prefs.schemeSelectorPosition.value_or("top-right");
  m_clockEnabled = prefs.clockEnabled;
  m_clockPosition = prefs.clockPosition;
  m_clockTimeFormat = prefs.clockTimeFormat;
  m_clockDateFormat = prefs.clockDateFormat;
  m_clockTimeFontSize = prefs.clockTimeFontSize;
  m_clockDateFontSize = prefs.clockDateFontSize;
}

void GreeterSurface::savePreferences() const {
  greeter::GreeterPreferences prefs;
  if (m_selectedSession < m_sessions.size()) {
    prefs.session = m_sessions[m_selectedSession].name;
  }
  if (m_selectedScheme < m_schemeNames.size()) {
    prefs.scheme = m_schemeNames[m_selectedScheme];
  }

  if (!greeter::saveGreeterPreferences(prefs)) {
    kLog.warn("failed to save sync.toml (check permissions on {})", greeter::greeterSyncPath().string());
  }
}

void GreeterSurface::toggleUserMenu() {
  if (m_userMenuOpen) {
    m_userMenuOpen = false;
    m_userMenuSearchQuery.clear();
    if (m_userMenuSearchField != nullptr) {
      m_userMenuSearchField->setValue("");
    }
  } else {
    openUserMenu();
    return;
  }
  requestLayout();
}

void GreeterSurface::openUserMenu() {
  if (m_userMenuOpen || m_passwordVisible || !showsUserDropdown()) {
    return;
  }
  m_userMenuOpen = true;
  m_sessionMenuOpen = false;
  // Padlocks as of now: a session may have opened or closed since the list was loaded.
  m_openSessionUsers = greeter::openSessionUsers();
  clearSessionMenu();
  m_userMenuSearchQuery.clear();
  if (m_userMenuSearchField != nullptr) {
    m_userMenuSearchField->setValue("");
  }
  m_userMenuScrollOffset = 0;
  m_userMenuSearchFocusPending = true;
  requestLayout();
}

void GreeterSurface::toggleSessionMenu() {
  m_sessionMenuOpen = !m_sessionMenuOpen;
  if (m_sessionMenuOpen) {
    m_userMenuOpen = false;
    m_schemeMenuOpen = false;
    clearUserMenu();
    clearSchemeMenu();
  }
  m_menuHighlight = -1;
  m_sessionMenuScroll.offset = 0;
  m_menuScrollRemainder = 0.0f;
  requestLayout();
}

void GreeterSurface::toggleSchemeMenu() {
  // Don't toggle the menu if the selector is hidden
  if (m_schemeSelectorPosition == "hidden" && m_schemeMenuOpen) {
    m_schemeMenuOpen = false;
    requestLayout();
    return;
  }
  m_schemeMenuOpen = !m_schemeMenuOpen;
  if (m_schemeMenuOpen) {
    m_userMenuOpen = false;
    m_sessionMenuOpen = false;
    clearUserMenu();
    clearSessionMenu();
  }
  m_menuHighlight = -1;
  m_schemeMenuScroll.offset = 0;
  m_menuScrollRemainder = 0.0f;
  requestLayout();
}

void GreeterSurface::closeMenus() {
  m_userMenuOpen = false;
  m_sessionMenuOpen = false;
  m_schemeMenuOpen = false;
  m_userMenuSearchQuery.clear();
  m_menuHighlight = -1;
  clearUserMenu();
  clearSessionMenu();
  clearSchemeMenu();
}

InputArea* GreeterSurface::menuReturnFocusTarget() const {
  // The session and scheme selectors are a detour from the only control that
  // matters on the password step, and the pointer path cannot infer this from the
  // previous focus: a click focuses the selector before its handler runs, so
  // "where focus was" is already the selector itself. Naming the password field
  // outright keeps keyboard, focus-ring and pointer opens behaving alike.
  if (!m_passwordVisible || m_passwordField == nullptr) {
    return nullptr;
  }
  return m_passwordField->inputArea();
}

void GreeterSurface::closeMenusAndRestoreFocus() {
  InputArea* owner = m_userMenuOpen ? m_userSelectArea
      : m_sessionMenuOpen           ? m_sessionSelectArea
      : m_schemeMenuOpen            ? m_schemeSelectArea
                                    : nullptr;
  InputArea* target = owner;
  // The user menu belongs to the step before the password field exists.
  if (m_sessionMenuOpen || m_schemeMenuOpen) {
    if (InputArea* passwordArea = menuReturnFocusTarget(); passwordArea != nullptr) {
      target = passwordArea;
    }
  }
  closeMenus();
  if (target != nullptr) {
    m_inputDispatcher.setFocus(target);
  }
  requestLayout();
}

void GreeterSurface::selectSession(std::size_t index) {
  if (index >= m_sessions.size()) {
    return;
  }
  m_selectedSession = index;
  refreshSelectionLabels();
  savePreferences();
  m_sessionMenuOpen = false;
  m_menuHighlight = -1;
  InputArea* sessionFocus = menuReturnFocusTarget();
  if (sessionFocus == nullptr) {
    sessionFocus = m_sessionSelectArea;
  }
  if (sessionFocus != nullptr) {
    m_inputDispatcher.setFocus(sessionFocus);
  }
  notifyStateChanged();
  commitImmediateFrame(true);
}

void GreeterSurface::selectScheme(std::size_t index) {
  if (index >= m_schemeNames.size()) {
    return;
  }
  applyScheme(index);
  refreshSelectionLabels();
  savePreferences();
  m_schemeMenuOpen = false;
  m_menuHighlight = -1;
  InputArea* schemeFocus = menuReturnFocusTarget();
  if (schemeFocus == nullptr) {
    schemeFocus = m_schemeSelectArea;
  }
  if (schemeFocus != nullptr) {
    m_inputDispatcher.setFocus(schemeFocus);
  }
  notifyStateChanged();
  commitImmediateFrame(true);
}

void GreeterSurface::runBackAction() {
  if (!showsUserDropdown()) {
    return;
  }
  if (m_onUserSelectionRequested && !m_onUserSelectionRequested()) {
    return;
  }
  m_passwordVisible = false;
  m_passwordField->setValue("");
  m_password.clear();
  updateStatus(m_authCancelRequested || m_sharedAuthBlocked ? kAuthCancelStatus : "", false);
  if (authSessionLive()) {
    m_restartFingerprintAfterCancel = false;
    (void)resetAuthSession();
    syncAuthInteractivity();
  }
  if (m_userSelectArea != nullptr) {
    m_inputDispatcher.setFocus(m_userSelectArea);
  }
  notifyStateChanged();
  commitImmediateFrame(true);
}

bool GreeterSurface::menuOpen() const noexcept { return m_userMenuOpen || m_sessionMenuOpen || m_schemeMenuOpen; }

void GreeterSurface::rebuildFocusRing() {
  InputArea* previouslyFocused = InputArea::getFocused();
  m_focusRing.clear();

  if (m_passwordVisible) {
    if (m_passwordField != nullptr && m_passwordField->inputArea() != nullptr) {
      m_focusRing.push_back({m_passwordField->inputArea(), {}});
    }
    if (m_loginButton != nullptr && m_loginButton->inputArea() != nullptr) {
      m_focusRing.push_back({m_loginButton->inputArea(), [this]() { tryAuthenticate(); }});
    }
    if (m_backButton != nullptr && m_backButton->inputArea() != nullptr && showsUserDropdown()) {
      m_focusRing.push_back({m_backButton->inputArea(), [this]() { runBackAction(); }});
    }
  } else if (showsUserDropdown() && m_userSelectArea != nullptr) {
    m_focusRing.push_back({m_userSelectArea, [this]() {
                             if (!m_passwordVisible && m_selectedUser < m_users.size()) {
                               enterPasswordStep(m_selectedUser);
                             }
                           }});
  }

  if (m_sessionSelectArea != nullptr) {
    m_focusRing.push_back({m_sessionSelectArea, [this]() { toggleSessionMenu(); }});
  }
  if (m_schemeSelectArea != nullptr && m_schemeSelectArea->visible()) {
    m_focusRing.push_back({m_schemeSelectArea, [this]() { toggleSchemeMenu(); }});
  }

  if (m_firmwareButton != nullptr && m_firmwareButton->inputArea() != nullptr && m_firmwareButton->visible()) {
    m_focusRing.push_back({m_firmwareButton->inputArea(), []() { power::rebootToFirmwareSetup(); }});
  }
  if (m_rebootButton != nullptr && m_rebootButton->inputArea() != nullptr && m_rebootButton->visible()) {
    m_focusRing.push_back({m_rebootButton->inputArea(), []() { power::reboot(); }});
  }
  if (m_shutdownButton != nullptr && m_shutdownButton->inputArea() != nullptr && m_shutdownButton->visible()) {
    m_focusRing.push_back({m_shutdownButton->inputArea(), []() { power::powerOff(); }});
  }

  // Keep focus on whatever was focused before the rebuild, if still present.
  m_focusIndex = -1;
  for (std::size_t i = 0; i < m_focusRing.size(); ++i) {
    if (m_focusRing[i].area == previouslyFocused) {
      m_focusIndex = static_cast<std::ptrdiff_t>(i);
      break;
    }
  }
}

float GreeterSurface::measureIconSelectorWidth(Glyph* icon, Glyph* chevron) const {
  if (m_renderContext == nullptr) {
    return Style::controlHeightSm();
  }

  auto& renderer = *m_renderContext;
  float width = Style::spaceMd() * 2.0f + Style::spaceSm();
  if (icon != nullptr) {
    (void)icon->measure(renderer);
    const auto iconMetrics = renderer.measureGlyph(icon->codepoint(), icon->fontSize());
    width += iconMetrics.right - iconMetrics.left;
  }
  if (chevron != nullptr) {
    width += Style::spaceSm();
    (void)chevron->measure(renderer);
    const auto chevronMetrics = renderer.measureGlyph(chevron->codepoint(), chevron->fontSize());
    width += chevronMetrics.right - chevronMetrics.left;
  }
  return std::max(width, Style::controlHeightSm());
}

void GreeterSurface::layoutSelector(
    Box* box, Glyph* icon, Glyph* chevron, InputArea* area, float x, float y, float w, float h
) {
  auto* renderer = m_renderContext;
  if (renderer == nullptr || box == nullptr || chevron == nullptr || area == nullptr) {
    return;
  }

  applySelectorBoxStyle(box, area);
  box->setVisible(true);
  box->setPosition(x, y);
  box->setSize(w, h);
  box->layout(*renderer);

  if (icon != nullptr) {
    icon->setVisible(true);
    icon->setColor(colorForRole(ColorRole::OnSurfaceVariant));
    (void)icon->measure(*renderer);
    const auto iconMetrics = renderer->measureGlyph(icon->codepoint(), icon->fontSize());
    const float iconY = y + std::round(h * 0.5f - (iconMetrics.top + iconMetrics.bottom) * 0.5f);
    icon->setPosition(x + Style::spaceMd(), iconY);
  }

  chevron->setVisible(true);
  chevron->setColor(colorForRole(ColorRole::OnSurfaceVariant));
  (void)chevron->measure(*renderer);
  const auto glyphMetrics = renderer->measureGlyph(chevron->codepoint(), chevron->fontSize());
  const float glyphW = glyphMetrics.right - glyphMetrics.left;
  const float glyphY = y + std::round(h * 0.5f - (glyphMetrics.top + glyphMetrics.bottom) * 0.5f);
  chevron->setPosition(x + w - Style::spaceMd() - glyphW, glyphY);

  area->setVisible(true);
  area->setPosition(x, y);
  area->setSize(w, h);
}

void GreeterSurface::applySelectorBoxStyle(Box* box, const InputArea* area) {
  if (box == nullptr) {
    return;
  }
  const bool menuOpen = (box == m_schemeSelectBox && m_schemeMenuOpen) || (box == m_userSelectBox && m_userMenuOpen);
  const bool active = menuOpen || (area != nullptr && area->focused());
  box->setStyle(
      RoundedRectStyle{
          .fill = active ? colorForRole(ColorRole::Surface) : colorForRole(ColorRole::SurfaceVariant),
          .border = active ? colorForRole(ColorRole::Primary) : colorForRole(ColorRole::Outline),
          .fillMode = FillMode::Solid,
          .radius = Style::scaledRadiusLg(),
          .softness = 1.0f,
          .borderWidth = active ? std::max(Style::borderWidth(), Style::borderWidth() * 2.0f) : Style::borderWidth(),
      }
  );
}

void GreeterSurface::syncPanelUserChrome() {
  if (m_userSelectBox == nullptr || m_userSelectArea == nullptr) {
    return;
  }

  const InputArea* area = m_userSelectArea;
  const bool active = m_userMenuOpen || area->focused();

  m_userSelectBox->setStyle(
      RoundedRectStyle{
          .fill = active ? colorForRole(ColorRole::Secondary) : colorForRole(ColorRole::Surface),
          .border = active ? colorForRole(ColorRole::Primary) : colorForRole(ColorRole::Outline),
          .fillMode = FillMode::Solid,
          .radius = Style::scaledRadiusLg(),
          .softness = 1.0f,
          .borderWidth = active ? std::max(Style::borderWidth(), Style::borderWidth() * 2.0f) : Style::borderWidth(),
      }
  );

  const Color labelColor = active ? colorForRole(ColorRole::OnSecondary) : colorForRole(ColorRole::OnSurface);
  const Color iconColor = active ? colorForRole(ColorRole::OnSecondary) : colorForRole(ColorRole::OnSurfaceVariant);
  if (m_userSelectLabel != nullptr) {
    m_userSelectLabel->setColor(labelColor);
  }
  if (m_userSelectIcon != nullptr) {
    m_userSelectIcon->setColor(iconColor);
  }
  if (m_userSelectGlyph != nullptr) {
    m_userSelectGlyph->setColor(iconColor);
  }
  if (m_userMenuSearchField != nullptr) {
    m_userMenuSearchField->setActiveChrome(m_userMenuOpen);
  }
}

void GreeterSurface::layoutPanelUserSelector(float x, float y, float w, float h) {
  auto* renderer = m_renderContext;
  if (renderer == nullptr
      || m_userSelectBox == nullptr
      || m_userSelectLabel == nullptr
      || m_userSelectGlyph == nullptr
      || m_userSelectArea == nullptr) {
    return;
  }

  syncPanelUserChrome();
  m_userSelectBox->setVisible(true);
  m_userSelectBox->setPosition(x, y);
  m_userSelectBox->setSize(w, h);
  m_userSelectBox->layout(*renderer);

  float textX = x + Style::spaceMd();
  float chevronReserve = Style::spaceMd();
  if (m_userSelectGlyph != nullptr) {
    (void)m_userSelectGlyph->measure(*renderer);
    const auto chevronMetrics = renderer->measureGlyph(m_userSelectGlyph->codepoint(), m_userSelectGlyph->fontSize());
    chevronReserve += chevronMetrics.right - chevronMetrics.left;
  }

  if (m_userSelectIcon != nullptr) {
    m_userSelectIcon->setVisible(true);
    (void)m_userSelectIcon->measure(*renderer);
    const auto iconMetrics = renderer->measureGlyph(m_userSelectIcon->codepoint(), m_userSelectIcon->fontSize());
    const float iconW = iconMetrics.right - iconMetrics.left;
    const float iconY = y + std::round(h * 0.5f - (iconMetrics.top + iconMetrics.bottom) * 0.5f);
    m_userSelectIcon->setPosition(textX, iconY);
    textX += iconW + Style::spaceSm();
  }

  const float fieldW = std::max(0.0f, w - (textX - x) - chevronReserve - Style::spaceSm());
  const float openFieldX = x + Style::spaceMd();
  const float openFieldW = std::max(0.0f, w - Style::spaceMd() - chevronReserve - Style::spaceSm());

  if (m_userMenuOpen && m_userMenuSearchField != nullptr) {
    if (m_userSelectIcon != nullptr) {
      m_userSelectIcon->setVisible(false);
    }
    m_userSelectLabel->setVisible(false);
    m_userSelectArea->setVisible(false);
    m_userMenuSearchField->setVisible(true);
    layoutUserMenuSearchField(openFieldX, y, openFieldW, h);
  } else {
    if (m_userMenuSearchField != nullptr) {
      m_userMenuSearchField->setVisible(false);
    }
    m_userSelectLabel->setVisible(true);
    m_userSelectLabel->setMaxWidth(fieldW);
    m_userSelectLabel->measure(*renderer);
    m_userSelectLabel->setPosition(textX, y + std::round((h - m_userSelectLabel->height()) * 0.5f));
    m_userSelectArea->setVisible(true);
    m_userSelectArea->setPosition(x, y);
    m_userSelectArea->setSize(w, h);
  }

  m_userSelectGlyph->setVisible(true);
  (void)m_userSelectGlyph->measure(*renderer);
  const auto glyphMetrics = renderer->measureGlyph(m_userSelectGlyph->codepoint(), m_userSelectGlyph->fontSize());
  const float glyphW = glyphMetrics.right - glyphMetrics.left;
  const float glyphY = y + std::round(h * 0.5f - (glyphMetrics.top + glyphMetrics.bottom) * 0.5f);
  m_userSelectGlyph->setPosition(x + w - Style::spaceMd() - glyphW, glyphY);
}

void GreeterSurface::syncPanelSessionChrome() {
  if (m_sessionSelectBox == nullptr || m_sessionSelectArea == nullptr) {
    return;
  }

  const InputArea* area = m_sessionSelectArea;
  const bool active = m_sessionMenuOpen || area->focused();

  m_sessionSelectBox->setStyle(
      RoundedRectStyle{
          .fill = active ? colorForRole(ColorRole::Secondary) : colorForRole(ColorRole::Surface),
          .border = active ? colorForRole(ColorRole::Primary) : colorForRole(ColorRole::Outline),
          .fillMode = FillMode::Solid,
          .radius = Style::scaledRadiusLg(),
          .softness = 1.0f,
          .borderWidth = active ? std::max(Style::borderWidth(), Style::borderWidth() * 2.0f) : Style::borderWidth(),
      }
  );

  const Color labelColor = active ? colorForRole(ColorRole::OnSecondary) : colorForRole(ColorRole::OnSurface);
  const Color iconColor = active ? colorForRole(ColorRole::OnSecondary) : colorForRole(ColorRole::OnSurfaceVariant);
  if (m_sessionSelectLabel != nullptr) {
    m_sessionSelectLabel->setColor(labelColor);
  }
  if (m_sessionSelectIcon != nullptr) {
    m_sessionSelectIcon->setColor(iconColor);
  }
  if (m_sessionSelectGlyph != nullptr) {
    m_sessionSelectGlyph->setColor(iconColor);
  }
}

void GreeterSurface::layoutPanelSessionSelector(float x, float y, float w, float h) {
  auto* renderer = m_renderContext;
  if (renderer == nullptr
      || m_sessionSelectBox == nullptr
      || m_sessionSelectLabel == nullptr
      || m_sessionSelectGlyph == nullptr
      || m_sessionSelectArea == nullptr) {
    return;
  }

  syncPanelSessionChrome();
  m_sessionSelectBox->setVisible(true);
  m_sessionSelectBox->setPosition(x, y);
  m_sessionSelectBox->setSize(w, h);
  m_sessionSelectBox->layout(*renderer);

  float textX = x + Style::spaceMd();
  float chevronReserve = Style::spaceMd();
  if (m_sessionSelectGlyph != nullptr) {
    (void)m_sessionSelectGlyph->measure(*renderer);
    const auto chevronMetrics =
        renderer->measureGlyph(m_sessionSelectGlyph->codepoint(), m_sessionSelectGlyph->fontSize());
    chevronReserve += chevronMetrics.right - chevronMetrics.left;
  }

  if (m_sessionSelectIcon != nullptr) {
    m_sessionSelectIcon->setVisible(true);
    (void)m_sessionSelectIcon->measure(*renderer);
    const auto iconMetrics = renderer->measureGlyph(m_sessionSelectIcon->codepoint(), m_sessionSelectIcon->fontSize());
    const float iconW = iconMetrics.right - iconMetrics.left;
    const float iconY = y + std::round(h * 0.5f - (iconMetrics.top + iconMetrics.bottom) * 0.5f);
    m_sessionSelectIcon->setPosition(textX, iconY);
    textX += iconW + Style::spaceSm();
  }

  m_sessionSelectLabel->setVisible(true);
  m_sessionSelectLabel->setMaxWidth(std::max(0.0f, w - (textX - x) - chevronReserve - Style::spaceSm()));
  m_sessionSelectLabel->measure(*renderer);
  m_sessionSelectLabel->setPosition(textX, y + std::round((h - m_sessionSelectLabel->height()) * 0.5f));

  m_sessionSelectGlyph->setVisible(true);
  (void)m_sessionSelectGlyph->measure(*renderer);
  const auto glyphMetrics = renderer->measureGlyph(m_sessionSelectGlyph->codepoint(), m_sessionSelectGlyph->fontSize());
  const float glyphW = glyphMetrics.right - glyphMetrics.left;
  const float glyphY = y + std::round(h * 0.5f - (glyphMetrics.top + glyphMetrics.bottom) * 0.5f);
  m_sessionSelectGlyph->setPosition(x + w - Style::spaceMd() - glyphW, glyphY);

  m_sessionSelectArea->setVisible(true);
  m_sessionSelectArea->setPosition(x, y);
  m_sessionSelectArea->setSize(w, h);
}

std::ptrdiff_t GreeterSurface::defaultFocusIndex() const {
  if (m_focusRing.empty()) {
    return 0;
  }

  if (m_passwordVisible && m_passwordField != nullptr && m_passwordField->inputArea() != nullptr) {
    for (std::size_t i = 0; i < m_focusRing.size(); ++i) {
      if (m_focusRing[i].area == m_passwordField->inputArea()) {
        return static_cast<std::ptrdiff_t>(i);
      }
    }
  }

  if (!m_passwordVisible && showsUserDropdown() && m_userSelectArea != nullptr) {
    for (std::size_t i = 0; i < m_focusRing.size(); ++i) {
      if (m_focusRing[i].area == m_userSelectArea) {
        return static_cast<std::ptrdiff_t>(i);
      }
    }
  }

  return 0;
}

void GreeterSurface::syncFocusIndexFromFocused() {
  InputArea* focused = InputArea::getFocused();
  if (focused == nullptr) {
    return;
  }
  for (std::size_t i = 0; i < m_focusRing.size(); ++i) {
    if (m_focusRing[i].area == focused) {
      m_focusIndex = static_cast<std::ptrdiff_t>(i);
      return;
    }
  }
}

void GreeterSurface::layoutPowerButtons(float ox, float oy, float sw, float sh) {
  auto* renderer = m_renderContext;
  if (renderer == nullptr) {
    return;
  }

  // Handle hidden position
  if (m_powerButtonsPosition == "hidden") {
    m_shutdownButton->setVisible(false);
    m_rebootButton->setVisible(false);
    if (m_firmwareButton != nullptr) {
      m_firmwareButton->setVisible(false);
    }
    return;
  }

  const float size = Style::controlHeight();
  const float margin = Style::spaceLg();
  const float gap = Style::spaceSm();

  // Determine anchor position based on config
  float y;
  const bool sharesSchemeCorner =
      m_schemeSelectorPosition != "hidden" && m_powerButtonsPosition == m_schemeSelectorPosition;
  const float schemeOffset = sharesSchemeCorner ? Style::controlHeightSm() + gap : 0.0f;
  if (m_powerButtonsPosition == "top-left" || m_powerButtonsPosition == "top-right") {
    y = oy + margin + schemeOffset;
  } else {
    // Default: bottom-left or bottom-right
    y = oy + sh - size - margin - schemeOffset;
  }

  const auto place = [&](Button* btn, float x) {
    if (btn == nullptr) {
      return;
    }
    btn->setVisible(true);
    btn->setRadius(Style::scaledRadius(Style::controlHeightBase * 0.5f));
    btn->setSize(size, size);
    btn->setPosition(x, y);
    btn->layout(*renderer);
    if (Glyph* glyph = btn->glyph()) {
      (void)glyph->measure(*renderer);
      const auto metrics = renderer->measureGlyph(glyph->codepoint(), glyph->fontSize());
      const float glyphW = metrics.right - metrics.left;
      const float glyphH = metrics.bottom - metrics.top;
      glyph->setPosition(
          std::round(size * 0.5f - (metrics.left + metrics.right) * 0.5f),
          std::round(size * 0.5f - (metrics.top + metrics.bottom) * 0.5f)
      );
      glyph->setSize(std::max(glyphW, 1.0f), std::max(glyphH, 1.0f));
    }
  };

  // Determine horizontal placement: right-aligned (default) or left-aligned
  if (m_powerButtonsPosition == "bottom-left" || m_powerButtonsPosition == "top-left") {
    // Left-aligned: firmware → reboot → shutdown (left to right)
    float x = ox + margin;
    if (m_firmwareButton != nullptr) {
      place(m_firmwareButton, x);
      x += size + gap;
    }
    place(m_rebootButton, x);
    x += size + gap;
    place(m_shutdownButton, x);
  } else {
    // Right-aligned (default): shutdown → reboot → firmware (right to left)
    float x = ox + sw - size - margin;
    place(m_shutdownButton, x);
    x -= size + gap;
    place(m_rebootButton, x);
    if (m_firmwareButton != nullptr) {
      x -= size + gap;
      place(m_firmwareButton, x);
    }
  }
}

void GreeterSurface::layoutClock(
    const float ox, const float oy, const float sw, const float sh, const float panelX, const float panelY,
    const float panelWidth, const float panelHeight
) {
  if (m_renderContext == nullptr || m_clockTimeLabel == nullptr || m_clockDateLabel == nullptr) {
    return;
  }
  if (!m_clockEnabled || (m_clockTimeLabel->text().empty() && m_clockDateLabel->text().empty())) {
    m_clockTimeLabel->setVisible(false);
    m_clockDateLabel->setVisible(false);
    return;
  }

  m_clockTimeLabel->setVisible(!m_clockTimeLabel->text().empty());
  m_clockDateLabel->setVisible(!m_clockDateLabel->text().empty());
  m_clockTimeLabel->setColor(colorForRole(ColorRole::OnSurface));
  m_clockDateLabel->setColor(colorForRole(ColorRole::OnSurfaceVariant));

  const float margin = Style::spaceLg();
  const float lineGap = Style::spaceXs();
  const float widthLimit = std::max(1.0f, std::min(panelWidth, sw - margin * 2.0f));
  m_clockTimeLabel->setMaxWidth(widthLimit);
  m_clockDateLabel->setMaxWidth(widthLimit);
  if (m_clockTimeLabel->visible()) {
    m_clockTimeLabel->measure(*m_renderContext);
  }
  if (m_clockDateLabel->visible()) {
    m_clockDateLabel->measure(*m_renderContext);
  }
  const float blockWidth = std::max(
      m_clockTimeLabel->visible() ? m_clockTimeLabel->width() : 0.0f,
      m_clockDateLabel->visible() ? m_clockDateLabel->width() : 0.0f
  );

  const auto blockHeight = [this, lineGap]() {
    const float timeHeight = m_clockTimeLabel->visible() ? m_clockTimeLabel->height() : 0.0f;
    const float dateHeight = m_clockDateLabel->visible() ? m_clockDateLabel->height() : 0.0f;
    return timeHeight + dateHeight + (m_clockTimeLabel->visible() && m_clockDateLabel->visible() ? lineGap : 0.0f);
  };

  float totalHeight = blockHeight();
  float blockX = panelX + (panelWidth - blockWidth) * 0.5f;
  float blockY = 0.0f;
  if (m_clockPosition == "above-panel") {
    float minimumY = oy + margin;
    if (m_configErrorBanner != nullptr && m_configErrorBanner->visible()) {
      minimumY = std::max(minimumY, m_configErrorBanner->y() + m_configErrorBanner->height() + Style::spaceSm());
    }
    blockY = panelY - totalHeight - Style::spaceXl();
    if (blockY < minimumY && m_clockDateLabel->visible()) {
      m_clockDateLabel->setVisible(false);
      totalHeight = blockHeight();
      blockY = panelY - totalHeight - Style::spaceXl();
    }
    if (blockY < minimumY) {
      m_clockTimeLabel->setVisible(false);
      m_clockDateLabel->setVisible(false);
      return;
    }
  } else if (m_clockPosition == "top-center" || m_clockPosition == "bottom-center") {
    const bool onBottom = m_clockPosition == "bottom-center";
    blockX = ox + (sw - blockWidth) * 0.5f;
    if (onBottom) {
      const float logoTop =
          m_bottomBrandLogo != nullptr && m_bottomBrandLogo->visible() ? m_bottomBrandLogo->y() : oy + sh - margin;
      blockY = logoTop
          - totalHeight
          - (m_bottomBrandLogo != nullptr && m_bottomBrandLogo->visible() ? Style::spaceSm() : 0.0f);
      const float maximumPanelY = panelY + panelHeight + Style::spaceXl();
      if (blockY < maximumPanelY && m_clockDateLabel->visible()) {
        m_clockDateLabel->setVisible(false);
        totalHeight = blockHeight();
        blockY = logoTop
            - totalHeight
            - (m_bottomBrandLogo != nullptr && m_bottomBrandLogo->visible() ? Style::spaceSm() : 0.0f);
      }
      if (blockY < maximumPanelY) {
        m_clockTimeLabel->setVisible(false);
        m_clockDateLabel->setVisible(false);
        return;
      }
    } else {
      blockY = oy + margin;
      if (m_configErrorBanner != nullptr && m_configErrorBanner->visible()) {
        blockY = m_configErrorBanner->y() + m_configErrorBanner->height() + Style::spaceSm();
      }
      const float panelLimit = panelY - Style::spaceXl();
      if (blockY + totalHeight > panelLimit && m_clockDateLabel->visible()) {
        m_clockDateLabel->setVisible(false);
        totalHeight = blockHeight();
      }
      if (blockY + totalHeight > panelLimit) {
        m_clockTimeLabel->setVisible(false);
        m_clockDateLabel->setVisible(false);
        return;
      }
    }
  } else {
    const bool onRight = m_clockPosition == "top-right" || m_clockPosition == "bottom-right";
    const bool onBottom = m_clockPosition == "bottom-left" || m_clockPosition == "bottom-right";
    float occupied = 0.0f;
    if (m_schemeSelectorPosition != "hidden" && m_schemeSelectorPosition == m_clockPosition) {
      occupied += Style::controlHeightSm() + Style::spaceSm();
    }
    if (m_powerButtonsPosition != "hidden" && m_powerButtonsPosition == m_clockPosition) {
      occupied += Style::controlHeight() + Style::spaceSm();
    }
    blockX = onRight ? ox + sw - margin - blockWidth : ox + margin;
    blockY = onBottom ? oy + sh - margin - occupied - totalHeight : oy + margin + occupied;
    if (blockY < oy + margin || blockY + totalHeight > oy + sh - margin) {
      m_clockTimeLabel->setVisible(false);
      m_clockDateLabel->setVisible(false);
      return;
    }
  }

  float y = blockY;
  const auto placeCentered = [blockX, blockWidth, &y](Label* label, const float followingGap) {
    if (label == nullptr || !label->visible()) {
      return;
    }
    label->setPosition(std::round(blockX + (blockWidth - label->width()) * 0.5f), std::round(y));
    y += label->height() + followingGap;
  };
  placeCentered(m_clockTimeLabel, m_clockDateLabel->visible() ? lineGap : 0.0f);
  placeCentered(m_clockDateLabel, 0.0f);
}

void GreeterSurface::setFocusIndex(std::ptrdiff_t index) {
  if (m_focusRing.empty()) {
    m_focusIndex = -1;
    return;
  }
  const std::ptrdiff_t count = static_cast<std::ptrdiff_t>(m_focusRing.size());
  index = ((index % count) + count) % count;
  m_focusIndex = index;
  m_inputDispatcher.setFocus(m_focusRing[static_cast<std::size_t>(index)].area);
  requestRedraw();
}

void GreeterSurface::moveFocus(int delta) {
  if (m_focusRing.empty()) {
    return;
  }
  if (m_focusIndex < 0) {
    syncFocusIndexFromFocused();
  }
  const std::ptrdiff_t start = m_focusIndex < 0 ? 0 : m_focusIndex + delta;
  setFocusIndex(start);
}

void GreeterSurface::activateFocused() {
  if (m_focusRing.empty()) {
    return;
  }
  if (m_focusIndex < 0 || m_focusIndex >= static_cast<std::ptrdiff_t>(m_focusRing.size())) {
    syncFocusIndexFromFocused();
  }
  if (m_focusIndex < 0 || m_focusIndex >= static_cast<std::ptrdiff_t>(m_focusRing.size())) {
    setFocusIndex(defaultFocusIndex());
  }
  if (m_focusIndex < 0 || m_focusIndex >= static_cast<std::ptrdiff_t>(m_focusRing.size())) {
    return;
  }
  const auto& activate = m_focusRing[static_cast<std::size_t>(m_focusIndex)].activate;
  if (activate) {
    activate();
  }
}

void GreeterSurface::applyMenuHighlight() {
  std::vector<Box*>* rows = nullptr;
  std::vector<Label*>* labels = nullptr;
  std::size_t selected = 0;
  if (m_sessionMenuOpen) {
    rows = &m_sessionMenuRows;
    labels = &m_sessionMenuLabels;
    selected = m_selectedSession;
  } else if (m_schemeMenuOpen) {
    rows = &m_schemeMenuRows;
    labels = &m_schemeMenuLabels;
    selected = m_selectedScheme;
  } else if (m_userMenuOpen) {
    rows = &m_userMenuRows;
    labels = &m_userMenuLabels;
    if (m_selectedUser < m_users.size()) {
      for (std::size_t i = 0; i < m_userMenuFilteredIndices.size(); ++i) {
        if (m_userMenuFilteredIndices[i] == m_selectedUser) {
          selected = i;
          break;
        }
      }
    }
  }

  if (rows == nullptr || rows->empty()) {
    m_menuHighlight = -1;
    return;
  }

  const std::ptrdiff_t count = static_cast<std::ptrdiff_t>(rows->size());
  const std::size_t totalCount = m_userMenuOpen ? m_userMenuFilteredIndices.size()
      : m_sessionMenuOpen                       ? m_sessions.size()
                                                : m_schemeNames.size();
  if (m_userMenuOpen) {
    const std::size_t matchCount = m_userMenuFilteredIndices.size();
    if (matchCount == 0) {
      m_menuHighlight = -1;
      return;
    }
    if (m_menuHighlight < 0 || static_cast<std::size_t>(m_menuHighlight) >= matchCount) {
      m_menuHighlight = static_cast<std::ptrdiff_t>(std::min(selected, matchCount - 1));
    }
  } else if (m_menuHighlight < 0 || static_cast<std::size_t>(m_menuHighlight) >= totalCount) {
    m_menuHighlight = static_cast<std::ptrdiff_t>(std::min(selected, totalCount - 1));
  }

  for (std::ptrdiff_t i = 0; i < count; ++i) {
    const std::size_t index = static_cast<std::size_t>(i);
    Box* row = (*rows)[index];
    if (row == nullptr) {
      continue;
    }

    const MenuScroll* scroll = activeMenuScroll();
    const std::size_t filteredIndex = (m_userMenuOpen          ? m_userMenuScrollOffset
                                           : scroll != nullptr ? scroll->offset
                                                               : 0)
        + index;
    const bool highlighted = filteredIndex == static_cast<std::size_t>(m_menuHighlight);
    const bool isSelected = m_userMenuOpen ? (filteredIndex < m_userMenuFilteredIndices.size()
                                              && m_userMenuFilteredIndices[filteredIndex] == m_selectedUser)
                                           : (filteredIndex == selected);
    const float borderWidth = Style::borderWidth();
    const float panelRadius = Style::scaledRadiusLg();
    const float rowCorner = m_userMenuOpen ? Style::scaledRadiusSm() : panelRadius - borderWidth;
    Radii rowRadius(0.0f);
    if (m_userMenuOpen) {
      rowRadius = Radii(rowCorner);
    } else if (count == 1) {
      rowRadius = Radii(panelRadius - borderWidth);
    } else if (i == 0) {
      rowRadius = Radii(panelRadius - borderWidth, panelRadius - borderWidth, 0.0f, 0.0f);
    } else if (i == count - 1) {
      rowRadius = Radii(0.0f, 0.0f, panelRadius - borderWidth, panelRadius - borderWidth);
    }

    Color rowFill = highlighted ? colorForRole(ColorRole::Secondary) : colorForRole(ColorRole::SurfaceVariant);
    Color labelColor = colorForRole(ColorRole::OnSurface);
    Color iconColor = colorForRole(ColorRole::OnSurfaceVariant);
    if (m_userMenuOpen) {
      if (highlighted) {
        rowFill = colorForRole(ColorRole::Primary);
        labelColor = colorForRole(ColorRole::OnPrimary);
        iconColor = colorForRole(ColorRole::OnPrimary);
      } else if (isSelected) {
        rowFill = colorForRole(ColorRole::Primary, 0.16f);
        labelColor = colorForRole(ColorRole::Primary);
      } else {
        rowFill = colorForRole(ColorRole::SurfaceVariant, 0.01f);
      }
    } else if (highlighted) {
      labelColor = colorForRole(ColorRole::OnSecondary);
    } else if (isSelected) {
      labelColor = colorForRole(ColorRole::Primary);
    }

    row->setStyle(
        RoundedRectStyle{
            .fill = rowFill,
            .fillMode = FillMode::Solid,
            .radius = rowRadius,
        }
    );

    if (labels != nullptr && index < labels->size()) {
      Label* label = (*labels)[index];
      if (label == nullptr) {
        continue;
      }
      label->setColor(labelColor);
    }
    if (m_userMenuOpen && index < m_userMenuRowIcons.size() && m_userMenuRowIcons[index] != nullptr) {
      m_userMenuRowIcons[index]->setColor(iconColor);
    }
  }

  requestRedraw();
}

void GreeterSurface::moveMenuHighlight(int delta) {
  if (m_userMenuOpen) {
    const std::size_t count = m_userMenuFilteredIndices.size();
    if (count == 0) {
      return;
    }
    if (m_menuHighlight < 0) {
      m_menuHighlight = 0;
    }
    const std::size_t current = static_cast<std::size_t>(m_menuHighlight);
    const std::size_t next = (current + count + static_cast<std::size_t>(delta)) % count;
    m_menuHighlight = static_cast<std::ptrdiff_t>(next);
    const std::size_t previousScroll = m_userMenuScrollOffset;
    ensureUserMenuHighlightVisible();
    if (m_userMenuScrollOffset != previousScroll) {
      refreshUserMenuRows();
    } else {
      applyMenuHighlight();
      requestRedraw();
    }
    return;
  }

  MenuScroll* scroll = activeMenuScroll();
  if (scroll == nullptr || scroll->visibleCount == 0) {
    return;
  }
  const std::ptrdiff_t count =
      static_cast<std::ptrdiff_t>(m_sessionMenuOpen ? m_sessions.size() : m_schemeNames.size());
  if (m_menuHighlight < 0) {
    m_menuHighlight = 0;
  }
  m_menuHighlight = (((m_menuHighlight + delta) % count) + count) % count;
  const std::size_t highlight = static_cast<std::size_t>(m_menuHighlight);
  const std::size_t previousScroll = scroll->offset;
  if (highlight < scroll->offset) {
    scroll->offset = highlight;
  } else if (highlight >= scroll->offset + scroll->visibleCount) {
    scroll->offset = highlight + 1 - scroll->visibleCount;
  }
  if (scroll->offset != previousScroll) {
    requestLayout();
    return;
  }
  applyMenuHighlight();
  requestRedraw();
}

void GreeterSurface::ensureUserMenuHighlightVisible() {
  if (!m_userMenuOpen || m_userMenuFilteredIndices.empty()) {
    return;
  }

  const std::size_t matchCount = m_userMenuFilteredIndices.size();
  const std::size_t visibleCount = std::min(matchCount, kUserDropdownMaxVisibleRows);
  const std::size_t maxScroll = matchCount > visibleCount ? matchCount - visibleCount : 0;

  if (m_menuHighlight < 0) {
    m_menuHighlight = 0;
  }
  const std::size_t highlight = static_cast<std::size_t>(m_menuHighlight);
  if (highlight < m_userMenuScrollOffset) {
    m_userMenuScrollOffset = highlight;
  } else if (visibleCount > 0 && highlight >= m_userMenuScrollOffset + visibleCount) {
    m_userMenuScrollOffset = highlight + 1 - visibleCount;
  }
  m_userMenuScrollOffset = std::min(m_userMenuScrollOffset, maxScroll);
}

void GreeterSurface::scrollUserMenu(int delta) {
  if (!m_userMenuOpen || m_userMenuFilteredIndices.empty() || delta == 0) {
    return;
  }

  const std::size_t matchCount = m_userMenuFilteredIndices.size();
  const std::size_t visibleCount = std::min(matchCount, kUserDropdownMaxVisibleRows);
  const std::size_t maxScroll = matchCount > visibleCount ? matchCount - visibleCount : 0;
  if (maxScroll == 0) {
    return;
  }

  const std::size_t previousScroll = m_userMenuScrollOffset;
  if (delta < 0) {
    const std::size_t step = static_cast<std::size_t>(-delta);
    m_userMenuScrollOffset = step >= m_userMenuScrollOffset ? 0 : m_userMenuScrollOffset - step;
  } else {
    const std::size_t step = static_cast<std::size_t>(delta);
    m_userMenuScrollOffset = std::min(m_userMenuScrollOffset + step, maxScroll);
  }

  if (m_userMenuScrollOffset != previousScroll) {
    refreshUserMenuRows();
  }
}

GreeterSurface::MenuScroll* GreeterSurface::activeMenuScroll() {
  return m_sessionMenuOpen ? &m_sessionMenuScroll : m_schemeMenuOpen ? &m_schemeMenuScroll : nullptr;
}

void GreeterSurface::scrollSelectorMenu(int delta) {
  MenuScroll* scroll = activeMenuScroll();
  if (scroll == nullptr || scroll->visibleCount == 0 || delta == 0) {
    return;
  }
  const std::size_t count = m_sessionMenuOpen ? m_sessions.size() : m_schemeNames.size();
  const std::ptrdiff_t maxOffset = static_cast<std::ptrdiff_t>(count - scroll->visibleCount);
  const std::size_t offset = static_cast<std::size_t>(
      std::clamp(static_cast<std::ptrdiff_t>(scroll->offset) + delta, std::ptrdiff_t{0}, maxOffset)
  );
  if (offset != scroll->offset) {
    scroll->offset = offset;
    requestLayout();
  }
}

bool GreeterSurface::pointerInUserMenuScrollArea(float x, float y) const {
  const auto inRect = [x, y](const Node* node) {
    if (node == nullptr || !node->visible()) {
      return false;
    }
    return x >= node->x() && y >= node->y() && x <= node->x() + node->width() && y <= node->y() + node->height();
  };

  return inRect(m_userMenuPanel) || inRect(m_userSelectBox);
}

void GreeterSurface::activateMenuHighlight() {
  if (m_menuHighlight < 0) {
    return;
  }
  const std::size_t idx = static_cast<std::size_t>(m_menuHighlight);
  if (m_sessionMenuOpen) {
    selectSession(idx);
  } else if (m_schemeMenuOpen) {
    selectScheme(idx);
  } else if (m_userMenuOpen) {
    if (idx < m_userMenuFilteredIndices.size()) {
      enterPasswordStep(m_userMenuFilteredIndices[idx]);
    }
  }
}

bool GreeterSurface::handleNavigationKey(std::uint32_t sym, std::uint32_t utf32, std::uint32_t modifiers) {
  if (m_authenticating && !KeySymbol::isEscape(sym)) {
    return false;
  }
  const bool shift = (modifiers & KeyMod::Shift) != 0;
  const bool backward = shift || sym == XKB_KEY_ISO_Left_Tab;

  // F3 / F7 jump straight to the session / color-scheme menus from anywhere
  // (even from inside the password field or with another menu open).
  if (KeySymbol::isF3(sym)) {
    if (m_sessionMenuOpen) {
      closeMenusAndRestoreFocus();
    } else {
      if (m_sessionSelectArea != nullptr) {
        m_inputDispatcher.setFocus(m_sessionSelectArea);
      }
      toggleSessionMenu();
    }
    return true;
  }
  if (KeySymbol::isF7(sym)) {
    // Don't respond if the scheme selector is hidden
    if (m_schemeSelectorPosition == "hidden") {
      return true;
    }
    if (m_schemeMenuOpen) {
      closeMenusAndRestoreFocus();
    } else {
      if (m_schemeSelectArea != nullptr) {
        m_inputDispatcher.setFocus(m_schemeSelectArea);
      }
      toggleSchemeMenu();
    }
    return true;
  }

  // A dropdown menu being open takes total precedence over the focus ring.
  if (menuOpen()) {
    if (m_userMenuOpen) {
      InputArea* searchArea = m_userMenuSearchField != nullptr ? m_userMenuSearchField->inputArea() : nullptr;
      const bool searchFocused = searchArea != nullptr && InputArea::getFocused() == searchArea;

      if (isTextEditKey(sym, utf32, modifiers) && searchArea != nullptr) {
        if (!searchFocused) {
          m_inputDispatcher.setFocus(searchArea);
        }
        return false;
      }

      if (searchFocused) {
        if (handleUserMenuSearchKey(sym, false)) {
          return true;
        }
        return false;
      }
    }

    if (KeySymbol::isUp(sym)) {
      moveMenuHighlight(-1);
      return true;
    }
    if (KeySymbol::isDown(sym)) {
      moveMenuHighlight(1);
      return true;
    }
    if (KeySymbol::isEnter(sym)) {
      activateMenuHighlight();
      return true;
    }
    if (KeySymbol::isEscape(sym)) {
      closeMenusAndRestoreFocus();
      return true;
    }
    if (KeySymbol::isTab(sym)) {
      closeMenusAndRestoreFocus();
      moveFocus(backward ? -1 : 1);
      return true;
    }
    return true; // swallow everything else while a menu is open
  }

  // Tab / Shift+Tab cycles the focus ring, even from inside the password field.
  if (KeySymbol::isTab(sym)) {
    moveFocus(backward ? -1 : 1);
    return true;
  }

  // Escape leaves the password step.
  if (KeySymbol::isEscape(sym)) {
    if (m_passwordVisible) {
      runBackAction();
      return true;
    }
    return false;
  }

  // Let the password field keep all of its editing/submit keys.
  InputArea* focused = InputArea::getFocused();
  if (m_passwordField != nullptr && focused == m_passwordField->inputArea()) {
    return false;
  }

  if (!menuOpen()
      && !m_passwordVisible
      && showsUserDropdown()
      && m_userSelectArea != nullptr
      && focused == m_userSelectArea) {
    if (KeySymbol::isDown(sym) || KeySymbol::isUp(sym)) {
      openUserMenu();
      requestLayout();
      return true;
    }
  }

  // Non-text focusables: arrows move focus, Enter/Space activate.
  if (KeySymbol::isUp(sym)) {
    moveFocus(-1);
    return true;
  }
  if (KeySymbol::isDown(sym)) {
    moveFocus(1);
    return true;
  }
  if (KeySymbol::isEnter(sym) || KeySymbol::isSpace(sym)) {
    if (InputArea::getFocused() == nullptr && !m_focusRing.empty()) {
      setFocusIndex(defaultFocusIndex());
    }
    activateFocused();
    return true;
  }

  return false;
}

void GreeterSurface::clearUserMenuRows() {
  if (m_userMenuEmptyLabel != nullptr) {
    (void)m_root.removeChild(m_userMenuEmptyLabel);
    m_userMenuEmptyLabel = nullptr;
  }
  if (m_userMenuPanel != nullptr) {
    (void)m_root.removeChild(m_userMenuPanel);
    m_userMenuPanel = nullptr;
  }
  for (auto* label : m_userMenuLabels) {
    (void)m_root.removeChild(label);
  }
  for (auto* icon : m_userMenuRowIcons) {
    (void)m_root.removeChild(icon);
  }
  for (auto* lock : m_userMenuRowLocks) {
    (void)m_root.removeChild(lock);
  }
  m_userMenuRowLocks.clear();
  for (auto* area : m_userMenuAreas) {
    m_inputDispatcher.invalidatePointersFor(area);
    (void)m_root.removeChild(area);
  }
  for (auto* row : m_userMenuRows) {
    (void)m_root.removeChild(row);
  }
  m_userMenuLabels.clear();
  m_userMenuRowIcons.clear();
  m_userMenuAreas.clear();
  m_userMenuRows.clear();
}

void GreeterSurface::clearUserMenu() {
  clearUserMenuRows();
  m_userMenuSearchQuery.clear();
  m_userMenuScrollOffset = 0;
  if (m_userMenuSearchField != nullptr) {
    m_inputDispatcher.invalidatePointersFor(m_userMenuSearchField);
    m_userMenuSearchField->setValue("");
    m_userMenuSearchField->setVisible(false);
  }
  m_userMenuFilteredIndices.clear();
}

void GreeterSurface::clearSessionMenu() {
  if (m_sessionMenuPanel != nullptr) {
    (void)m_root.removeChild(m_sessionMenuPanel);
    m_sessionMenuPanel = nullptr;
  }
  for (auto* label : m_sessionMenuLabels) {
    (void)m_root.removeChild(label);
  }
  for (auto* area : m_sessionMenuAreas) {
    m_inputDispatcher.invalidatePointersFor(area);
    (void)m_root.removeChild(area);
  }
  for (auto* row : m_sessionMenuRows) {
    (void)m_root.removeChild(row);
  }
  m_sessionMenuLabels.clear();
  m_sessionMenuAreas.clear();
  m_sessionMenuRows.clear();
  if (!m_sessionMenuOpen && m_sessionMenuScroll.bar != nullptr) {
    m_inputDispatcher.invalidatePointersFor(m_sessionMenuScroll.bar);
    (void)m_root.removeChild(m_sessionMenuScroll.bar);
    m_sessionMenuScroll = {};
  }
}

void GreeterSurface::clearSchemeMenu() {
  if (m_schemeMenuPanel != nullptr) {
    (void)m_root.removeChild(m_schemeMenuPanel);
    m_schemeMenuPanel = nullptr;
  }
  for (auto* label : m_schemeMenuLabels) {
    (void)m_root.removeChild(label);
  }
  for (auto* area : m_schemeMenuAreas) {
    m_inputDispatcher.invalidatePointersFor(area);
    (void)m_root.removeChild(area);
  }
  for (auto* row : m_schemeMenuRows) {
    (void)m_root.removeChild(row);
  }
  m_schemeMenuLabels.clear();
  m_schemeMenuAreas.clear();
  m_schemeMenuRows.clear();
  if (!m_schemeMenuOpen && m_schemeMenuScroll.bar != nullptr) {
    m_inputDispatcher.invalidatePointersFor(m_schemeMenuScroll.bar);
    (void)m_root.removeChild(m_schemeMenuScroll.bar);
    m_schemeMenuScroll = {};
  }
}

bool GreeterSurface::handleUserMenuSearchKey(std::uint32_t sym, bool preedit) {
  if (preedit) {
    return false;
  }
  if (KeySymbol::isEscape(sym)) {
    closeMenusAndRestoreFocus();
    return true;
  }
  if (KeySymbol::isUp(sym)) {
    moveMenuHighlight(-1);
    return true;
  }
  if (KeySymbol::isDown(sym)) {
    moveMenuHighlight(1);
    return true;
  }
  if (KeySymbol::isEnter(sym)) {
    if (m_userMenuFilteredIndices.size() == 1) {
      enterPasswordStep(m_userMenuFilteredIndices.front());
      return true;
    }
    if (m_menuHighlight < 0 && !m_userMenuFilteredIndices.empty()) {
      m_menuHighlight = 0;
    }
    if (m_menuHighlight >= 0) {
      activateMenuHighlight();
      return true;
    }
  }
  return false;
}

void GreeterSurface::layoutUserMenuSearchField(float x, float y, float w, float h) {
  if (m_userMenuSearchField == nullptr || m_renderContext == nullptr) {
    return;
  }

  if (m_userMenuSearchField->value() != m_userMenuSearchQuery) {
    m_userMenuSearchField->setValue(m_userMenuSearchQuery);
  }
  m_userMenuSearchField->setControlHeight(h);
  m_userMenuSearchField->setPosition(x, y);
  m_userMenuSearchField->setSize(w, h);
  m_userMenuSearchField->layout(*m_renderContext);
}

void GreeterSurface::refreshUserMenuRows() {
  if (!m_userMenuOpen || m_users.empty() || m_userSelectBox == nullptr || m_renderContext == nullptr) {
    return;
  }

  auto* renderer = m_renderContext;
  m_userMenuFilteredIndices = filterUserIndices(m_users, m_userMenuSearchQuery);

  const float anchorX = m_userSelectBox->x();
  const float anchorW = m_userSelectBox->width();
  const float rowH = Style::controlHeight();
  const float borderWidth = Style::borderWidth();
  const float panelRadius = Style::scaledRadiusLg();
  const float rowRadius = Style::scaledRadiusSm();
  const float rowIconReserve = Style::spaceMd() + Style::fontSizeBody() + kUserMenuRowIconGap;

  float contentW = anchorW;
  for (const std::size_t userIndex : m_userMenuFilteredIndices) {
    const float textW = renderer->measureText(m_users[userIndex], Style::fontSizeBody()).width;
    contentW = std::max(contentW, rowIconReserve + textW + 2.0f * kUserMenuPadding);
  }
  const float screenW = m_root.width();
  const float maxW = std::max(anchorW, screenW - 2.0f * Style::spaceLg());
  const float panelW = std::min(contentW, maxW);
  const float panelX =
      std::clamp(anchorX, Style::spaceLg(), std::max(Style::spaceLg(), screenW - Style::spaceLg() - panelW));
  const float panelY = m_userSelectBox->y() + m_userSelectBox->height() + Style::spaceXs();
  const float innerX = panelX + borderWidth + kUserMenuPadding;
  const float innerW = panelW - 2.0f * borderWidth - 2.0f * kUserMenuPadding;
  const float listTop = panelY + borderWidth + kUserMenuPadding;
  clearUserMenuRows();

  const std::size_t matchCount = m_userMenuFilteredIndices.size();
  if (matchCount == 0) {
    m_userMenuScrollOffset = 0;
    const float panelH = kUserMenuPadding + rowH + kUserMenuPadding + 2.0f * borderWidth;

    auto panel = std::make_unique<Box>();
    m_userMenuPanel = panel.get();
    m_userMenuPanel->setZIndex(50);
    m_userMenuPanel->setHitTestVisible(false);
    m_root.addChild(std::move(panel));
    m_userMenuPanel->setPosition(panelX, panelY);
    m_userMenuPanel->setSize(panelW, panelH);
    m_userMenuPanel->setStyle(
        RoundedRectStyle{
            .fill = colorForRole(ColorRole::Surface),
            .border = colorForRole(ColorRole::Outline),
            .fillMode = FillMode::Solid,
            .radius = panelRadius,
            .softness = 1.0f,
            .borderWidth = borderWidth,
        }
    );

    auto empty = std::make_unique<Label>();
    m_userMenuEmptyLabel = empty.get();
    m_userMenuEmptyLabel->setText("No users found");
    m_userMenuEmptyLabel->setFontSize(Style::fontSizeBody());
    m_userMenuEmptyLabel->setColor(colorForRole(ColorRole::OnSurfaceVariant));
    m_userMenuEmptyLabel->setZIndex(52);
    m_root.addChild(std::move(empty));
    m_userMenuEmptyLabel->measure(*renderer);
    m_userMenuEmptyLabel->setPosition(innerX, listTop + std::round((rowH - m_userMenuEmptyLabel->height()) * 0.5f));
    m_menuHighlight = -1;
    applyMenuHighlight();
    requestRedraw();
    return;
  }

  if (m_menuHighlight < 0 || static_cast<std::size_t>(m_menuHighlight) >= matchCount) {
    m_menuHighlight = 0;
    if (m_selectedUser < m_users.size()) {
      for (std::size_t i = 0; i < matchCount; ++i) {
        if (m_userMenuFilteredIndices[i] == m_selectedUser) {
          m_menuHighlight = static_cast<std::ptrdiff_t>(i);
          break;
        }
      }
    }
  }
  ensureUserMenuHighlightVisible();

  const std::size_t visibleCount = std::min(kUserDropdownMaxVisibleRows, matchCount - m_userMenuScrollOffset);
  const float listH = rowH * static_cast<float>(visibleCount)
      + kUserMenuRowGap * static_cast<float>(visibleCount > 0 ? visibleCount - 1 : 0);
  const float panelH = kUserMenuPadding + listH + kUserMenuPadding + 2.0f * borderWidth;

  auto panel = std::make_unique<Box>();
  m_userMenuPanel = panel.get();
  m_userMenuPanel->setZIndex(50);
  m_userMenuPanel->setHitTestVisible(false);
  m_root.addChild(std::move(panel));
  m_userMenuPanel->setPosition(panelX, panelY);
  m_userMenuPanel->setSize(panelW, panelH);
  m_userMenuPanel->setStyle(
      RoundedRectStyle{
          .fill = colorForRole(ColorRole::Surface),
          .border = colorForRole(ColorRole::Outline),
          .fillMode = FillMode::Solid,
          .radius = panelRadius,
          .softness = 1.0f,
          .borderWidth = borderWidth,
      }
  );

  for (std::size_t visibleIndex = 0; visibleIndex < visibleCount; ++visibleIndex) {
    const std::size_t filteredIndex = m_userMenuScrollOffset + visibleIndex;
    const std::size_t userIndex = m_userMenuFilteredIndices[filteredIndex];
    const float rowY = listTop + (rowH + kUserMenuRowGap) * static_cast<float>(visibleIndex);
    const float rowW = innerW;

    auto row = std::make_unique<Box>();
    auto* rowPtr = row.get();
    rowPtr->setZIndex(51);
    rowPtr->setHitTestVisible(false);
    rowPtr->setPosition(innerX, rowY);
    rowPtr->setSize(rowW, rowH);
    rowPtr->setStyle(
        RoundedRectStyle{
            .fill = colorForRole(ColorRole::SurfaceVariant, 0.01f),
            .fillMode = FillMode::Solid,
            .radius = rowRadius,
        }
    );
    m_root.addChild(std::move(row));
    m_userMenuRows.push_back(rowPtr);

    auto icon = std::make_unique<Glyph>();
    auto* iconPtr = icon.get();
    iconPtr->setGlyph("user");
    iconPtr->setGlyphSize(Style::fontSizeBody());
    iconPtr->setColor(colorForRole(ColorRole::OnSurfaceVariant));
    iconPtr->setHitTestVisible(false);
    iconPtr->setZIndex(52);
    m_root.addChild(std::move(icon));
    (void)iconPtr->measure(*renderer);
    const auto iconMetrics = renderer->measureGlyph(iconPtr->codepoint(), iconPtr->fontSize());
    const float iconW = iconMetrics.right - iconMetrics.left;
    const float iconY = rowY + std::round(rowH * 0.5f - (iconMetrics.top + iconMetrics.bottom) * 0.5f);
    iconPtr->setPosition(innerX + Style::spaceSm(), iconY);
    m_userMenuRowIcons.push_back(iconPtr);

    auto label = std::make_unique<Label>();
    auto* labelPtr = label.get();
    labelPtr->setText(m_users[userIndex]);
    labelPtr->setFontSize(Style::fontSizeBody());
    labelPtr->setColor(colorForRole(ColorRole::OnSurface));
    labelPtr->setZIndex(52);
    m_root.addChild(std::move(label));
    labelPtr->measure(*renderer);
    labelPtr->setPosition(
        innerX + Style::spaceSm() + iconW + kUserMenuRowIconGap, rowY + std::round((rowH - labelPtr->height()) * 0.5f)
    );
    m_userMenuLabels.push_back(labelPtr);

    if (m_openSessionUsers.contains(m_users[userIndex])) {
      auto lock = std::make_unique<Glyph>();
      auto* lockPtr = lock.get();
      lockPtr->setGlyph("lock");
      lockPtr->setGlyphSize(Style::fontSizeBody());
      lockPtr->setColor(colorForRole(ColorRole::OnSurfaceVariant));
      lockPtr->setHitTestVisible(false);
      lockPtr->setZIndex(52);
      m_root.addChild(std::move(lock));
      (void)lockPtr->measure(*renderer);
      const auto lockMetrics = renderer->measureGlyph(lockPtr->codepoint(), lockPtr->fontSize());
      lockPtr->setPosition(
          labelPtr->x() + labelPtr->width() + Style::spaceSm() - lockMetrics.left,
          rowY + std::round(rowH * 0.5f - (lockMetrics.top + lockMetrics.bottom) * 0.5f)
      );
      m_userMenuRowLocks.push_back(lockPtr);
    }

    auto area = std::make_unique<InputArea>();
    auto* areaPtr = area.get();
    areaPtr->setFocusable(false);
    areaPtr->setZIndex(53);
    areaPtr->setOnEnter([this, filteredIndex](const InputArea::PointerData&) {
      m_menuHighlight = static_cast<std::ptrdiff_t>(filteredIndex);
      applyMenuHighlight();
    });
    areaPtr->setOnPress([this, userIndex](const InputArea::PointerData& data) {
      if (!data.pressed || data.button != BTN_LEFT) {
        return;
      }
      enterPasswordStep(userIndex);
    });
    m_root.addChild(std::move(area));
    areaPtr->setPosition(innerX, rowY);
    areaPtr->setSize(rowW, rowH);
    m_userMenuAreas.push_back(areaPtr);
  }

  applyMenuHighlight();
  requestRedraw();
}

void GreeterSurface::rebuildUserMenu() {
  if (!m_userMenuOpen || m_users.empty()) {
    clearUserMenu();
    return;
  }

  refreshUserMenuRows();
}

void GreeterSurface::buildMenu(
    const std::vector<std::string>& names, std::size_t selected, Box* anchor, bool upward, bool rightAlign, int zBase,
    Box*& panelOut, std::vector<Box*>& rows, std::vector<Label*>& labels, std::vector<InputArea*>& areas,
    MenuScroll& scroll, std::function<void(std::size_t)> onSelect
) {
  const std::size_t count = names.size();
  if (anchor == nullptr || count == 0) {
    return;
  }

  const float rowH = Style::controlHeightSm();
  const float borderWidth = Style::borderWidth();
  const float margin = Style::spaceLg();
  const float screenX = m_outputViewportActive ? m_viewportX : 0.0f;
  const float screenY = m_outputViewportActive ? m_viewportY : 0.0f;
  const float screenW = m_outputViewportActive ? m_viewportWidth : m_root.width();
  const float screenH = m_outputViewportActive ? m_viewportHeight : m_root.height();
  const float top = screenY + margin;
  const float bottom = screenY + screenH - margin;
  const float above = std::max(0.0f, anchor->y() - Style::spaceXs() - top);
  const float below = std::max(0.0f, bottom - anchor->y() - anchor->height() - Style::spaceXs());
  const float desiredH = rowH * static_cast<float>(std::min(count, kSelectorMenuMaxVisibleRows)) + 2.0f * borderWidth;
  if (desiredH > (upward ? above : below) && (upward ? below : above) > (upward ? above : below)) {
    upward = !upward;
  }
  const float availableH = upward ? above : below;
  const std::size_t availableRows =
      static_cast<std::size_t>(std::max(1.0f, std::floor((availableH - 2.0f * borderWidth) / rowH)));
  scroll.visibleCount = std::min({count, kSelectorMenuMaxVisibleRows, availableRows});
  const std::size_t maxOffset = count - scroll.visibleCount;
  if (m_menuHighlight < 0) {
    m_menuHighlight = static_cast<std::ptrdiff_t>(std::min(selected, count - 1));
    const std::size_t highlight = static_cast<std::size_t>(m_menuHighlight);
    scroll.offset = highlight >= scroll.visibleCount ? highlight + 1 - scroll.visibleCount : 0;
  }
  scroll.offset = std::min(scroll.offset, maxOffset);

  const float gutter = maxOffset > 0 ? (Style::scrollbarWidth + Style::scrollbarGap) * Style::uiScale() : 0.0f;
  float contentW = anchor->width();
  for (const auto& name : names) {
    const float textW = m_renderContext->measureText(name, Style::fontSizeBody()).width;
    contentW = std::max(contentW, textW + 2.0f * Style::spaceMd() + gutter + 2.0f * borderWidth);
  }
  const float w = std::min(contentW, std::max(1.0f, screenW - 2.0f * margin));
  const float minX = screenX + margin;
  const float maxX = std::max(minX, screenX + screenW - margin - w);
  const float x = std::clamp(rightAlign ? anchor->x() + anchor->width() - w : anchor->x(), minX, maxX);
  const float listH = rowH * static_cast<float>(scroll.visibleCount);
  const float panelH = listH + 2.0f * borderWidth;
  const float y = std::clamp(
      upward ? anchor->y() - panelH - Style::spaceXs() : anchor->y() + anchor->height() + Style::spaceXs(), top,
      std::max(top, bottom - panelH)
  );

  auto panel = std::make_unique<Box>();
  panelOut = panel.get();
  panelOut->setZIndex(zBase);
  panelOut->setHitTestVisible(false);
  m_root.addChild(std::move(panel));
  panelOut->setPosition(x, y);
  panelOut->setSize(w, panelH);
  panelOut->setStyle(
      RoundedRectStyle{
          .fill = colorForRole(ColorRole::SurfaceVariant),
          .border = colorForRole(ColorRole::Outline),
          .fillMode = FillMode::Solid,
          .radius = Style::scaledRadiusLg(),
          .softness = 1.0f,
          .borderWidth = borderWidth,
      }
  );

  const float panelRadius = Style::scaledRadiusLg();
  for (std::size_t visibleIndex = 0; visibleIndex < scroll.visibleCount; ++visibleIndex) {
    const std::size_t i = scroll.offset + visibleIndex;
    const float rowX = x + borderWidth;
    const float rowY = y + borderWidth + rowH * static_cast<float>(visibleIndex);
    const float rowW = w - 2.0f * borderWidth - gutter;

    auto row = std::make_unique<Box>();
    auto* rowPtr = row.get();
    rowPtr->setZIndex(zBase + 1);
    rowPtr->setPosition(rowX, rowY);
    rowPtr->setSize(rowW, rowH);

    Radii rowRadius(0.0f);
    if (scroll.visibleCount == 1) {
      rowRadius = Radii(panelRadius - borderWidth);
    } else if (visibleIndex == 0) {
      rowRadius = Radii(panelRadius - borderWidth, panelRadius - borderWidth, 0.0f, 0.0f);
    } else if (visibleIndex == scroll.visibleCount - 1) {
      rowRadius = Radii(0.0f, 0.0f, panelRadius - borderWidth, panelRadius - borderWidth);
    }
    rowPtr->setStyle(
        RoundedRectStyle{
            .fill = colorForRole(ColorRole::SurfaceVariant),
            .fillMode = FillMode::Solid,
            .radius = rowRadius,
        }
    );
    m_root.addChild(std::move(row));
    rows.push_back(rowPtr);

    auto label = std::make_unique<Label>();
    auto* labelPtr = label.get();
    labelPtr->setText(names[i]);
    labelPtr->setFontSize(Style::fontSizeBody());
    labelPtr->setColor(colorForRole(ColorRole::OnSurface));
    labelPtr->setMaxLines(1);
    labelPtr->setMaxWidth(std::max(1.0f, rowW - 2.0f * Style::spaceMd()));
    labelPtr->setZIndex(zBase + 2);
    m_root.addChild(std::move(label));
    labelPtr->measure(*m_renderContext);
    labelPtr->setPosition(rowX + Style::spaceMd(), rowY + std::round((rowH - labelPtr->height()) * 0.5f));
    labels.push_back(labelPtr);

    auto area = std::make_unique<InputArea>();
    auto* areaPtr = area.get();
    areaPtr->setFocusable(true);
    areaPtr->setZIndex(zBase + 3);
    areaPtr->setOnEnter([this, i](const InputArea::PointerData&) {
      m_menuHighlight = static_cast<std::ptrdiff_t>(i);
      applyMenuHighlight();
      requestRedraw();
    });
    areaPtr->setOnClick([onSelect, i](const InputArea::PointerData& data) {
      if (data.button == BTN_LEFT) {
        onSelect(i);
      }
    });
    m_root.addChild(std::move(area));
    areaPtr->setPosition(rowX, rowY);
    areaPtr->setSize(rowW, rowH);
    areas.push_back(areaPtr);
  }

  if (maxOffset > 0 && scroll.bar == nullptr) {
    auto bar = std::make_unique<Scrollbar>();
    scroll.bar = bar.get();
    scroll.bar->setZIndex(zBase + 4);
    m_root.addChild(std::move(bar));
  }
  if (scroll.bar != nullptr) {
    scroll.bar->setContentScale(Style::uiScale());
    scroll.bar->setTrackInset(std::min(panelRadius, listH * 0.25f));
    scroll.bar->setPosition(x + w - borderWidth - Style::scrollbarWidth * Style::uiScale(), y + borderWidth);
    scroll.bar->setSize(Style::scrollbarWidth * Style::uiScale(), listH);
    scroll.bar->setOnScrollChanged([this, &scroll, rowH, maxOffset](float offset) {
      const std::size_t rowOffset = std::min(maxOffset, static_cast<std::size_t>(std::round(offset / rowH)));
      if (rowOffset != scroll.offset) {
        scroll.offset = rowOffset;
        requestLayout();
      }
    });
    scroll.bar->update(listH, rowH * static_cast<float>(count), rowH * static_cast<float>(scroll.offset));
  }
}

void GreeterSurface::rebuildSessionMenu() {
  clearSessionMenu();
  if (!m_sessionMenuOpen || m_sessions.empty()) {
    return;
  }
  std::vector<std::string> names;
  names.reserve(m_sessions.size());
  for (const auto& session : m_sessions) {
    names.push_back(session.name);
  }
  buildMenu(
      names, m_selectedSession, m_sessionSelectBox, /*upward=*/false,
      /*rightAlign=*/false, /*zBase=*/50, m_sessionMenuPanel, m_sessionMenuRows, m_sessionMenuLabels,
      m_sessionMenuAreas, m_sessionMenuScroll, [this](std::size_t i) { selectSession(i); }
  );
}

void GreeterSurface::rebuildSchemeMenu() {
  clearSchemeMenu();
  if (!m_schemeMenuOpen || m_schemeNames.empty()) {
    return;
  }
  // Open upward when selector is at the bottom, downward otherwise
  const bool upward = m_schemeSelectorPosition == "bottom-left" || m_schemeSelectorPosition == "bottom-right";
  buildMenu(
      m_schemeNames, m_selectedScheme, m_schemeSelectBox,
      /*upward=*/upward,
      /*rightAlign=*/true, /*zBase=*/60, m_schemeMenuPanel, m_schemeMenuRows, m_schemeMenuLabels, m_schemeMenuAreas,
      m_schemeMenuScroll, [this](std::size_t i) { selectScheme(i); }
  );
}
