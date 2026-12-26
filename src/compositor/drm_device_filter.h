#pragma once

#include <stdbool.h>
#include <sys/types.h>

// Reports whether dev is eligible under wlroots' WLR_DRM_DEVICES selection.
// A NULL list means unset (all DRM cards eligible); a non-NULL list is a
// colon-separated list of device paths, matching wlroots' explicit_find_gpus().
bool drm_devices_allows(const char* wlr_drm_devices, dev_t dev);
