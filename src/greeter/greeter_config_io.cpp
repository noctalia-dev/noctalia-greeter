#include "greeter/greeter_config_io.h"

#include "core/log.h"
#include "greeter/appearance_sync.h"
#include "greeter/greeter_config_store.h"
#include "greeter/widgets/widget_config.h"

#include <algorithm>
#include <array>
#include <cerrno>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <ranges>
#include <sstream>
#include <string_view>
#include <sys/stat.h>
#include <toml++/toml.hpp>
#include <unistd.h>

namespace {

  constexpr Logger kLog("greeter-config");
  std::vector<greeter::config::ConfigDiagnostic> g_diagnostics;

  void recordParseError(const std::filesystem::path& path, const toml::parse_error& error) {
    const auto source = error.source();
    const auto existing =
        std::ranges::find_if(g_diagnostics, [&path](const auto& diagnostic) { return diagnostic.path == path; });
    if (existing != g_diagnostics.end()) {
      return;
    }
    g_diagnostics.push_back({
        .path = path,
        .line = source.begin.line,
        .column = source.begin.column,
        .message = std::string(error.description()),
    });
    kLog.error(
        "invalid TOML configuration in {}:{}:{}: {}", path.string(), source.begin.line, source.begin.column,
        error.description()
    );
  }

  [[nodiscard]] bool isKnownTopLevelKey(std::string_view key) {
    return key == "session"
        || key == "user"
        || key == "appearance"
        || key == "output"
        || key == "cursor"
        || key == "pointer"
        || key == "keyboard"
        || key == "auth"
        || key == "idle"
        || key == "clock"
        || key == "layout"
        || key == "widgets";
  }

  [[nodiscard]] bool isKnownSessionKey(std::string_view key) {
    // "power"/"actions" are Sync-only (sync.toml); recognized here only so parseConfig
    // does not warn about them when parsing sync.toml through the shared session-table loop.
    return key == "default" || key == "last" || key == "power" || key == "actions";
  }

  [[nodiscard]] bool isKnownUserKey(std::string_view key) { return key == "default"; }

  [[nodiscard]] bool isKnownAppearanceKey(std::string_view key) {
    return key == "scheme"
        || key == "password_style"
        || key == "hide_logo"
        || key == "power_buttons_position"
        || key == "scheme_selector_position"
        || key == "theme_mode"
        || key == "corner_radius_scale"
        || key == "font_family"
        || key == "palette"
        || key == "wallpaper"
        || key == "wallpapers";
  }

  [[nodiscard]] bool isKnownOutputKey(std::string_view key) {
    return key == "name"
        || key == "use_synced_settings"
        || key == "layout"
        || key == "scale"
        || key == "scales"
        || key == "width"
        || key == "height"
        || key == "refresh_rate"
        || key == "transforms";
  }

  [[nodiscard]] bool isKnownIdleKey(std::string_view key) { return key == "timeout"; }

  [[nodiscard]] bool isKnownClockKey(std::string_view key) {
    return key == "enabled"
        || key == "position"
        || key == "time_format"
        || key == "date_format"
        || key == "time_font_size"
        || key == "date_font_size";
  }

  [[nodiscard]] bool isKnownCursorKey(std::string_view key) { return key == "theme" || key == "size" || key == "path"; }

  [[nodiscard]] bool isKnownKeyboardKey(std::string_view key) {
    return key == "layout" || key == "variant" || key == "options" || key == "numlock";
  }

  [[nodiscard]] bool isKnownAuthKey(std::string_view key) {
    return key == "allow_empty_password" || key == "request_timeout";
  }

  [[nodiscard]] std::optional<std::string> stringValue(const toml::node& node) {
    if (const auto value = node.value<std::string>()) {
      if (value->empty()) {
        return std::nullopt;
      }
      return *value;
    }
    return std::nullopt;
  }

  [[nodiscard]] std::optional<float> positiveFloatValue(const toml::node& node) {
    if (const auto value = node.value<double>()) {
      const float parsed = static_cast<float>(*value);
      if (std::isfinite(parsed) && parsed > 0.0f) {
        return parsed;
      }
    }
    return std::nullopt;
  }

  [[nodiscard]] std::optional<int> cursorSizeValue(const toml::node& node) {
    if (const auto value = node.value<int64_t>()) {
      if (*value > 0 && *value <= 1024) {
        return static_cast<int>(*value);
      }
    }
    return std::nullopt;
  }

  [[nodiscard]] std::optional<int> modeDimensionValue(const toml::node& node) {
    if (const auto value = node.value<int64_t>()) {
      if (*value > 0 && *value <= 16384) {
        return static_cast<int>(*value);
      }
    }
    return std::nullopt;
  }

  [[nodiscard]] std::optional<int> idleTimeoutValue(const toml::node& node) {
    if (const auto value = node.value<int64_t>()) {
      if (*value >= 0 && *value <= 86400) {
        return static_cast<int>(*value);
      }
    }
    return std::nullopt;
  }

  [[nodiscard]] std::optional<int> authRequestTimeoutValue(const toml::node& node) {
    if (const auto value = node.value<int64_t>()) {
      if (*value >= 0 && *value <= 3600) {
        return static_cast<int>(*value);
      }
    }
    return std::nullopt;
  }

  [[nodiscard]] std::optional<float>
  wallpaperIntensityValue(const std::filesystem::path& path, const toml::table& table, std::string_view key) {
    const auto* node = table.get(key);
    if (node == nullptr) {
      return std::nullopt;
    }
    if (const auto value = node->value<double>()) {
      const auto intensity = static_cast<float>(*value);
      if (std::isfinite(intensity) && intensity >= 0.0f && intensity <= 1.0f) {
        return intensity;
      }
    }
    kLog.warn("{}: invalid wallpaper {} value (expected 0.0-1.0)", path.string(), key);
    return std::nullopt;
  }

  [[nodiscard]] greeter::config::GreeterTomlWallpaper
  parseWallpaperTable(const std::filesystem::path& path, const toml::table& table) {
    greeter::config::GreeterTomlWallpaper wallpaper;
    if (const auto* pathNode = table.get("path")) {
      wallpaper.path = stringValue(*pathNode);
    }
    if (const auto* fillModeNode = table.get("fill_mode")) {
      wallpaper.fillMode = stringValue(*fillModeNode);
    }
    if (const auto* fillColorNode = table.get("fill_color")) {
      wallpaper.fillColor = stringValue(*fillColorNode);
    }
    wallpaper.blur = wallpaperIntensityValue(path, table, "blur");
    wallpaper.tint = wallpaperIntensityValue(path, table, "tint");
    return wallpaper;
  }

  void warnUnknownTopLevelKey(const std::filesystem::path& path, std::string_view key) {
    kLog.warn("{}: unrecognized top-level key '{}' (ignored)", path.string(), key);
  }

  void warnUnknownSectionKey(const std::filesystem::path& path, std::string_view section, std::string_view key) {
    kLog.warn("{}: unrecognized key '{}.{}' (ignored)", path.string(), section, key);
  }

