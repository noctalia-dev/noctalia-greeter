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
} // namespace

int main() {
  std::string dirTemplate = (std::filesystem::temp_directory_path() / "noctalia-wallpaper-test.XXXXXX").string();
  if (::mkdtemp(dirTemplate.data()) == nullptr) {
    std::cerr << "mkdtemp failed\n";
    return 1;
  }
  const std::filesystem::path dir = dirTemplate;
  ::setenv("NOCTALIA_GREETER_STATE_DIR", dir.c_str(), 1);

  std::ofstream(dir / "sync.toml")
      << "[appearance.wallpaper]\npath = \"/global.png\"\n"
      << "[appearance.wallpapers.DP-1]\npath = \"/one.png\"\n"
      << "[appearance.wallpapers.DP-2]\npath = \"/two.png\"\nblur = 0.0\n"
      << "[appearance.wallpapers.DP-3]\npath = \"color:#ff0000\"\n";
  std::ofstream(dir / "greeter.toml")
      << "[appearance.wallpaper]\nblur = 0.5\ntint = 0.25\n"
      << "fill_color = \"#0000ff\"\n";

  const auto appearance = loadGreeterWallpaperAppearance();
  check(appearance.has_value(), "appearance loads");
  if (appearance.has_value()) {
    const auto one = appearance->wallpaperForOutput("DP-1");
    const auto two = appearance->wallpaperForOutput("DP-2");
    const auto three = appearance->wallpaperForOutput("DP-3");
    check(one && one->path == "/one.png", "connector path wins");
    check(one && one->blur == 0.5f && one->tint == 0.25f, "unset fields inherit global values");
    check(one && one->fillColor.b == 1.0f, "global fill_color is inherited");
    check(two && two->blur == 0.0f, "explicit connector value wins, even zero");
    check(three && three->fillColor.r == 1.0f && three->fillColor.b == 0.0f, "color: path keeps its own color");
  }

  std::filesystem::remove_all(dir);
  return failures == 0 ? 0 : 1;
}
