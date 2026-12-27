#pragma once

#include <stdbool.h>
#include <xf86drmMode.h>

#ifdef __cplusplus
extern "C" {
#endif

// Parses an X11-style modeline without the name: the pixel clock in MHz, four
// horizontal and four vertical timings, and optional sync polarity flags, e.g.
// "671.40 3840 3888 3920 4000 2160 2163 2168 2238 +hsync -vsync". On success,
// fills a DRM_MODE_TYPE_USERDEF mode and returns true; *out is untouched on failure.
bool output_modeline_parse(const char* text, drmModeModeInfo* out);

#ifdef __cplusplus
}
#endif