  void layoutDiagnostic(const std::filesystem::path& path, const toml::node& node, std::string message) {
    if (std::ranges::none_of(g_diagnostics, [&](const auto& d) { return d.path == path && d.message == message; })) {
      g_diagnostics.push_back({path, node.source().begin.line, node.source().begin.column, std::move(message)});
      kLog.warn("{}: {}", path.string(), g_diagnostics.back().message);
    }
  }
  void widgetDiagnostics(
      const std::filesystem::path& path, const toml::table& root, const std::vector<greeter::WidgetModelIssue>& issues
  ) {
    for (const auto& issue : issues) {
      const auto* node = root.at_path(issue.path).node();
      if (node == nullptr)
        node = root.get("widgets");
      layoutDiagnostic(path, node != nullptr ? *node : root, issue.path + ": " + issue.message);
    }
  }

  bool hasDiagnostics(const std::filesystem::path& path) {
    return std::ranges::any_of(g_diagnostics, [&](const auto& diagnostic) { return diagnostic.path == path; });
  }

  greeter::GreeterLayoutConfig
  parseLayout(const toml::table& table, const std::filesystem::path& path, bool scoped = false) {
    greeter::GreeterLayoutConfig result;
    for (const auto& [key, node] : table) {
      if (key.str() == "outputs") {
        const auto* outputs = node.as_table();
        if (scoped || !outputs || outputs->size() > 32) {
          layoutDiagnostic(path, node, "layout.outputs must contain at most 32 non-nested output layouts");
          continue;
        }
        for (const auto& [name, value] : *outputs) {
          if (name.str().empty() || name.str().size() > 512 || !value.is_table()) {
            layoutDiagnostic(path, value, "invalid layout output selector or table");
            continue;
          }
          result.outputs.emplace(name.str(), parseLayout(*value.as_table(), path, true));
        }
        continue;
      }
      if (key.str() == "login_mode") {
        const auto value = node.value<std::string>();
        if (value && *value == "full")
          result.loginPresentation = greeter::LoginPresentation::Full;
        else if (value && *value == "minimal")
          result.loginPresentation = greeter::LoginPresentation::Minimal;
        else if (value && *value == "auto")
          result.loginPresentation = greeter::LoginPresentation::Auto;
        else
          layoutDiagnostic(path, node, "layout.login_mode must be auto, full, or minimal");
        continue;
      }
      const auto id = std::ranges::find(greeter::kGreeterComponentIds, key.str());
      if (id == greeter::kGreeterComponentIds.end() || !node.is_table()) {
        layoutDiagnostic(path, node, "unknown or invalid layout component: " + std::string(key.str()));
        continue;
      }
      const auto index = static_cast<unsigned>(id - greeter::kGreeterComponentIds.begin());
      auto& placement = result.components[index];
      for (const auto& [field, value] : *node.as_table()) {
        const auto name = field.str();
        const auto invalid = [&] {
          layoutDiagnostic(path, value, "invalid layout." + std::string(key.str()) + "." + std::string(name));
        };
        if (name == "visible") {
          if (const auto visible = value.value<bool>(); visible && (index != 0 || *visible))
            placement.visible = *visible;
          else
            invalid();
        } else if (name == "anchor") {
          if (const auto anchor = value.value<std::string>(); anchor && greeter::validLayoutAnchor(*anchor))
            placement.anchor = *anchor;
          else
            invalid();
        } else if (name == "output") {
          if (const auto output = value.value<std::string>();
              index != 0 && output && !output->empty() && output->size() <= 512)
            placement.output = *output;
          else
            invalid();
        } else if (name == "x" || name == "y" || name == "width") {
          const auto number = value.value<double>();
          if (!number
              || !std::isfinite(*number)
              || (name == "width" ? (*number < 32 || *number > 1600) : std::abs(*number) > 8192)) {
            invalid();
            continue;
          }
          auto& target = name == "x" ? placement.x : name == "y" ? placement.y : placement.width;
          target = static_cast<float>(*number);
        } else if (name == "flip_x" || name == "flip_y") {
          if (const auto flag = value.value_exact<bool>())
            (name == "flip_x" ? placement.flipX : placement.flipY) = flag;
          else
            invalid();
        } else if (name == "rotation" || name == "scale") {
          const auto number = value.is_number() ? value.value<double>() : std::nullopt;
          if (!number || !std::isfinite(*number) || (name == "scale" && (*number < 0.5 || *number > 4)))
            invalid();
          else if (name == "rotation")
            placement.rotation = greeter::normalizeWidgetRotation(*number);
          else
            placement.scale = number;
        } else
          invalid();
      }
    }
    return result;
  }

