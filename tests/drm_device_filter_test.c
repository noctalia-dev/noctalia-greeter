#define _POSIX_C_SOURCE 200809L

#include "compositor/drm_device_filter.h"

#include <limits.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <unistd.h>

static bool expect(const char* name, bool condition) {
  if (!condition) {
    fprintf(stderr, "FAIL: %s\n", name);
  }
  return condition;
}

int main(void) {
  struct stat st_null;
  struct stat st_zero;
  if (stat("/dev/null", &st_null) != 0 || stat("/dev/zero", &st_zero) != 0) {
    perror("stat /dev/null or /dev/zero");
    return EXIT_FAILURE;
  }

  char root[] = "/tmp/noctalia-drm-device-filter-XXXXXX";
  if (mkdtemp(root) == NULL) {
    perror("mkdtemp");
    return EXIT_FAILURE;
  }

  char link_path[PATH_MAX] = {0};
  char file_path[PATH_MAX] = {0};
  bool passed = false;

  int link_len = snprintf(link_path, sizeof(link_path), "%s/gpu-link", root);
  int file_len = snprintf(file_path, sizeof(file_path), "%s/regular", root);
  if (link_len < 0 || (size_t)link_len >= sizeof(link_path) || file_len < 0 || (size_t)file_len >= sizeof(file_path)) {
    fprintf(stderr, "failed to format temp paths\n");
    goto cleanup;
  }

  if (symlink("/dev/zero", link_path) != 0) {
    perror("symlink");
    goto cleanup;
  }
  FILE* regular = fopen(file_path, "w");
  if (regular == NULL || fclose(regular) != 0) {
    perror("create regular file");
    goto cleanup;
  }

  char mixed_list[PATH_MAX * 2 + 32];
  int mixed_len = snprintf(mixed_list, sizeof(mixed_list), "%s:/nonexistent/card:%s", file_path, link_path);
  if (mixed_len < 0 || (size_t)mixed_len >= sizeof(mixed_list)) {
    fprintf(stderr, "failed to format mixed list\n");
    goto cleanup;
  }

  passed = true;
  passed = expect("NULL allows any device", drm_devices_allows(NULL, st_null.st_rdev)) && passed;
  passed = expect("empty string excludes all devices", !drm_devices_allows("", st_null.st_rdev)) && passed;
  passed = expect("colon-only list excludes all devices", !drm_devices_allows(":::", st_null.st_rdev)) && passed;
  passed = expect("single path allows listed device", drm_devices_allows("/dev/zero", st_zero.st_rdev)) && passed;
  passed = expect("single path excludes unlisted device", !drm_devices_allows("/dev/zero", st_null.st_rdev)) && passed;
  passed =
      expect("colon-separated list matches first entry", drm_devices_allows(":/dev/null:/dev/zero:", st_null.st_rdev))
      && passed;
  passed =
      expect("colon-separated list matches second entry", drm_devices_allows(":/dev/null:/dev/zero:", st_zero.st_rdev))
      && passed;
  passed = expect(
               "symlink resolves target device and ignores non-char/missing entries",
               drm_devices_allows(mixed_list, st_zero.st_rdev) && !drm_devices_allows(mixed_list, st_null.st_rdev)
           )
      && passed;

cleanup:
  if (link_path[0] != '\0') {
    unlink(link_path);
  }
  if (file_path[0] != '\0') {
    unlink(file_path);
  }
  rmdir(root);

  return passed ? EXIT_SUCCESS : EXIT_FAILURE;
}
