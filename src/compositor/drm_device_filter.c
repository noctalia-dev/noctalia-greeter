#define _POSIX_C_SOURCE 200809L

#include "compositor/drm_device_filter.h"

#include <limits.h>
#include <string.h>
#include <sys/stat.h>

bool drm_devices_allows(const char* wlr_drm_devices, dev_t dev) {
  if (wlr_drm_devices == NULL) {
    return true;
  }
  const char* cursor = wlr_drm_devices;
  while (*cursor != '\0') {
    while (*cursor == ':') {
      ++cursor;
    }
    if (*cursor == '\0') {
      break;
    }
    const char* end = strchr(cursor, ':');
    size_t len = end != NULL ? (size_t)(end - cursor) : strlen(cursor);
    if (len < PATH_MAX) {
      char path[PATH_MAX];
      memcpy(path, cursor, len);
      path[len] = '\0';
      struct stat st;
      if (stat(path, &st) == 0 && S_ISCHR(st.st_mode) && st.st_rdev == dev) {
        return true;
      }
    }
    if (end == NULL) {
      break;
    }
    cursor = end + 1;
  }
  return false;
}