  [[nodiscard]] greeter::config::GreeterConfigFile
  parseConfig(const toml::table& root, const std::filesystem::path& path) {
    greeter::config::GreeterConfigFile config;
    if (auto widgets = greeter::readWidgetCollection(root))
      config.widgets = std::move(*widgets);
    else {
      config.widgetsValid = false;
      widgetDiagnostics(path, root, widgets.error());
    }

    for (const auto& [key, node] : root) {
      const auto keyView = key.str();
      if (keyView == "widgets")
        continue;
      if (keyView == "layout") {
        if (const auto* table = node.as_table()) {
          const auto diagnosticsBefore = g_diagnostics.size();
          config.layout = parseLayout(*table, path);
          config.layoutValid = g_diagnostics.size() == diagnosticsBefore;
        } else {
          layoutDiagnostic(path, node, "layout must be a table");
          config.layoutValid = false;
        }
        continue;
      }
      if (!node.is_table()) {
        if (!isKnownTopLevelKey(keyView)) {
          warnUnknownTopLevelKey(path, keyView);
        } else {
          kLog.warn("{}: expected '[{}]' table", path.string(), keyView);
        }
        continue;
      }
      if (!isKnownTopLevelKey(keyView)) {
        warnUnknownTopLevelKey(path, keyView);
        continue;
      }

      const toml::table& section = *node.as_table();
      for (const auto& [entryKey, entryNode] : section) {
        const auto entryView = entryKey.str();
        if (keyView == "session") {
          if (!isKnownSessionKey(entryView)) {
            warnUnknownSectionKey(path, keyView, entryView);
            continue;
          }
          if (entryView == "default") {
            config.sessionDefault = stringValue(entryNode);
          } else if (entryView == "last") {
            config.sessionLast = stringValue(entryNode);
          }
          // power/actions: Sync-only, parsed directly from the root table by parseSync.
        } else if (keyView == "user") {
          if (!isKnownUserKey(entryView)) {
            warnUnknownSectionKey(path, keyView, entryView);
            continue;
          }
          config.userDefault = stringValue(entryNode);
        } else if (keyView == "appearance") {
          if (!isKnownAppearanceKey(entryView)) {
            warnUnknownSectionKey(path, keyView, entryView);
            continue;
          }
          if (entryView == "scheme") {
            config.appearanceScheme = stringValue(entryNode);
          } else if (entryView == "password_style") {
            config.appearancePasswordStyle = stringValue(entryNode);
          } else if (entryView == "hide_logo") {
            if (const auto value = entryNode.value<bool>()) {
              config.appearanceHideLogo = *value;
            }
          } else if (entryView == "power_buttons_position") {
            config.appearancePowerButtonsPosition = stringValue(entryNode);
          } else if (entryView == "scheme_selector_position") {
            config.appearanceSchemeSelectorPosition = stringValue(entryNode);
          } else if (entryView == "theme_mode") {
            config.appearance.themeMode = stringValue(entryNode);
          } else if (entryView == "corner_radius_scale") {
            if (const auto value = entryNode.value<double>()) {
              const float parsed = static_cast<float>(*value);
              if (std::isfinite(parsed) && parsed >= 0.0f) {
                config.appearance.cornerRadiusScale = parsed;
              } else {
                kLog.warn("{}: invalid appearance.corner_radius_scale value", path.string());
              }
            } else {
              kLog.warn("{}: invalid appearance.corner_radius_scale value", path.string());
            }
          } else if (entryView == "font_family") {
            config.appearance.fontFamily = stringValue(entryNode);
          } else if (entryView == "palette") {
            if (const auto* paletteTable = entryNode.as_table()) {
              for (const auto& [paletteKey, paletteNode] : *paletteTable) {
                if (const auto value = stringValue(paletteNode)) {
                  config.appearance.palette[std::string(paletteKey.str())] = *value;
                }
              }
            } else {
              kLog.warn("{}: appearance.palette must be a table", path.string());
            }
          } else if (entryView == "wallpaper") {
            if (const auto* wallpaperTable = entryNode.as_table()) {
              config.appearance.wallpaper = parseWallpaperTable(path, *wallpaperTable);
            } else {
              kLog.warn("{}: appearance.wallpaper must be a table", path.string());
            }
          } else if (entryView == "wallpapers") {
            if (const auto* wallpapersTable = entryNode.as_table()) {
              for (const auto& [connectorKey, connectorNode] : *wallpapersTable) {
                if (const auto* connectorTable = connectorNode.as_table()) {
                  config.appearance.wallpapers[std::string(connectorKey.str())] =
                      parseWallpaperTable(path, *connectorTable);
                } else {
                  kLog.warn("{}: appearance.wallpapers.{} must be a table", path.string(), connectorKey.str());
                }
              }
            } else {
              kLog.warn("{}: appearance.wallpapers must be a table", path.string());
            }
          }
        } else if (keyView == "clock") {
          if (!isKnownClockKey(entryView)) {
            warnUnknownSectionKey(path, keyView, entryView);
            continue;
          }
          if (entryView == "enabled") {
            if (const auto value = entryNode.value<bool>()) {
              config.clockEnabled = *value;
            } else {
              kLog.warn("{}: invalid clock.enabled value", path.string());
            }
          } else if (entryView == "position") {
            config.clockPosition = stringValue(entryNode);
          } else if (entryView == "time_format") {
            if (const auto value = entryNode.value<std::string>()) {
              config.clockTimeFormat = *value;
            } else {
              kLog.warn("{}: invalid clock.time_format value", path.string());
            }
          } else if (entryView == "date_format") {
            if (const auto value = entryNode.value<std::string>()) {
              config.clockDateFormat = *value;
            } else {
              kLog.warn("{}: invalid clock.date_format value", path.string());
            }
          } else if (entryView == "time_font_size") {
            if (const auto value = positiveFloatValue(entryNode)) {
              config.clockTimeFontSize = *value;
            } else {
              kLog.warn("{}: invalid clock.time_font_size value", path.string());
            }
          } else if (entryView == "date_font_size") {
            if (const auto value = positiveFloatValue(entryNode)) {
              config.clockDateFontSize = *value;
            } else {
              kLog.warn("{}: invalid clock.date_font_size value", path.string());
            }
          }
        } else if (keyView == "output") {
          if (!isKnownOutputKey(entryView)) {
            warnUnknownSectionKey(path, keyView, entryView);
            continue;
          }
          if (entryView == "name") {
            config.outputName = stringValue(entryNode);
          } else if (entryView == "use_synced_settings") {
            if (const auto value = entryNode.value<bool>()) {
              config.outputUseSyncedSettings = *value;
            } else {
              kLog.warn("{}: invalid output.use_synced_settings value (expected a boolean)", path.string());
            }
          } else if (entryView == "layout") {
            config.outputLayout = stringValue(entryNode);
          } else if (entryView == "scale") {
            if (const auto scale = positiveFloatValue(entryNode)) {
              config.outputScale = *scale;
            } else {
              kLog.warn("{}: invalid output.scale value", path.string());
            }
          } else if (entryView == "width") {
            if (const auto width = modeDimensionValue(entryNode)) {
              config.outputModeWidth = *width;
            } else {
              kLog.warn("{}: invalid output.width value", path.string());
            }
          } else if (entryView == "height") {
            if (const auto height = modeDimensionValue(entryNode)) {
              config.outputModeHeight = *height;
            } else {
              kLog.warn("{}: invalid output.height value", path.string());
            }
          } else if (entryView == "refresh_rate") {
            if (const auto refreshRate = positiveFloatValue(entryNode); refreshRate && *refreshRate <= 1000.0f) {
              config.outputRefreshRate = *refreshRate;
            } else if (const auto refreshRateMap = stringValue(entryNode)) {
              config.outputRefreshRateMap = *refreshRateMap;
            } else {
              kLog.warn("{}: invalid output.refresh_rate value", path.string());
            }
          } else if (entryView == "transforms") {
            config.outputTransforms = stringValue(entryNode);
          } else if (entryView == "scales") {
            config.outputScales = stringValue(entryNode);
          }
        } else if (keyView == "idle") {
          if (!isKnownIdleKey(entryView)) {
            warnUnknownSectionKey(path, keyView, entryView);
            continue;
          }
          if (entryView == "timeout") {
            if (const auto timeout = idleTimeoutValue(entryNode)) {
              config.idleTimeoutSec = *timeout;
            } else {
              kLog.warn("{}: invalid idle.timeout value", path.string());
            }
          }
        } else if (keyView == "cursor") {
          if (!isKnownCursorKey(entryView)) {
            warnUnknownSectionKey(path, keyView, entryView);
            continue;
          }
          if (entryView == "theme") {
            config.cursorTheme = stringValue(entryNode);
          } else if (entryView == "path") {
            config.cursorPath = stringValue(entryNode);
          } else if (const auto size = cursorSizeValue(entryNode)) {
            config.cursorSize = *size;
          } else {
            kLog.warn("{}: invalid cursor.size value", path.string());
          }
        } else if (keyView == "pointer") {
          if (entryView == "accel_profile") {
            const auto profile = stringValue(entryNode);
            if (profile.has_value() && (*profile == "flat" || *profile == "adaptive")) {
              config.pointerAccelProfile = *profile;
            } else {
              kLog.warn("{}: invalid pointer.accel_profile (expected flat or adaptive)", path.string());
            }
          } else if (entryView == "accel_speed") {
            const auto speed = entryNode.value<double>();
            if (speed.has_value() && std::isfinite(*speed) && *speed >= -1.0 && *speed <= 1.0) {
              config.pointerAccelSpeed = *speed;
            } else {
              kLog.warn("{}: invalid pointer.accel_speed (expected a number from -1 to 1)", path.string());
            }
          } else {
            warnUnknownSectionKey(path, keyView, entryView);
          }
        } else if (keyView == "keyboard") {
          if (!isKnownKeyboardKey(entryView)) {
            warnUnknownSectionKey(path, keyView, entryView);
            continue;
          }
          if (entryView == "layout") {
            config.keyboardLayout = stringValue(entryNode);
          } else if (entryView == "variant") {
            config.keyboardVariant = stringValue(entryNode);
          } else if (entryView == "options") {
            config.keyboardOptions = stringValue(entryNode);
          } else if (entryView == "numlock") {
            if (const auto value = entryNode.value<bool>()) {
              config.keyboardNumlock = *value;
            }
          }
        } else if (keyView == "auth") {
          if (!isKnownAuthKey(entryView)) {
            warnUnknownSectionKey(path, keyView, entryView);
            continue;
          }
          if (entryView == "allow_empty_password") {
            if (const auto value = entryNode.value<bool>()) {
              config.authAllowEmptyPassword = *value;
            } else {
              kLog.warn("{}: invalid auth.allow_empty_password value", path.string());
            }
          } else if (const auto timeout = authRequestTimeoutValue(entryNode)) {
            config.authRequestTimeoutSec = *timeout;
          } else {
            kLog.warn("{}: invalid auth.request_timeout value", path.string());
          }
        }
      }
    }

    return config;
  }

