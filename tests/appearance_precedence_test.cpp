#include "greeter/appearance_config.h"

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <unistd.h>

namespace {
  int failures = 0;

  void check(bool condition, const char* message) {
    if (!condition) {
      std::cerr << "FAIL: " << message << '\n';
      ++failures;
    }
  }

  std::string completePalette() {
    std::string palette = "[appearance.palette]\n";
    for (const char* key :
         {"primary", "on_primary", "secondary", "on_secondary", "tertiary", "on_tertiary", "error", "on_error",
          "surface", "on_surface", "surface_variant", "on_surface_variant", "outline", "shadow", "hover", "on_hover"}) {
      palette += std::string(key) + " = \"#112233\"\n";
    }
    return palette;
  }
} // namespace

int main() {
  std::string dirTemplate = (std::filesystem::temp_directory_path() / "noctalia-appearance-test.XXXXXX").string();
  if (::mkdtemp(dirTemplate.data()) == nullptr) {
    std::cerr << "mkdtemp failed\n";
    return 1;
  }
  const std::filesystem::path dir = dirTemplate;
  ::setenv("NOCTALIA_GREETER_STATE_DIR", dir.c_str(), 1);

  std::ofstream(dir / "sync.toml")
      << "[appearance]\nfont_family = \"Synced Font\"\ntheme_mode = \"dark\"\ncorner_radius_scale = 0.5\n"
      << completePalette();

  std::ofstream(dir / "greeter.toml") << "[appearance]\nfont_family = \"Declared Font\"\n";
  const auto font = loadGreeterSyncedAppearance();
  check(font && font->fontFamily == "Declared Font", "greeter.toml font_family wins without its own palette");
  check(font && font->themeMode == "dark" && font->cornerRadiusScale == 0.5f, "unset fields come from sync.toml");

  std::ofstream(dir / "greeter.toml") << "[appearance]\ntheme_mode = \"light\"\ncorner_radius_scale = 2.0\n";
  const auto style = loadGreeterSyncedAppearance();
  check(style && style->themeMode == "light", "greeter.toml theme_mode wins without its own palette");
  check(style && style->cornerRadiusScale == 2.0f, "greeter.toml corner_radius_scale wins without its own palette");
  check(style && style->fontFamily == "Synced Font", "unset font_family comes from sync.toml");

  std::filesystem::remove_all(dir);
  return failures == 0 ? 0 : 1;
}
