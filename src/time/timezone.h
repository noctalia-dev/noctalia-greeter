#pragma once

#include "greeter_timezone_paths.h"

#include <glib.h>
#include <memory>
#include <stdexcept>
#include <string>
#include <string_view>

using NamedTimezone = std::unique_ptr<GTimeZone, decltype(&g_time_zone_unref)>;

// GLib supplies the same zoneinfo data with both libstdc++ and libc++.
[[nodiscard]] inline NamedTimezone loadNamedTimezone(std::string_view name) {
  if (name.empty() || name.contains('\0'))
    throw std::invalid_argument("invalid timezone identifier");
  // Keep the existing named-zone contract; GLib also accepts absolute paths,
  // colon-prefixed paths and POSIX expressions, which are not clock settings.
  if (name.front() == '/')
    throw std::invalid_argument("expected a timezone name");
  for (const char c : name) {
    if (!((c >= 'A' && c <= 'Z')
          || (c >= 'a' && c <= 'z')
          || (c >= '0' && c <= '9')
          || c == '/'
          || c == '_'
          || c == '-'
          || c == '+'))
      throw std::invalid_argument("invalid timezone identifier");
  }
  // Force GLib's zoneinfo-file lookup instead of its POSIX/offset parser.
  std::string identifier = ":";
  if (std::string_view(GREETER_ZONEINFO_DIR).empty()) {
    identifier += name;
  } else {
    identifier += GREETER_ZONEINFO_DIR;
    identifier += '/';
    identifier += name;
  }
  NamedTimezone zone(g_time_zone_new_identifier(identifier.c_str()), &g_time_zone_unref);
  if (!zone)
    throw std::invalid_argument("unknown timezone: " + identifier);
  return zone;
}