  template <typename InsertFn>
  void
  insertString(toml::table& table, std::string_view key, const std::optional<std::string>& value, InsertFn insert) {
    if (value.has_value() && !value->empty()) {
      insert(table, key, *value);
    }
  }

  [[nodiscard]] toml::table buildWallpaperTomlTable(const greeter::config::GreeterTomlWallpaper& wallpaper) {
    toml::table table;
    insertString(table, "path", wallpaper.path, [](toml::table& t, std::string_view key, const std::string& value) {
      t.insert_or_assign(std::string(key), value);
    });
    insertString(
        table, "fill_mode", wallpaper.fillMode, [](toml::table& t, std::string_view key, const std::string& value) {
          t.insert_or_assign(std::string(key), value);
        }
    );
    insertString(
        table, "fill_color", wallpaper.fillColor, [](toml::table& t, std::string_view key, const std::string& value) {
          t.insert_or_assign(std::string(key), value);
        }
    );
    if (wallpaper.blur.has_value()) {
      table.insert_or_assign("blur", static_cast<double>(*wallpaper.blur));
    }
    if (wallpaper.tint.has_value()) {
      table.insert_or_assign("tint", static_cast<double>(*wallpaper.tint));
    }
    return table;
  }

  // Shared by greeter.toml and sync.toml: theme_mode/corner_radius_scale/font_family/palette/wallpaper(s).
  // Callers add their own scheme/password_style/hide_logo keys on top.
  [[nodiscard]] toml::table buildAppearanceTomlTable(const greeter::config::GreeterTomlAppearance& appearance) {
    toml::table table;
    insertString(
        table, "theme_mode", appearance.themeMode, [](toml::table& t, std::string_view key, const std::string& value) {
          t.insert_or_assign(std::string(key), value);
        }
    );
    if (appearance.cornerRadiusScale.has_value()) {
      table.insert_or_assign("corner_radius_scale", static_cast<double>(*appearance.cornerRadiusScale));
    }
    insertString(
        table, "font_family", appearance.fontFamily,
        [](toml::table& t, std::string_view key, const std::string& value) {
          t.insert_or_assign(std::string(key), value);
        }
    );
    if (!appearance.palette.empty()) {
      toml::table palette;
      for (const auto& [key, value] : appearance.palette) {
        if (!value.empty()) {
          palette.insert_or_assign(key, value);
        }
      }
      if (!palette.empty()) {
        table.insert("palette", std::move(palette));
      }
    }
    if (appearance.wallpaper.has_value()) {
      toml::table wallpaper = buildWallpaperTomlTable(*appearance.wallpaper);
      if (!wallpaper.empty()) {
        table.insert("wallpaper", std::move(wallpaper));
      }
    }
    if (!appearance.wallpapers.empty()) {
      toml::table wallpapers;
      for (const auto& [connector, wallpaper] : appearance.wallpapers) {
        toml::table wallpaperTable = buildWallpaperTomlTable(wallpaper);
        if (!wallpaperTable.empty()) {
          wallpapers.insert(connector, std::move(wallpaperTable));
        }
      }
      if (!wallpapers.empty()) {
        table.insert("wallpapers", std::move(wallpapers));
      }
    }
    return table;
  }

  [[nodiscard]] toml::table buildLayoutTable(const greeter::GreeterLayoutConfig& config) {
    toml::table layout;
    if (config.loginPresentation) {
      constexpr std::array modes{"auto", "full", "minimal"};
      const auto index = static_cast<std::size_t>(*config.loginPresentation);
      layout.insert("login_mode", index < modes.size() ? modes[index] : "");
    }
    for (unsigned i = 0; i < greeter::kGreeterComponentIds.size(); i++) {
      const auto& p = config.components[i];
      toml::table component;
      if (p.visible)
        component.insert("visible", *p.visible);
      if (p.anchor)
        component.insert("anchor", *p.anchor);
      if (p.output)
        component.insert("output", *p.output);
      if (p.x)
        component.insert("x", static_cast<double>(*p.x));
      if (p.y)
        component.insert("y", static_cast<double>(*p.y));
      if (p.width)
        component.insert("width", static_cast<double>(*p.width));
      if (p.rotation)
        component.insert("rotation", greeter::normalizeWidgetRotation(*p.rotation).value_or(*p.rotation));
      if (p.scale)
        component.insert("scale", *p.scale);
      if (p.flipX)
        component.insert("flip_x", *p.flipX);
      if (p.flipY)
        component.insert("flip_y", *p.flipY);
      if (!component.empty())
        layout.insert(greeter::kGreeterComponentIds[i], std::move(component));
    }
    if (!config.outputs.empty()) {
      toml::table outputs;
      for (const auto& [name, local] : config.outputs)
        outputs.insert(name, buildLayoutTable(local));
      layout.insert("outputs", std::move(outputs));
    }
    return layout;
  }

