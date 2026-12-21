#include "compositor/output_modeline.h"

#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>

bool output_modeline_parse(const char* text, drmModeModeInfo* out) {
  double clock_mhz = 0.0;
  int timings[8];
  int consumed = 0;
  if (sscanf(
          text, "%lf %d %d %d %d %d %d %d %d%n", &clock_mhz, &timings[0], &timings[1], &timings[2], &timings[3],
          &timings[4], &timings[5], &timings[6], &timings[7], &consumed
      )
      != 9) {
    return false;
  }
  if (!(clock_mhz > 0.0 && clock_mhz <= 10000.0)) {
    return false;
  }
  for (int axis = 0; axis < 2; ++axis) {
    const int* t = &timings[axis * 4];
    if (t[0] <= 0 || t[0] > t[1] || t[1] > t[2] || t[2] > t[3] || t[3] > UINT16_MAX) {
      return false;
    }
  }

  uint32_t flags = 0;
  char rest[64];
  const char* cursor = text + consumed;
  int flag_length = 0;
  while (sscanf(cursor, "%63s%n", rest, &flag_length) == 1) {
    if (strcasecmp(rest, "+hsync") == 0) {
      flags |= DRM_MODE_FLAG_PHSYNC;
    } else if (strcasecmp(rest, "-hsync") == 0) {
      flags |= DRM_MODE_FLAG_NHSYNC;
    } else if (strcasecmp(rest, "+vsync") == 0) {
      flags |= DRM_MODE_FLAG_PVSYNC;
    } else if (strcasecmp(rest, "-vsync") == 0) {
      flags |= DRM_MODE_FLAG_NVSYNC;
    } else {
      return false;
    }
    cursor += flag_length;
  }
  if ((flags & DRM_MODE_FLAG_PHSYNC) && (flags & DRM_MODE_FLAG_NHSYNC)) {
    return false;
  }
  if ((flags & DRM_MODE_FLAG_PVSYNC) && (flags & DRM_MODE_FLAG_NVSYNC)) {
    return false;
  }

  memset(out, 0, sizeof(*out));
  out->clock = (uint32_t)(clock_mhz * 1000.0 + 0.5);
  out->hdisplay = (uint16_t)timings[0];
  out->hsync_start = (uint16_t)timings[1];
  out->hsync_end = (uint16_t)timings[2];
  out->htotal = (uint16_t)timings[3];
  out->vdisplay = (uint16_t)timings[4];
  out->vsync_start = (uint16_t)timings[5];
  out->vsync_end = (uint16_t)timings[6];
  out->vtotal = (uint16_t)timings[7];
  out->vrefresh = (uint32_t)((double)out->clock * 1000.0 / ((double)out->htotal * out->vtotal) + 0.5);
  out->flags = flags;
  out->type = DRM_MODE_TYPE_USERDEF;
  snprintf(out->name, sizeof(out->name), "%dx%d", timings[0], timings[4]);
  return true;
}
