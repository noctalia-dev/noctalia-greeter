#include <EGL/egl.h>
#include <cstdio>
#include <string_view>
#include <unistd.h>

namespace {

  constexpr bool supportsWaylandPlatform(std::string_view extensions) {
    while (!extensions.empty()) {
      const auto end = extensions.find(' ');
      const auto extension = extensions.substr(0, end);
      if (extension == "EGL_KHR_platform_wayland" || extension == "EGL_EXT_platform_wayland") {
        return true;
      }
      if (end == std::string_view::npos) {
        break;
      }
      extensions.remove_prefix(end + 1);
    }
    return false;
  }

  static_assert(supportsWaylandPlatform("EGL_EXT_platform_base EGL_KHR_platform_wayland"));
  static_assert(supportsWaylandPlatform("EGL_EXT_platform_wayland EGL_MESA_platform_surfaceless"));
  static_assert(!supportsWaylandPlatform("EGL_EXT_platform_base EGL_MESA_platform_surfaceless"));
  static_assert(!supportsWaylandPlatform("EGL_KHR_platform_wayland_other"));

} // namespace

int main(int argc, char** argv) {
  if (argc < 2) {
    std::fputs("usage: wayland-egl-test-runner COMMAND [ARGS...]\n", stderr);
    return 1;
  }

  // Software rendering still needs an EGL driver built with Wayland support.
  // Check this prerequisite before launching the compositor; once advertised,
  // all failures in the actual integration test must remain test failures.
  const char* extensions = eglQueryString(EGL_NO_DISPLAY, EGL_EXTENSIONS);
  if (extensions == nullptr || !supportsWaylandPlatform(extensions)) {
    std::puts("SKIP: EGL driver does not advertise Wayland platform support");
    return 77;
  }

  execvp(argv[1], argv + 1);
  std::perror("could not launch Wayland EGL integration test");
  return 1;
}