  [[nodiscard]] toml::table buildTomlTable(const greeter::config::GreeterConfigFile& config) {
    toml::table root;
    if (config.layout)
      root.insert("layout", buildLayoutTable(*config.layout));

    toml::table session;
    insertString(
        session, "default", config.sessionDefault,
        [](toml::table& table, std::string_view key, const std::string& value) {
          table.insert_or_assign(std::string(key), value);
        }
    );
    if (!session.empty()) {
      root.insert("session", std::move(session));
    }

    toml::table user;
    insertString(
        user, "default", config.userDefault, [](toml::table& table, std::string_view key, const std::string& value) {
          table.insert_or_assign(std::string(key), value);
        }
    );
    if (!user.empty()) {
      root.insert("user", std::move(user));
    }

    toml::table appearance = buildAppearanceTomlTable(config.appearance);
    insertString(
        appearance, "scheme", config.appearanceScheme,
        [](toml::table& table, std::string_view key, const std::string& value) {
          table.insert_or_assign(std::string(key), value);
        }
    );
    insertString(
        appearance, "password_style", config.appearancePasswordStyle,
        [](toml::table& table, std::string_view key, const std::string& value) {
          table.insert_or_assign(std::string(key), value);
        }
    );
    if (config.appearanceHideLogo.has_value()) {
      appearance.insert_or_assign("hide_logo", *config.appearanceHideLogo);
    }
    insertString(
        appearance, "power_buttons_position", config.appearancePowerButtonsPosition,
        [](toml::table& table, std::string_view key, const std::string& value) {
          table.insert_or_assign(std::string(key), value);
        }
    );
    insertString(
        appearance, "scheme_selector_position", config.appearanceSchemeSelectorPosition,
        [](toml::table& table, std::string_view key, const std::string& value) {
          table.insert_or_assign(std::string(key), value);
        }
    );
    if (!appearance.empty()) {
      root.insert("appearance", std::move(appearance));
    }

    if (config.clockEnabled.has_value()
        || config.clockPosition.has_value()
        || config.clockTimeFormat.has_value()
        || config.clockDateFormat.has_value()
        || config.clockTimeFontSize.has_value()
        || config.clockDateFontSize.has_value()) {
      toml::table clock;
      if (config.clockEnabled.has_value()) {
        clock.insert_or_assign("enabled", *config.clockEnabled);
      }
      insertString(
          clock, "position", config.clockPosition,
          [](toml::table& table, std::string_view key, const std::string& value) {
            table.insert_or_assign(std::string(key), value);
          }
      );
      if (config.clockTimeFormat.has_value()) {
        clock.insert_or_assign("time_format", *config.clockTimeFormat);
      }
      if (config.clockDateFormat.has_value()) {
        clock.insert_or_assign("date_format", *config.clockDateFormat);
      }
      if (config.clockTimeFontSize.has_value()) {
        clock.insert_or_assign("time_font_size", *config.clockTimeFontSize);
      }
      if (config.clockDateFontSize.has_value()) {
        clock.insert_or_assign("date_font_size", *config.clockDateFontSize);
      }
      root.insert("clock", std::move(clock));
    }

    toml::table output;
    insertString(
        output, "name", config.outputName, [](toml::table& table, std::string_view key, const std::string& value) {
          table.insert_or_assign(std::string(key), value);
        }
    );
    if (config.outputUseSyncedSettings.has_value()) {
      output.insert_or_assign("use_synced_settings", *config.outputUseSyncedSettings);
    }
    insertString(
        output, "layout", config.outputLayout, [](toml::table& table, std::string_view key, const std::string& value) {
          table.insert_or_assign(std::string(key), value);
        }
    );
    if (config.outputScale.has_value()) {
      output.insert_or_assign("scale", static_cast<double>(*config.outputScale));
    }
    if (config.outputModeWidth.has_value()) {
      output.insert_or_assign("width", static_cast<int64_t>(*config.outputModeWidth));
    }
    if (config.outputModeHeight.has_value()) {
      output.insert_or_assign("height", static_cast<int64_t>(*config.outputModeHeight));
    }
    if (config.outputRefreshRate.has_value()) {
      output.insert_or_assign("refresh_rate", static_cast<double>(*config.outputRefreshRate));
    } else {
      insertString(
          output, "refresh_rate", config.outputRefreshRateMap,
          [](toml::table& table, std::string_view key, const std::string& value) {
            table.insert_or_assign(std::string(key), value);
          }
      );
    }
    insertString(
        output, "transforms", config.outputTransforms,
        [](toml::table& table, std::string_view key, const std::string& value) {
          table.insert_or_assign(std::string(key), value);
        }
    );
    insertString(
        output, "scales", config.outputScales, [](toml::table& table, std::string_view key, const std::string& value) {
          table.insert_or_assign(std::string(key), value);
        }
    );
    if (!output.empty()) {
      root.insert("output", std::move(output));
    }

    if (config.idleTimeoutSec.has_value()) {
      toml::table idle;
      idle.insert_or_assign("timeout", static_cast<int64_t>(*config.idleTimeoutSec));
      root.insert("idle", std::move(idle));
    }

    toml::table cursor;
    insertString(
        cursor, "theme", config.cursorTheme, [](toml::table& table, std::string_view key, const std::string& value) {
          table.insert_or_assign(std::string(key), value);
        }
    );
    if (config.cursorSize.has_value()) {
      cursor.insert_or_assign("size", static_cast<int64_t>(*config.cursorSize));
    }
    insertString(
        cursor, "path", config.cursorPath, [](toml::table& table, std::string_view key, const std::string& value) {
          table.insert_or_assign(std::string(key), value);
        }
    );
    if (!cursor.empty()) {
      root.insert("cursor", std::move(cursor));
    }

    toml::table pointer;
    insertString(
        pointer, "accel_profile", config.pointerAccelProfile,
        [](toml::table& table, std::string_view key, const std::string& value) {
          table.insert_or_assign(std::string(key), value);
        }
    );
    if (config.pointerAccelSpeed.has_value()) {
      pointer.insert_or_assign("accel_speed", *config.pointerAccelSpeed);
    }
    if (!pointer.empty()) {
      root.insert("pointer", std::move(pointer));
    }

    toml::table keyboard;
    insertString(
        keyboard, "layout", config.keyboardLayout,
        [](toml::table& table, std::string_view key, const std::string& value) {
          table.insert_or_assign(std::string(key), value);
        }
    );
    insertString(
        keyboard, "variant", config.keyboardVariant,
        [](toml::table& table, std::string_view key, const std::string& value) {
          table.insert_or_assign(std::string(key), value);
        }
    );
    insertString(
        keyboard, "options", config.keyboardOptions,
        [](toml::table& table, std::string_view key, const std::string& value) {
          table.insert_or_assign(std::string(key), value);
        }
    );
    if (config.keyboardNumlock.has_value()) {
      keyboard.insert_or_assign("numlock", *config.keyboardNumlock);
    }
    if (!keyboard.empty()) {
      root.insert("keyboard", std::move(keyboard));
    }

    if (config.authAllowEmptyPassword.has_value() || config.authRequestTimeoutSec.has_value()) {
      toml::table auth;
      if (config.authAllowEmptyPassword.has_value()) {
        auth.insert_or_assign("allow_empty_password", *config.authAllowEmptyPassword);
      }
      if (config.authRequestTimeoutSec.has_value()) {
        auth.insert_or_assign("request_timeout", static_cast<int64_t>(*config.authRequestTimeoutSec));
      }
      root.insert("auth", std::move(auth));
    }

    return root;
  }

