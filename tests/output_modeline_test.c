#include "compositor/output_modeline.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int failures = 0;

static void expect(const char* name, bool condition) {
  if (!condition) {
    fprintf(stderr, "FAIL: %s\n", name);
    failures++;
  }
}

int main(void) {
  drmModeModeInfo mode;

  expect(
      "4K 75 Hz reduced blanking parses",
      output_modeline_parse("671.40 3840 3888 3920 4000 2160 2163 2168 2238 +hsync -vsync", &mode)
  );
  expect("clock in kHz", mode.clock == 671400);
  expect("horizontal timings", mode.hdisplay == 3840 && mode.hsync_start == 3888 && mode.hsync_end == 3920 && mode.htotal == 4000);
  expect("vertical timings", mode.vdisplay == 2160 && mode.vsync_start == 2163 && mode.vsync_end == 2168 && mode.vtotal == 2238);
  expect("sync flags", mode.flags == (DRM_MODE_FLAG_PHSYNC | DRM_MODE_FLAG_NVSYNC));
  expect("refresh rounded to hertz", mode.vrefresh == 75);
  expect("user-defined type", mode.type == DRM_MODE_TYPE_USERDEF);
  expect("name", strcmp(mode.name, "3840x2160") == 0);

  expect("flags are optional", output_modeline_parse("304.25 2560 2608 2640 2720 1440 1443 1448 1492", &mode));
  expect("no flags set", mode.flags == 0);
  expect("flags are case-insensitive", output_modeline_parse("148.5 1920 2008 2052 2200 1080 1084 1089 1125 +HSync +VSync", &mode));
  expect("both positive", mode.flags == (DRM_MODE_FLAG_PHSYNC | DRM_MODE_FLAG_PVSYNC));

  drmModeModeInfo untouched;
  memset(&untouched, 0x5a, sizeof(untouched));
  mode = untouched;
  expect("rejects missing timings", !output_modeline_parse("148.5 1920 2008 2052 2200 1080 1084 1089", &mode));
  expect("failure leaves output untouched", memcmp(&mode, &untouched, sizeof(mode)) == 0);
  expect("rejects zero clock", !output_modeline_parse("0 1920 2008 2052 2200 1080 1084 1089 1125", &mode));
  expect("rejects unordered horizontal timings", !output_modeline_parse("148.5 1920 1900 2052 2200 1080 1084 1089 1125", &mode));
  expect("rejects unordered vertical timings", !output_modeline_parse("148.5 1920 2008 2052 2200 1080 1084 1130 1125", &mode));
  expect("rejects unknown flags", !output_modeline_parse("148.5 1920 2008 2052 2200 1080 1084 1089 1125 interlace", &mode));
  expect("rejects conflicting flags", !output_modeline_parse("148.5 1920 2008 2052 2200 1080 1084 1089 1125 +hsync -hsync", &mode));
  expect("rejects a quoted name", !output_modeline_parse("\"1920x1080\" 148.5 1920 2008 2052 2200 1080 1084 1089 1125", &mode));
  expect("rejects oversized timings", !output_modeline_parse("148.5 70000 70001 70002 70003 1080 1084 1089 1125", &mode));

  if (failures != 0) {
    return EXIT_FAILURE;
  }
  printf("output-modeline: all checks passed\n");
  return EXIT_SUCCESS;
}