  [[nodiscard]] toml::table buildSyncTomlTable(const greeter::config::GreeterSyncFile& sync) {
    toml::table root;
    if (sync.layout)
      root.insert("layout", buildLayoutTable(*sync.layout));

    toml::table session;
    insertString(
        session, "last", sync.sessionLast, [](toml::table& table, std::string_view key, const std::string& value) {
          table.insert_or_assign(std::string(key), value);
        }
    );
    toml::table power;
    insertString(
        power, "suspend", sync.sessionPowerSuspend,
        [](toml::table& table, std::string_view key, const std::string& value) {
          table.insert_or_assign(std::string(key), value);
        }
    );
    insertString(
        power, "reboot", sync.sessionPowerReboot,
        [](toml::table& table, std::string_view key, const std::string& value) {
          table.insert_or_assign(std::string(key), value);
        }
    );
    insertString(
        power, "shutdown", sync.sessionPowerShutdown,
        [](toml::table& table, std::string_view key, const std::string& value) {
          table.insert_or_assign(std::string(key), value);
        }
    );
    if (!power.empty()) {
      session.insert("power", std::move(power));
    }
    if (!sync.sessionActions.empty()) {
      toml::array actions;
      for (const auto& action : sync.sessionActions) {
        if (action.action.empty()) {
          continue;
        }
        toml::table row;
        row.insert_or_assign("action", action.action);
        insertString(
            row, "command", action.command, [](toml::table& table, std::string_view key, const std::string& value) {
              table.insert_or_assign(std::string(key), value);
            }
        );
        insertString(
            row, "label", action.label, [](toml::table& table, std::string_view key, const std::string& value) {
              table.insert_or_assign(std::string(key), value);
            }
        );
        insertString(
            row, "glyph", action.glyph, [](toml::table& table, std::string_view key, const std::string& value) {
              table.insert_or_assign(std::string(key), value);
            }
        );
        actions.push_back(std::move(row));
      }
      if (!actions.empty()) {
        session.insert("actions", std::move(actions));
      }
    }
    if (!session.empty()) {
      root.insert("session", std::move(session));
    }

    toml::table appearance = buildAppearanceTomlTable(sync.appearance);
    insertString(
        appearance, "scheme", sync.appearanceScheme,
        [](toml::table& table, std::string_view key, const std::string& value) {
          table.insert_or_assign(std::string(key), value);
        }
    );
    if (!appearance.empty()) {
      root.insert("appearance", std::move(appearance));
    }

    toml::table output;
    insertString(
        output, "layout", sync.outputLayout, [](toml::table& table, std::string_view key, const std::string& value) {
          table.insert_or_assign(std::string(key), value);
        }
    );
    insertString(
        output, "transforms", sync.outputTransforms,
        [](toml::table& table, std::string_view key, const std::string& value) {
          table.insert_or_assign(std::string(key), value);
        }
    );
    insertString(
        output, "scales", sync.outputScales, [](toml::table& table, std::string_view key, const std::string& value) {
          table.insert_or_assign(std::string(key), value);
        }
    );
    if (!output.empty()) {
      root.insert("output", std::move(output));
    }

    return root;
  }

  [[nodiscard]] std::vector<greeter::config::GreeterSyncFile::SyncSessionAction>
  parseSyncSessionActions(const toml::array& array, const std::filesystem::path& path) {
    std::vector<greeter::config::GreeterSyncFile::SyncSessionAction> actions;
    for (const auto& node : array) {
      const auto* table = node.as_table();
      if (table == nullptr) {
        kLog.warn("{}: session.actions entries must be tables", path.string());
        continue;
      }
      const auto* actionNode = table->get("action");
      const auto action = actionNode != nullptr ? stringValue(*actionNode) : std::nullopt;
      if (!action.has_value()) {
        kLog.warn("{}: session.actions entry is missing 'action'", path.string());
        continue;
      }
      greeter::config::GreeterSyncFile::SyncSessionAction row;
      row.action = *action;
      if (const auto* commandNode = table->get("command")) {
        row.command = stringValue(*commandNode);
      }
      if (const auto* labelNode = table->get("label")) {
        row.label = stringValue(*labelNode);
      }
      if (const auto* glyphNode = table->get("glyph")) {
        row.glyph = stringValue(*glyphNode);
      }
      actions.push_back(std::move(row));
    }
    return actions;
  }

  [[nodiscard]] greeter::config::GreeterSyncFile parseSync(const toml::table& root, const std::filesystem::path& path) {
    // Reuse config parser, then keep only sync keys (including the Sync-owned appearance table).
    const greeter::config::GreeterConfigFile full = parseConfig(root, path);
    greeter::config::GreeterSyncFile sync;
    if (full.layoutValid)
      sync.layout = full.layout;
    sync.widgets = full.widgets;
    sync.sessionLast = full.sessionLast;
    sync.appearanceScheme = full.appearanceScheme;
    sync.outputLayout = full.outputLayout;
    sync.outputTransforms = full.outputTransforms;
    sync.outputScales = full.outputScales;
    sync.appearance = full.appearance;

    if (const auto* sessionNode = root.get("session")) {
      if (const auto* sessionTable = sessionNode->as_table()) {
        if (const auto* powerNode = sessionTable->get("power")) {
          if (const auto* powerTable = powerNode->as_table()) {
            if (const auto* n = powerTable->get("suspend")) {
              sync.sessionPowerSuspend = stringValue(*n);
            }
            if (const auto* n = powerTable->get("reboot")) {
              sync.sessionPowerReboot = stringValue(*n);
            }
            if (const auto* n = powerTable->get("shutdown")) {
              sync.sessionPowerShutdown = stringValue(*n);
            }
          } else {
            kLog.warn("{}: session.power must be a table", path.string());
          }
        }
        if (const auto* actionsNode = sessionTable->get("actions")) {
          if (const auto* actionsArray = actionsNode->as_array()) {
            sync.sessionActions = parseSyncSessionActions(*actionsArray, path);
          } else {
            kLog.warn("{}: session.actions must be an array of tables", path.string());
          }
        }
      }
    }

    return sync;
  }

  [[nodiscard]] std::string formatToml(const toml::table& table) {
    std::ostringstream out;
    out << toml::toml_formatter{
        table, toml::toml_formatter::default_flags & ~toml::format_flags::allow_literal_strings
    };
    return out.str();
  }

  [[nodiscard]] bool writeAll(const int fd, std::string_view content, const std::filesystem::path& path) {
    std::size_t written = 0;
    while (written < content.size()) {
      const ssize_t result = ::write(fd, content.data() + written, content.size() - written);
      if (result < 0) {
        if (errno == EINTR) {
          continue;
        }
        kLog.warn("failed to write temporary '{}': {}", path.string(), std::strerror(errno));
        return false;
      }
      if (result == 0) {
        kLog.warn("failed to write temporary '{}': write returned zero", path.string());
        return false;
      }
      written += static_cast<std::size_t>(result);
    }
    return true;
  }

  [[nodiscard]] bool writeFileAtomically(const std::filesystem::path& path, std::string_view content) {
    std::error_code ec;
    const auto parent = path.parent_path().empty() ? std::filesystem::path(".") : path.parent_path();
    std::filesystem::create_directories(parent, ec);
    if (ec) {
      kLog.warn("failed to create '{}': {}", parent.string(), ec.message());
      return false;
    }

    struct stat existing{};
    const bool preserveMetadata = ::lstat(path.c_str(), &existing) == 0 && S_ISREG(existing.st_mode);
    mode_t mode = S_IRUSR | S_IWUSR | S_IRGRP | S_IROTH;
    if (preserveMetadata) {
      mode = existing.st_mode & (S_IRWXU | S_IRWXG | S_IRWXO);
    }

    std::string pathTemplate = (parent / ("." + path.filename().string() + ".tmp.XXXXXX")).string();
    const int fd = ::mkstemp(pathTemplate.data());
    if (fd < 0) {
      kLog.warn("failed to create temporary file for '{}': {}", path.string(), std::strerror(errno));
      return false;
    }

    bool success = writeAll(fd, content, pathTemplate);
    if (success && preserveMetadata && ::geteuid() == 0 && ::fchown(fd, existing.st_uid, existing.st_gid) != 0) {
      kLog.warn("failed to preserve ownership for '{}': {}", path.string(), std::strerror(errno));
      success = false;
    }
    if (success && ::fchmod(fd, mode) != 0) {
      kLog.warn("failed to set mode on temporary '{}': {}", pathTemplate, std::strerror(errno));
      success = false;
    }
    if (success && ::fsync(fd) != 0) {
      kLog.warn("failed to flush temporary '{}': {}", pathTemplate, std::strerror(errno));
      success = false;
    }
    if (::close(fd) != 0 && success) {
      kLog.warn("failed to close temporary '{}': {}", pathTemplate, std::strerror(errno));
      success = false;
    }
    if (success && ::rename(pathTemplate.c_str(), path.c_str()) != 0) {
      kLog.warn("failed to replace '{}': {}", path.string(), std::strerror(errno));
      success = false;
    }
    if (!success) {
      ::unlink(pathTemplate.c_str());
      return false;
    }

    const int parentFd = ::open(parent.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (parentFd >= 0) {
      if (::fsync(parentFd) != 0) {
        kLog.warn("failed to flush directory '{}': {}", parent.string(), std::strerror(errno));
      }
      ::close(parentFd);
    }
    return true;
  }

  void copyString(char* out, const std::size_t outSize, const std::optional<std::string>& value) {
    if (outSize == 0) {
      return;
    }
    out[0] = '\0';
    if (!value.has_value() || value->empty()) {
      return;
    }
    std::snprintf(out, outSize, "%s", value->c_str());
  }

} // namespace

namespace greeter::config {

  bool GreeterTomlAppearance::hasCompletePalette() const {
    for (const auto key : greeter::appearance::requiredPaletteKeys()) {
      const auto it = palette.find(std::string(key));
      if (it == palette.end() || it->second.empty()) {
        return false;
      }
    }
    return true;
  }

  GreeterConfigFile loadConfig(const std::filesystem::path& path) {
    std::erase_if(g_diagnostics, [&](const auto& diagnostic) { return diagnostic.path == path; });
    std::error_code ec;
    if (!std::filesystem::is_regular_file(path, ec) || ec) {
      return {};
    }

    try {
      const toml::table table = toml::parse_file(path.string());
      return parseConfig(table, path);
    } catch (const toml::parse_error& e) {
      recordParseError(path, e);
      GreeterConfigFile invalid;
      invalid.widgetsValid = false;
      invalid.layoutValid = false;
      return invalid;
    }
  }

  bool writeConfig(const std::filesystem::path& path, const GreeterConfigFile& config) {
    (void)loadConfig(path);
    if (hasDiagnostics(path))
      return false;
    if (!config.layoutValid) {
      layoutDiagnostic(path, toml::table{}, "layout: reload the invalid administrator layout after repair");
      return false;
    }
    if (!config.widgetsValid) {
      widgetDiagnostics(path, {}, {{"widgets", "reload the invalid administrator collection after repair"}});
      return false;
    }

    // Declarative file only — the last-used session lives in sync.toml.
    GreeterConfigFile declarative = config;
    declarative.sessionLast.reset();

    toml::table table = buildTomlTable(declarative);
    if (const auto result = writeWidgetCollection(table, declarative.widgets); !result) {
      widgetDiagnostics(path, table, result.error());
      return false;
    }
    if (const auto* layout = table["layout"].as_table()) {
      (void)parseLayout(*layout, path);
      if (hasDiagnostics(path))
        return false;
    }
    std::error_code ec;
    std::filesystem::create_directories(path.parent_path(), ec);

    std::ostringstream out;
    out << "# noctalia-greeter greeter.toml (declarative; Nix-safe; UI and Sync never write this)\n";
    out << "# Last-used session lives in sync.toml; UI/Sync also fall back to sync.toml for scheme.\n";
    out << "# Output layout/transforms/scales fall back to sync.toml when not set here and\n";
    out << "# output.use_synced_settings is true (default). Session power actions/menu entries are\n";
    out << "# Sync-only (sync.toml [session.power]/[[session.actions]]) and are not settable here.\n";
    out << "# [session] default, [user] default\n";
    out << "# [appearance] scheme, password_style, hide_logo, power_buttons_position, scheme_selector_position, "
           "theme_mode, corner_radius_scale, font_family\n";
    out << "# [appearance.palette] full color role table, [appearance.wallpaper] "
           "path/fill_mode/fill_color/blur/tint\n";
    out << "# [appearance.wallpapers.<connector>] per-output wallpaper overrides\n";
    out << "# [output] name/use_synced_settings/layout/scale/scales/width/height/refresh_rate/transforms, "
           "[idle] timeout, [cursor] theme/size/path\n";
    out << "# [keyboard] layout/variant/options/numlock, [pointer] accel_profile/accel_speed\n";
    out << "# [auth] allow_empty_password (bool), request_timeout (0-3600 seconds; default 60, 0 disables)\n";
    out << "# [clock] enabled/position/time_format/date_format/time_font_size/date_font_size\n";
    out << "# [layout] login_mode, [layout.<component>] placement/visibility and stored transforms\n";
    out << '\n';
    out << formatToml(table);

    // O_NOFOLLOW: root writes here during setup, and the directory is greeter-owned.
    const int fd = ::open(path.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_NOFOLLOW | O_CLOEXEC, 0644);
    if (fd < 0) {
      kLog.warn("failed to open '{}' for write: {}", path.string(), std::strerror(errno));
      return false;
    }
    const bool written = writeAll(fd, out.str(), path);
    return ::close(fd) == 0 && written;
  }

  GreeterSyncFile loadSync(const std::filesystem::path& path) {
    std::erase_if(g_diagnostics, [&](const auto& diagnostic) { return diagnostic.path == path; });
    std::error_code ec;
    if (!std::filesystem::is_regular_file(path, ec) || ec) {
      return {};
    }

    try {
      const toml::table table = toml::parse_file(path.string());
      return parseSync(table, path);
    } catch (const toml::parse_error& e) {
      recordParseError(path, e);
      return {};
    }
  }

  bool writeSync(const std::filesystem::path& path, const GreeterSyncFile& sync) {
    (void)loadSync(path);
    if (hasDiagnostics(path))
      return false;
    toml::table table = buildSyncTomlTable(sync);
    if (const auto result = writeWidgetCollection(table, sync.widgets); !result) {
      widgetDiagnostics(path, table, result.error());
      return false;
    }

    if (const auto* layout = table["layout"].as_table()) {
      (void)parseLayout(*layout, path);
      if (hasDiagnostics(path))
        return false;
    }
    std::ostringstream out;
    out << "# noctalia-greeter sync.toml (UI + Sync; not managed by Nix)\n";
    out << "# [session] last, [session.power] suspend/reboot/shutdown, [[session.actions]] "
           "action/command/label/glyph\n";
    out << "# [appearance] scheme, theme_mode, corner_radius_scale, font_family\n";
    out << "# [appearance.palette] full color role table, [appearance.wallpaper]/[appearance.wallpapers.<connector>]\n";
    out << "# [output] layout/transforms/scales\n";
    out << "# [layout] login_mode, [layout.<component>] overrides (administrator fields win)\n";
    out << '\n';
    out << formatToml(table);

    const std::string content = out.str();
    return writeFileAtomically(path, content);
  }

  void clearConfigDiagnostics() { g_diagnostics.clear(); }

  const std::vector<ConfigDiagnostic>& configDiagnostics() { return g_diagnostics; }

} // namespace greeter::config

namespace {

  [[nodiscard]] std::optional<std::string>
  preferString(const std::optional<std::string>& preferred, const std::optional<std::string>& fallback) {
    if (preferred.has_value() && !preferred->empty()) {
      return preferred;
    }
    if (fallback.has_value() && !fallback->empty()) {
      return fallback;
    }
    return std::nullopt;
  }

  constexpr const char* kLegacyStateTomlFileName = "state.toml";

  void migrateLegacyRuntimeKeysToSync(const std::filesystem::path& confPath, const std::filesystem::path& syncPath) {
    std::error_code ec;
    if (std::filesystem::is_regular_file(syncPath, ec) && !ec) {
      return;
    }

    // Prior releases named this file state.toml; adopt it once under the new name.
    const auto legacyStatePath = syncPath.parent_path() / kLegacyStateTomlFileName;
    const bool hasLegacyState = std::filesystem::is_regular_file(legacyStatePath, ec) && !ec;
    greeter::config::GreeterSyncFile sync =
        hasLegacyState ? greeter::config::loadSync(legacyStatePath) : greeter::config::GreeterSyncFile{};

    const greeter::config::GreeterConfigFile conf = greeter::config::loadConfig(confPath);
    const bool migrateOutputs = conf.outputUseSyncedSettings.value_or(true);
    const bool hasRuntime = (conf.sessionLast.has_value() && !conf.sessionLast->empty())
        || (conf.appearanceScheme.has_value() && !conf.appearanceScheme->empty())
        || (migrateOutputs
            && ((conf.outputLayout.has_value() && !conf.outputLayout->empty())
                || (conf.outputTransforms.has_value() && !conf.outputTransforms->empty())
                || (conf.outputScales.has_value() && !conf.outputScales->empty())));
    if (!hasLegacyState && !hasRuntime) {
      return;
    }

    if (conf.sessionLast.has_value() && !conf.sessionLast->empty()) {
      sync.sessionLast = conf.sessionLast;
    }
    if (conf.appearanceScheme.has_value() && !conf.appearanceScheme->empty()) {
      sync.appearanceScheme = conf.appearanceScheme;
    }
    if (migrateOutputs && conf.outputLayout.has_value() && !conf.outputLayout->empty()) {
      sync.outputLayout = conf.outputLayout;
    }
    if (migrateOutputs && conf.outputTransforms.has_value() && !conf.outputTransforms->empty()) {
      sync.outputTransforms = conf.outputTransforms;
    }
    if (migrateOutputs && conf.outputScales.has_value() && !conf.outputScales->empty()) {
      sync.outputScales = conf.outputScales;
    }
    if (!greeter::config::writeSync(syncPath, sync)) {
      kLog.warn("failed to migrate runtime keys to {}", syncPath.string());
      return;
    }

    if (hasRuntime) {
      // Keep declarative settings intact so they still override later Sync/UI changes.
      kLog.info("copied legacy runtime keys from {} into {}", confPath.string(), syncPath.string());
    } else {
      kLog.info("migrated {} to {}", legacyStatePath.string(), syncPath.string());
    }
  }

} // namespace

extern "C" void greeter_compositor_config_load(const char* state_dir, struct greeter_compositor_config* out) {
  if (out == nullptr) {
    return;
  }

  std::memset(out, 0, sizeof(*out));

  const char* dir = state_dir;
  if (dir == nullptr || dir[0] == '\0') {
    dir = greeter::appearance::kConfiguredSyncedDataDir;
  }

  const auto confPath = std::filesystem::path(dir) / greeter::appearance::kGreeterTomlFileName;
  const auto syncPath = std::filesystem::path(dir) / greeter::appearance::kSyncTomlFileName;
  migrateLegacyRuntimeKeysToSync(confPath, syncPath);

  const greeter::config::GreeterConfigFile config = greeter::config::loadConfig(confPath);
  const greeter::config::GreeterSyncFile sync = config.outputUseSyncedSettings.value_or(true)
      ? greeter::config::loadSync(syncPath)
      : greeter::config::GreeterSyncFile{};

  copyString(out->preferred_output, sizeof(out->preferred_output), config.outputName);
  copyString(out->cursor_theme, sizeof(out->cursor_theme), config.cursorTheme);
  copyString(out->cursor_path, sizeof(out->cursor_path), config.cursorPath);
  copyString(out->pointer_accel_profile, sizeof(out->pointer_accel_profile), config.pointerAccelProfile);
  if (config.pointerAccelSpeed.has_value()) {
    out->pointer_accel_speed_set = 1;
    out->pointer_accel_speed = *config.pointerAccelSpeed;
  }
  copyString(out->keyboard_layout, sizeof(out->keyboard_layout), config.keyboardLayout);
  copyString(out->keyboard_variant, sizeof(out->keyboard_variant), config.keyboardVariant);
  copyString(out->keyboard_options, sizeof(out->keyboard_options), config.keyboardOptions);
  if (config.keyboardNumlock.has_value()) {
    out->keyboard_numlock = *config.keyboardNumlock ? 1 : -1;
  }
  // greeter.toml wins; otherwise Sync/UI sync.toml.
  copyString(out->output_layout, sizeof(out->output_layout), preferString(config.outputLayout, sync.outputLayout));
  copyString(
      out->output_transforms, sizeof(out->output_transforms),
      preferString(config.outputTransforms, sync.outputTransforms)
  );
  copyString(out->output_scales, sizeof(out->output_scales), preferString(config.outputScales, sync.outputScales));
  copyString(out->output_refresh_rate_map, sizeof(out->output_refresh_rate_map), config.outputRefreshRateMap);

  if (config.outputScale.has_value() && *config.outputScale >= 1.0f) {
    out->manual_scale = *config.outputScale;
  }
  if (config.outputModeWidth.has_value() && *config.outputModeWidth > 0) {
    out->manual_mode_width = *config.outputModeWidth;
  }
  if (config.outputModeHeight.has_value() && *config.outputModeHeight > 0) {
    out->manual_mode_height = *config.outputModeHeight;
  }
  if (config.outputRefreshRate.has_value() && *config.outputRefreshRate > 0.0f) {
    out->manual_mode_refresh_mhz = static_cast<int>(std::lround(*config.outputRefreshRate * 1000.0f));
  }
  if (config.idleTimeoutSec.has_value() && *config.idleTimeoutSec >= 0) {
    out->idle_timeout_sec = *config.idleTimeoutSec;
  }
  if (config.cursorSize.has_value() && *config.cursorSize > 0) {
    out->cursor_size = *config.cursorSize;
  }
}
